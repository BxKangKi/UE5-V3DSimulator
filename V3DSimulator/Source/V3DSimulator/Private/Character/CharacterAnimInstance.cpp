// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file CharacterAnimInstance.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Character/CharacterAnimInstance.h"
#include "Model/V3DModelAnimation.h"
#include "Character/HairBonePolicy.h"
#include "Character/HairSimulationMath.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "PhysicsEngine/AggregateGeom.h"
#include "Gravity/GravityFieldTypes.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "System/PhysicsHelper.h"
#include "System/MacroLibrary.h"
#include "Character/CharacterController.h"
#include "Character/CharacterComponent.h"
#include "System/GameManagerSubSystem.h"
#include "World/WaterQuerySubsystem.h"
#include "Weapon/WeaponActor.h"
#include "Components/SkeletalMeshComponent.h"
#include "Animation/AnimInstanceProxy.h"
#include "Animation/AnimNodeBase.h"
#include "Animation/PoseSnapshot.h"
#include "BonePose.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "Animation/AnimSequence.h"
#include "Animation/BlendSpace.h"
#include "Serialization/ArchiveReplaceObjectRef.h"
#include "Format/v3d.h"

namespace
{
    // Final output blending does not require an AnimBP snapshot node on the water branch.
    // PreEvaluate copies only value types on the game thread; Evaluate never reads UObjects
    // or the mutable named snapshot while animation runs on a worker.
    // Visual hair is solved in the animation proxy with detached game-thread inputs.
    // The final output remains LOCAL to its parent: Chaos may replace the body's world
    // pose later in the frame, but must not replace these kinematic hair transforms.
    // Length constraints and critically damped velocity avoid the old frame-rate-dependent
    // positional spring (whose constraint corrections were recycled as Verlet velocity).
    class FCharacterRecoveryAnimProxy final : public FAnimInstanceProxy
    {
    public:
        explicit FCharacterRecoveryAnimProxy(UAnimInstance* Instance) : FAnimInstanceProxy(Instance) {}

    protected:
        struct FHairAnimNode
        {
            int32 MeshBoneIndex = INDEX_NONE;
            int32 ParentMeshBoneIndex = INDEX_NONE;
            int32 ParentNodeIndex = INDEX_NONE; // Nearest simulated ancestor, or INDEX_NONE for a scalp anchor.
            int32 ChainDepth = 0;
            FVector SimPosWS = FVector::ZeroVector;
            FVector VelocityWS = FVector::ZeroVector;
            FTransform PreviousParentWS = FTransform::Identity;
            FTransform SolvedBoneWS = FTransform::Identity;
            int32 AnchorIndex = INDEX_NONE;
            bool bSolvedThisEvaluation = false;
            bool bInitialized = false;
        };

        // Only top-level chains require a game-thread ragdoll snapshot. Store these
        // separately instead of allocating a redundant FTransform for every hair bone.
        struct FHairAnchor
        {
            int32 MeshBoneIndex = INDEX_NONE;
            FTransform RagdollWorld = FTransform::Identity;
            bool bHasRagdollPose = false;
        };

        enum class EHairColliderShape : uint8
        {
            Sphere,
            Capsule,
            Box
        };

        struct FHairColliderPrimitive
        {
            int32 MeshBoneIndex = INDEX_NONE;
            EHairColliderShape Shape = EHairColliderShape::Sphere;
            FVector LocalOffset = FVector::ZeroVector;
            FQuat LocalRotation = FQuat::Identity;
            FVector LocalHalfExtents = FVector::ZeroVector;
            float Radius = 10.0f;
            FTransform RagdollBoneWS = FTransform::Identity;
            bool bHasRagdollPose = false;
        };

        virtual void PreEvaluateAnimation(UAnimInstance* Instance) override
        {
            FAnimInstanceProxy::PreEvaluateAnimation(Instance);
            check(IsInGameThread());

            SnapshotWeight = 0.0f;
            bSimHairActive = false;

            AActor* Owner = IsValid(Instance) ? Instance->GetOwningActor() : nullptr;
            if (Owner != CachedOwnerActor.Get())
            {
                CachedOwnerActor = Owner;
                CachedCharacterComponent = IsValid(Owner) ? Owner->FindComponentByClass<UCharacterComponent>() : nullptr;
                CachedMovementComponent = IsValid(Owner) ? Owner->FindComponentByClass<UCharacterMovementComponent>() : nullptr;
            }
            else if (IsValid(Owner))
            {
                if (!CachedCharacterComponent.IsValid())
                {
                    CachedCharacterComponent = Owner->FindComponentByClass<UCharacterComponent>();
                }
                if (!CachedMovementComponent.IsValid())
                {
                    CachedMovementComponent = Owner->FindComponentByClass<UCharacterMovementComponent>();
                }
            }
            const UCharacterComponent* State = CachedCharacterComponent.Get();
            const float Weight = IsValid(State) ? State->GetRecoveryPoseBlendWeight() : 0.0f;
            const USkeletalMeshComponent* Mesh = IsValid(Instance) ? Instance->GetSkelMeshComponent() : nullptr;
            const USkeletalMesh* Asset = IsValid(Mesh) ? Mesh->GetSkeletalMeshAsset() : nullptr;

            // 1. Capture ragdoll recovery snapshot if active
            const FPoseSnapshot* Snapshot = IsValid(Instance) && Weight > 0.0f
                ? Instance->GetPoseSnapshot(FName(TEXT("RagdollPose"))) : nullptr;
            if (IsValid(Asset) && Snapshot && Snapshot->bIsValid)
            {
                LocalPoseByMeshBone.Reset();
                const FReferenceSkeleton& Ref = Asset->GetRefSkeleton();
                const int32 Count = FMath::Min(Snapshot->BoneNames.Num(), Snapshot->LocalTransforms.Num());
                for (int32 I = 0; I < Count; ++I)
                {
                    const int32 Bone = Ref.FindBoneIndex(Snapshot->BoneNames[I]);
                    if (Bone != INDEX_NONE && !Snapshot->LocalTransforms[I].ContainsNaN())
                        LocalPoseByMeshBone.Add(Bone, Snapshot->LocalTransforms[I]);
                }
                SnapshotWeight = FMath::Clamp(Weight, 0.0f, 1.0f);
            }
            else
            {
                LocalPoseByMeshBone.Reset();
            }

            // 2. Prepare detached inputs for the critically damped hair solver.
            if (!IsValid(Asset) || !IsValid(Mesh))
            {
                return;
            }

            const FTransform CurrentMeshTm = Mesh->GetComponentTransform();
            if (CurrentMeshTm.ContainsNaN() || CurrentMeshTm.GetScale3D().GetAbsMin() < UE_SMALL_NUMBER)
            {
                return;
            }

            const UPhysicsAsset* PhysAsset = Mesh->GetPhysicsAsset();
            if (CachedHairMeshAsset.Get() != Asset || CachedHairPhysicsAsset.Get() != PhysAsset)
            {
                RebuildHairTopology(Asset, PhysAsset);
            }

            if (HairNodes.IsEmpty())
            {
                return;
            }

            const UWorld* World = Mesh->GetWorld();
            const double Now = World ? World->GetTimeSeconds() : 0.0;
            const double RawDt = bHasPreviousEvaluationTime ? Now - PreviousEvaluationTime
                : (World ? World->GetDeltaSeconds() : 1.0 / 60.0);
            PreviousEvaluationTime = Now;
            bHasPreviousEvaluationTime = true;
            // Use elapsed evaluated time, so update-rate optimization does not slow the
            // simulation down. A hitch/hidden interval resets state instead of catching up
            // with unbounded work or retaining velocity from a stale pose.
            HairDeltaSeconds = static_cast<float>(V3DHairSimulation::BoundedDelta(RawDt));
            HairSimTimeSeconds = Now;
            HairMeshWorldTransform = CurrentMeshTm;
            HairGravityDirWS = FVector(0.0, 0.0, -1.0);
            bool bOwnerSwimming = false;
            if (const UCharacterMovementComponent* MoveComp = CachedMovementComponent.Get())
            {
                bOwnerSwimming = MoveComp->IsSwimming();
                const FVector GravDir = MoveComp->GetGravityDirection();
                if (!GravDir.ContainsNaN() && !GravDir.IsNearlyZero())
                {
                    HairGravityDirWS = GravDir.GetSafeNormal();
                }
            }

            // Sample water presence at the upper-body/head region on the game thread so dynamic
            // hair bones receive detached underwater buoyancy, drag, and gentle current sway.
            bool bHairSubmerged = bOwnerSwimming || (IsValid(State) && State->IsWaterRagdollAnimationState());
            if (UWaterQuerySubsystem* WaterQuery = World ? UWaterQuerySubsystem::Get(World) : nullptr)
            {
                const FBoxSphereBounds MeshBounds = Mesh->Bounds;
                const FVector HeadSampleWS = MeshBounds.Origin + FVector(0.0, 0.0, MeshBounds.BoxExtent.Z * 0.55);
                FWaterQueryResult WaterResult;
                if (WaterQuery->QueryWaterAtLocation(
                    HeadSampleWS, EWaterQueryMode::Relaxed, EWaterQueryPurpose::Interaction, WaterResult))
                {
                    bHairSubmerged = WaterResult.bInWater;
                }
            }
            const float TargetUnderwater = bHairSubmerged ? 1.0f : 0.0f;
            HairUnderwaterAlpha = FMath::FInterpTo(HairUnderwaterAlpha, TargetUnderwater, HairDeltaSeconds, 3.5f);

            const bool bRagdoll = IsValid(State) && State->IsRagdollActive();
            bHairTeleported = !bHasPrevHairMeshPos || !FMath::IsFinite(RawDt) || RawDt < 0.0 || RawDt > 0.1
                || bRagdoll != bWasRagdoll
                || (CurrentMeshTm.GetLocation() - PrevHairMeshPos).SizeSquared() > FMath::Square(160.0);
            PrevHairMeshPos = CurrentMeshTm.GetLocation();
            bHasPrevHairMeshPos = true;
            bWasRagdoll = bRagdoll;

            // Evaluate runs before skeletal physics blending. Its input graph is not the
            // ragdoll head pose. Copy the last finalized body pose here on the game thread;
            // never read Mesh/BodyInstance or live physics arrays on the animation worker.
            // Only chain anchors and collision bones are copied (no full-skeleton buffer).
            const TArray<FTransform>& CompletedPose = Mesh->GetComponentSpaceTransforms();
            for (FHairAnchor& Anchor : HairAnchors)
            {
                Anchor.bHasRagdollPose = bRagdoll && CompletedPose.IsValidIndex(Anchor.MeshBoneIndex);
                if (Anchor.bHasRagdollPose)
                {
                    Anchor.RagdollWorld = CompletedPose[Anchor.MeshBoneIndex] * CurrentMeshTm;
                    Anchor.bHasRagdollPose = !Anchor.RagdollWorld.ContainsNaN();
                }
            }
            for (FHairColliderPrimitive& Collider : HairColliders)
            {
                Collider.bHasRagdollPose = bRagdoll && CompletedPose.IsValidIndex(Collider.MeshBoneIndex);
                if (Collider.bHasRagdollPose)
                {
                    Collider.RagdollBoneWS = CompletedPose[Collider.MeshBoneIndex] * CurrentMeshTm;
                    Collider.bHasRagdollPose = !Collider.RagdollBoneWS.ContainsNaN();
                }
            }
            bSimHairActive = true;
        }

        virtual bool Evaluate(FPoseContext& Output) override
        {
            if (SnapshotWeight <= 0.0f && !bSimHairActive) return false;
            EvaluateAnimationNode(Output);
            if (SnapshotWeight > 0.0f)
            {
                BlendRecovery(Output);
            }
            if (bSimHairActive)
            {
                SimulateHairInPose(Output);
            }
            return true;
        }

        virtual bool Evaluate_WithRoot(FPoseContext& Output, FAnimNode_Base* Root) override
        {
            if (SnapshotWeight <= 0.0f && !bSimHairActive) return false;
            EvaluateAnimationNode_WithRoot(Output, Root);
            if (SnapshotWeight > 0.0f)
            {
                BlendRecovery(Output);
            }
            if (bSimHairActive)
            {
                SimulateHairInPose(Output);
            }
            return true;
        }

    private:
        void RebuildHairTopology(const USkeletalMesh* Asset, const UPhysicsAsset* PhysAsset)
        {
            CachedHairMeshAsset = Asset;
            CachedHairPhysicsAsset = PhysAsset;
            HairNodes.Reset();
            HairAnchors.Reset();
            HairColliders.Reset();
            bHasPrevHairMeshPos = false;
            bHasPreviousEvaluationTime = false;
            if (!IsValid(Asset)) return;

            const FReferenceSkeleton& Ref = Asset->GetRefSkeleton();
            const int32 NumBones = Ref.GetNum();
            // A non-hair bone, an unsimulated hair anchor, and a simulated node have distinct IDs.
            // After collider selection this table also carries the nearest simulated ancestor.
            constexpr int32 NonHairBone = -2;
            TArray<int32> HairNodeByBone;
            HairNodeByBone.Init(NonHairBone, NumBones);

            for (int32 BoneIdx = 0; BoneIdx < NumBones; ++BoneIdx)
            {
                const FName BoneName = Ref.GetBoneName(BoneIdx);
                const int32 ParentIdx = Ref.GetParentIndex(BoneIdx);
                const bool bParentIsHair = ParentIdx >= 0 && ParentIdx < BoneIdx && HairNodeByBone[ParentIdx] != NonHairBone;
                if (bParentIsHair || HairBonePolicy::IsHairLike(BoneName)) HairNodeByBone[BoneIdx] = INDEX_NONE;
            }

            // Populate real body/head colliders from the character's PhysicsAsset (Spheres, Capsules, Boxes).
            if (IsValid(PhysAsset))
            {
                for (const TObjectPtr<USkeletalBodySetup>& BodySetupPtr : PhysAsset->SkeletalBodySetups)
                {
                    const USkeletalBodySetup* BodySetup = BodySetupPtr.Get();
                    if (!IsValid(BodySetup)) continue;
                    const int32 BoneIdx = Ref.FindBoneIndex(BodySetup->BoneName);
                    if (!HairNodeByBone.IsValidIndex(BoneIdx) || HairNodeByBone[BoneIdx] != NonHairBone) continue;

                    const FKAggregateGeom& Agg = BodySetup->AggGeom;
                    for (const FKSphereElem& Elem : Agg.SphereElems)
                    {
                        if (!FMath::IsFinite(Elem.Radius) || Elem.Radius <= 0.25f) continue;
                        FHairColliderPrimitive Prim;
                        Prim.MeshBoneIndex = BoneIdx;
                        Prim.Shape = EHairColliderShape::Sphere;
                        Prim.LocalOffset = Elem.Center;
                        Prim.Radius = Elem.Radius;
                        HairColliders.Add(Prim);
                    }
                    for (const FKSphylElem& Elem : Agg.SphylElems)
                    {
                        if (!FMath::IsFinite(Elem.Radius) || Elem.Radius <= 0.25f) continue;
                        FHairColliderPrimitive Prim;
                        Prim.MeshBoneIndex = BoneIdx;
                        Prim.Shape = EHairColliderShape::Capsule;
                        Prim.LocalOffset = Elem.Center;
                        Prim.LocalRotation = Elem.Rotation.Quaternion();
                        Prim.LocalHalfExtents = FVector(0.0, 0.0, FMath::Max(0.0f, Elem.Length * 0.5f));
                        Prim.Radius = Elem.Radius;
                        HairColliders.Add(Prim);
                    }
                    for (const FKBoxElem& Elem : Agg.BoxElems)
                    {
                        const FVector Half(Elem.X * 0.5f, Elem.Y * 0.5f, Elem.Z * 0.5f);
                        if (Half.ContainsNaN() || Half.GetMin() <= 0.25) continue;
                        FHairColliderPrimitive Prim;
                        Prim.MeshBoneIndex = BoneIdx;
                        Prim.Shape = EHairColliderShape::Box;
                        Prim.LocalOffset = Elem.Center;
                        Prim.LocalRotation = Elem.Rotation.Quaternion();
                        Prim.LocalHalfExtents = Half;
                        Prim.Radius = 0.0f;
                        HairColliders.Add(Prim);
                    }
                }
            }

            // Fallback approximate body spheres only when the mesh has no PhysicsAsset primitives.
            if (HairColliders.IsEmpty())
            {
                for (int32 BoneIdx = 0; BoneIdx < NumBones; ++BoneIdx)
                {
                    if (HairNodeByBone[BoneIdx] != NonHairBone) continue;
                    const FString Lower = Ref.GetBoneName(BoneIdx).ToString().ToLower();
                    FHairColliderPrimitive Prim;
                    Prim.MeshBoneIndex = BoneIdx;
                    Prim.Shape = EHairColliderShape::Sphere;
                    if (Lower == TEXT("head") || Lower.EndsWith(TEXT(":head")) || Lower.EndsWith(TEXT("_head")))
                    {
                        Prim.LocalOffset = FVector(0.0, 0.0, 6.0);
                        Prim.Radius = 11.0f;
                        HairColliders.Add(Prim);
                    }
                    else if (Lower == TEXT("neck") || Lower.EndsWith(TEXT(":neck")) || Lower.EndsWith(TEXT("_neck")))
                    {
                        Prim.Radius = 7.0f;
                        HairColliders.Add(Prim);
                    }
                    else if (Lower.Contains(TEXT("spine2")) || Lower.Contains(TEXT("spine_03")) || Lower.Contains(TEXT("chest")) || Lower.Contains(TEXT("upperchest")))
                    {
                        Prim.LocalOffset = FVector(0.0, 0.0, 4.0);
                        Prim.Radius = 13.5f;
                        HairColliders.Add(Prim);
                    }
                    else if (Lower.Contains(TEXT("clavicle")) || Lower.Contains(TEXT("shoulder")))
                    {
                        Prim.Radius = 8.0f;
                        HairColliders.Add(Prim);
                    }
                }
            }

            // Build topological hair simulation chain (parents always appear before children in RefSkeleton).
            for (int32 BoneIdx = 0; BoneIdx < NumBones; ++BoneIdx)
            {
                if (HairNodeByBone[BoneIdx] == NonHairBone) continue;
                const int32 ParentIdx = Ref.GetParentIndex(BoneIdx);
                if (ParentIdx < 0 || ParentIdx >= BoneIdx) continue;
                // Propagate through zero-length helpers and holder bones. Descendants can obtain
                // their nearest simulated ancestor in constant time even for deeply nested rigs.
                const int32 SimulatedParent = FMath::Max<int32>(HairNodeByBone[ParentIdx], INDEX_NONE);
                HairNodeByBone[BoneIdx] = SimulatedParent;
                // Holder bones, including rig:Hair_Root, stay attached to the scalp.
                if (HairBonePolicy::IsHolderRoot(Ref.GetBoneName(BoneIdx)))
                {
                    continue;
                }
                const FTransform& RefLocal = Ref.GetRefBonePose()[BoneIdx];
                const float BoneLen = static_cast<float>(RefLocal.GetLocation().Size());
                if (!FMath::IsFinite(BoneLen) || BoneLen < 0.25f) continue;

                FHairAnimNode Node;
                Node.MeshBoneIndex = BoneIdx;
                Node.ParentMeshBoneIndex = ParentIdx;
                Node.ParentNodeIndex = SimulatedParent;
                Node.ChainDepth = SimulatedParent != INDEX_NONE ? HairNodes[SimulatedParent].ChainDepth + 1 : 0;
                if (SimulatedParent == INDEX_NONE)
                {
                    // Multiple strands often share a single hairRoot/scalp anchor.
                    Node.AnchorIndex = HairAnchors.IndexOfByPredicate([ParentIdx](const FHairAnchor& Anchor)
                        { return Anchor.MeshBoneIndex == ParentIdx; });
                    if (Node.AnchorIndex == INDEX_NONE)
                    {
                        FHairAnchor Anchor;
                        Anchor.MeshBoneIndex = ParentIdx;
                        Node.AnchorIndex = HairAnchors.Add(Anchor);
                    }
                }
                HairNodeByBone[BoneIdx] = HairNodes.Add(Node);
            }
        }

        void SimulateHairInPose(FPoseContext& Output)
        {
            if (HairNodes.IsEmpty()) return;
            const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
            FCSPose<FCompactPose> AnimatedPose;
            AnimatedPose.InitPose(Output.Pose);

            struct FWorldCollider
            {
                EHairColliderShape Shape = EHairColliderShape::Sphere;
                FVector PointA = FVector::ZeroVector;
                FVector PointB = FVector::ZeroVector;
                FQuat WorldRot = FQuat::Identity;
                FVector HalfExtents = FVector::ZeroVector;
                double Radius = 0.0;
            };
            TArray<FWorldCollider, TInlineAllocator<24>> WorldColliders;
            for (const FHairColliderPrimitive& Col : HairColliders)
            {
                const FCompactPoseBoneIndex Index = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Col.MeshBoneIndex));
                if (Index == INDEX_NONE) continue;
                const FTransform BoneWS = Col.bHasRagdollPose ? Col.RagdollBoneWS
                    : AnimatedPose.GetComponentSpaceTransform(Index) * HairMeshWorldTransform;
                if (BoneWS.ContainsNaN()) continue;
                const double UniformScale = BoneWS.GetScale3D().GetAbsMax();
                if (UniformScale < UE_SMALL_NUMBER) continue;

                FWorldCollider WC;
                WC.Shape = Col.Shape;
                if (Col.Shape == EHairColliderShape::Sphere)
                {
                    WC.PointA = BoneWS.TransformPosition(Col.LocalOffset);
                    WC.Radius = static_cast<double>(Col.Radius) * UniformScale;
                }
                else if (Col.Shape == EHairColliderShape::Capsule)
                {
                    const FVector LocalAxis = Col.LocalRotation.RotateVector(FVector(0.0, 0.0, Col.LocalHalfExtents.Z));
                    WC.PointA = BoneWS.TransformPosition(Col.LocalOffset - LocalAxis);
                    WC.PointB = BoneWS.TransformPosition(Col.LocalOffset + LocalAxis);
                    WC.Radius = static_cast<double>(Col.Radius) * UniformScale;
                }
                else
                {
                    WC.PointA = BoneWS.TransformPosition(Col.LocalOffset);
                    WC.WorldRot = (BoneWS.GetRotation() * Col.LocalRotation).GetNormalized();
                    WC.HalfExtents = Col.LocalHalfExtents * BoneWS.GetScale3D().GetAbs();
                }
                WorldColliders.Add(WC);
            }

            const int32 Substeps = V3DHairSimulation::SubstepCount(HairDeltaSeconds);
            const double Dt = Substeps > 0 ? static_cast<double>(HairDeltaSeconds) / Substeps : 0.0;
            const double Underwater = FMath::Clamp(static_cast<double>(HairUnderwaterAlpha), 0.0, 1.0);
            // Underwater physics: strong buoyancy reduces effective gravity, high viscous drag
            // lowers spring frequency and caps angular/linear flutter while swimming or turning.
            const double EffectiveGravity = FMath::Lerp(680.0, 45.0, Underwater);
            const FVector BaseAccelerationWS = HairGravityDirWS * EffectiveGravity;
            const double UnderwaterRelDragDecay = Underwater > KINDA_SMALL_NUMBER
                ? FMath::Exp(-7.5 * Underwater * Dt) : 1.0;
            const double MaxUnderwaterRelSpeed = FMath::Lerp(900.0, 65.0, Underwater);
            const double MaxUnderwaterRelSpeedSq = MaxUnderwaterRelSpeed * MaxUnderwaterRelSpeed;
            V3DHairSimulation::FCriticalStep IntegrationByDepth[5];
            double MaxConeByDepth[5];
            double CosConeByDepth[5];
            double MaxStepAngleByDepth[5];
            double CosMaxStepAngleByDepth[5];
            for (int32 Depth = 0; Depth < 5; ++Depth)
            {
                const double Alpha = static_cast<double>(Depth) / 4.0;
                const double AirFreq = FMath::Lerp(18.0, 11.0, Alpha);
                const double WaterFreq = FMath::Lerp(2.2, 1.25, Alpha);
                const double AirConeDeg = FMath::Lerp(20.0, 38.0, Alpha);
                const double WaterConeDeg = FMath::Lerp(32.0, 56.0, Alpha);
                IntegrationByDepth[Depth] = V3DHairSimulation::MakeCriticalStep(
                    FMath::Lerp(AirFreq, WaterFreq, Underwater), Dt);
                MaxConeByDepth[Depth] = FMath::DegreesToRadians(FMath::Lerp(AirConeDeg, WaterConeDeg, Underwater));
                CosConeByDepth[Depth] = FMath::Cos(MaxConeByDepth[Depth]);
                // Cap underwater angular slew rate (~75..125 deg/s) so swim strokes never whip strands.
                const double WaterMaxAngSpeedRad = FMath::Lerp(2.15, 1.30, Alpha);
                const double StepAngle = Underwater > KINDA_SMALL_NUMBER
                    ? FMath::Lerp(PI, WaterMaxAngSpeedRad * Dt, Underwater) : PI;
                MaxStepAngleByDepth[Depth] = StepAngle;
                CosMaxStepAngleByDepth[Depth] = FMath::Cos(StepAngle);
            }
            for (FHairAnimNode& Node : HairNodes) Node.bSolvedThisEvaluation = false;

            // Reference-skeleton order is parent-first. Write only local hair transforms,
            // preserving every animated body bone and authored local scale.
            for (FHairAnimNode& Node : HairNodes)
            {
                const FCompactPoseBoneIndex BoneIndex = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Node.MeshBoneIndex));
                const FCompactPoseBoneIndex ParentIndex = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Node.ParentMeshBoneIndex));
                if (BoneIndex == INDEX_NONE || ParentIndex == INDEX_NONE)
                {
                    Node.bInitialized = false; // LOD return must not resurrect stale inertia.
                    continue;
                }
                const FHairAnimNode* ParentNode = HairNodes.IsValidIndex(Node.ParentNodeIndex)
                    ? &HairNodes[Node.ParentNodeIndex] : nullptr;
                const FHairAnchor* AnchorSnapshot = HairAnchors.IsValidIndex(Node.AnchorIndex) ? &HairAnchors[Node.AnchorIndex] : nullptr;
                FTransform ParentWS = AnchorSnapshot && AnchorSnapshot->bHasRagdollPose ? AnchorSnapshot->RagdollWorld
                    : AnimatedPose.GetComponentSpaceTransform(ParentIndex) * HairMeshWorldTransform;
                if (ParentNode && ParentNode->bSolvedThisEvaluation)
                {
                    const FCompactPoseBoneIndex AncestorIndex = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(ParentNode->MeshBoneIndex));
                    FCompactPoseBoneIndex Current = ParentIndex;
                    FTransform Intermediate = FTransform::Identity;
                    while (Current != INDEX_NONE && Current != AncestorIndex)
                    {
                        Intermediate = Intermediate * Output.Pose[Current];
                        const FCompactPoseBoneIndex Next = Output.Pose.GetParentBoneIndex(Current);
                        if (Next.GetInt() >= Current.GetInt()) break;
                        Current = Next;
                    }
                    if (Current == AncestorIndex && AncestorIndex != INDEX_NONE)
                        ParentWS = Intermediate * ParentNode->SolvedBoneWS;
                }
                const FTransform Local = Output.Pose[BoneIndex];
                const FTransform AuthoredBoneWS = Local * ParentWS;
                const FVector RestOffset = AuthoredBoneWS.GetLocation() - ParentWS.GetLocation();
                const double Length = RestOffset.Size();
                if (ParentWS.ContainsNaN() || AuthoredBoneWS.ContainsNaN() || !FMath::IsFinite(Length)
                    || Length < 0.25 || ParentWS.GetScale3D().GetAbsMin() < UE_SMALL_NUMBER)
                {
                    Node.bInitialized = false;
                    continue;
                }

                const bool bReset = !Node.bInitialized || bHairTeleported || Node.SimPosWS.ContainsNaN()
                    || Node.VelocityWS.ContainsNaN()
                    || (ParentWS.GetLocation() - Node.PreviousParentWS.GetLocation()).SizeSquared() > FMath::Square(160.0)
                    || FMath::Abs(ParentWS.GetRotation() | Node.PreviousParentWS.GetRotation()) < 0.5;
                if (bReset)
                {
                    Node.SimPosWS = AuthoredBoneWS.GetLocation();
                    Node.VelocityWS = FVector::ZeroVector;
                    Node.PreviousParentWS = ParentWS;
                    Node.bInitialized = true;
                }

                const int32 Depth = FMath::Clamp(Node.ChainDepth, 0, 4);
                const double MaxCone = MaxConeByDepth[Depth];
                const FVector ParentVelocity = HairDeltaSeconds > UE_SMALL_NUMBER
                    ? (ParentWS.GetLocation() - Node.PreviousParentWS.GetLocation()) / HairDeltaSeconds
                    : FVector::ZeroVector;
                FVector SegmentDir = RestOffset / Length;
                const FVector ClampedParentVel = ParentVelocity.GetClampedToMaxSize(140.0);
                const double ParentMoveAtten = 1.0 / (1.0 + ParentVelocity.Size() * 0.008);
                FVector PrevAnchor = Node.PreviousParentWS.GetLocation();
                for (int32 Step = 0; !bReset && Step < Substeps; ++Step)
                {
                    FVector PrevStepDir = (Node.SimPosWS - PrevAnchor).GetSafeNormal();
                    FTransform StepParent;
                    StepParent.Blend(Node.PreviousParentWS, ParentWS, static_cast<float>(Step + 1) / Substeps);
                    StepParent.NormalizeRotation();
                    const FVector Anchor = StepParent.GetLocation();
                    const FVector Target = StepParent.TransformPosition(Local.GetLocation());
                    const FVector RestDir = (Target - Anchor).GetSafeNormal();
                    if (PrevStepDir.IsNearlyZero()) PrevStepDir = RestDir;
                    FVector StepAccelWS = BaseAccelerationWS;
                    if (Underwater > KINDA_SMALL_NUMBER)
                    {
                        const double Phase = HairSimTimeSeconds * 0.72
                            + static_cast<double>(Node.MeshBoneIndex) * 0.47
                            + static_cast<double>(Depth) * 0.65;
                        const double SwayAmp = FMath::Lerp(14.0, 30.0, static_cast<double>(Depth) / 4.0)
                            * Underwater * ParentMoveAtten;
                        StepAccelWS += FVector(
                            FMath::Sin(Phase) * SwayAmp,
                            FMath::Cos(Phase * 0.83) * SwayAmp,
                            FMath::Sin(Phase * 0.57 + 1.1) * (SwayAmp * 0.5));
                        // Gentle hydrodynamic wake trails hair smoothly behind swimming motion.
                        StepAccelWS -= ClampedParentVel * (0.32 * Underwater);
                    }
                    V3DHairSimulation::IntegrateCriticallyDamped(Node.SimPosWS, Node.VelocityWS,
                        Target, StepAccelWS, IntegrationByDepth[Depth]);
                    if (Underwater > KINDA_SMALL_NUMBER)
                    {
                        // Viscous water damps relative-to-scalp velocity strongly so movement never whips strands.
                        FVector RelVel = (Node.VelocityWS - ParentVelocity) * UnderwaterRelDragDecay;
                        if (RelVel.SizeSquared() > MaxUnderwaterRelSpeedSq)
                        {
                            RelVel = RelVel.GetSafeNormal() * MaxUnderwaterRelSpeed;
                        }
                        Node.VelocityWS = ParentVelocity + RelVel;
                    }
                    SegmentDir = (Node.SimPosWS - Anchor).GetSafeNormal();
                    if (SegmentDir.IsNearlyZero()) SegmentDir = RestDir;
                    if (Underwater > KINDA_SMALL_NUMBER && MaxStepAngleByDepth[Depth] > 0.0)
                    {
                        const double DotPrev = FVector::DotProduct(PrevStepDir, SegmentDir);
                        if (DotPrev < CosMaxStepAngleByDepth[Depth])
                        {
                            const FVector SlewAxis = FVector::CrossProduct(PrevStepDir, SegmentDir).GetSafeNormal();
                            if (!SlewAxis.IsNearlyZero())
                            {
                                SegmentDir = FQuat(SlewAxis, MaxStepAngleByDepth[Depth]).RotateVector(PrevStepDir);
                            }
                        }
                    }
                    PrevAnchor = Anchor;

                    // A cone is a hard bend limit, not an elastic spring. The exponential
                    // critical-damping update carries velocity in cm/s, independent of FPS.
                    // Compare cosines instead of evaluating acos for every particle.
                    if (FVector::DotProduct(RestDir, SegmentDir) < CosConeByDepth[Depth])
                    {
                        const FVector Axis = FVector::CrossProduct(RestDir, SegmentDir).GetSafeNormal();
                        SegmentDir = Axis.IsNearlyZero() ? RestDir : FQuat(Axis, MaxCone).RotateVector(RestDir);
                    }
                    Node.SimPosWS = Anchor + SegmentDir * Length;
                    const auto ResolveSphereHit = [&](const FVector& SphereCenter, double EffRadius)
                    {
                        if (EffRadius <= 0.1) return;
                        if ((Node.SimPosWS - SphereCenter).SizeSquared() >= FMath::Square(EffRadius)) return;
                        const FVector ToCenter = SphereCenter - Anchor;
                        const double Distance = ToCenter.Size();
                        if (Distance <= UE_SMALL_NUMBER) return;
                        const FVector CenterDir = ToCenter / Distance;
                        const double MaxDot = (Length * Length + Distance * Distance - EffRadius * EffRadius)
                            / (2.0 * Length * Distance);
                        const double Dot = FVector::DotProduct(SegmentDir, CenterDir);
                        if (MaxDot >= 1.0 || MaxDot <= -1.0 || Dot <= MaxDot)
                        {
                            // Anchor is inside the sphere: slide tangentially to EffRadius without puffing beyond Target.
                            const FVector OutDir = (Node.SimPosWS - SphereCenter).GetSafeNormal();
                            if (!OutDir.IsNearlyZero())
                            {
                                const FVector Pushed = SphereCenter + OutDir * EffRadius;
                                const FVector NewDir = (Pushed - Anchor).GetSafeNormal();
                                if (!NewDir.IsNearlyZero())
                                {
                                    SegmentDir = NewDir;
                                    Node.SimPosWS = Anchor + SegmentDir * Length;
                                    const double InwardSpeed = FVector::DotProduct(Node.VelocityWS - ParentVelocity, OutDir);
                                    if (InwardSpeed < 0.0) Node.VelocityWS -= OutDir * InwardSpeed;
                                }
                            }
                            return;
                        }
                        FVector Tangent = (SegmentDir - CenterDir * Dot).GetSafeNormal();
                        if (Tangent.IsNearlyZero()) Tangent = FVector::VectorPlaneProject(RestDir, CenterDir).GetSafeNormal();
                        if (Tangent.IsNearlyZero()) return;
                        // Intersection of the segment-length sphere and body sphere preserves exact length.
                        SegmentDir = CenterDir * MaxDot + Tangent * FMath::Sqrt(FMath::Max(0.0, 1.0 - MaxDot * MaxDot));
                        Node.SimPosWS = Anchor + SegmentDir * Length;
                        const FVector SurfaceNormal = (Node.SimPosWS - SphereCenter).GetSafeNormal();
                        const double InwardSpeed = FVector::DotProduct(Node.VelocityWS - ParentVelocity, SurfaceNormal);
                        if (InwardSpeed < 0.0) Node.VelocityWS -= SurfaceNormal * InwardSpeed;
                    };

                    for (const FWorldCollider& Col : WorldColliders)
                    {
                        if (Col.Shape == EHairColliderShape::Sphere)
                        {
                            // Clamp effective radius to authored Target distance so rest-pose bangs never puff outward,
                            // while still blocking any deeper penetration into the head/body collider.
                            const double TargetDist = (Target - Col.PointA).Size();
                            const double EffRadius = FMath::Min(Col.Radius, TargetDist);
                            ResolveSphereHit(Col.PointA, EffRadius);
                        }
                        else if (Col.Shape == EHairColliderShape::Capsule)
                        {
                            const FVector TargetClosest = FMath::ClosestPointOnSegment(Target, Col.PointA, Col.PointB);
                            const double TargetDist = (Target - TargetClosest).Size();
                            const double EffRadius = FMath::Min(Col.Radius, TargetDist);
                            const FVector Closest = FMath::ClosestPointOnSegment(Node.SimPosWS, Col.PointA, Col.PointB);
                            ResolveSphereHit(Closest, EffRadius);
                        }
                        else
                        {
                            const FVector LocalTarget = Col.WorldRot.UnrotateVector(Target - Col.PointA);
                            FVector EffHalf = Col.HalfExtents;
                            // Shrink box along axes only if Target already rests inside so hair never puffs outward.
                            if (FMath::Abs(LocalTarget.X) < EffHalf.X && FMath::Abs(LocalTarget.Y) < EffHalf.Y && FMath::Abs(LocalTarget.Z) < EffHalf.Z)
                            {
                                const double DX = EffHalf.X - FMath::Abs(LocalTarget.X);
                                const double DY = EffHalf.Y - FMath::Abs(LocalTarget.Y);
                                const double DZ = EffHalf.Z - FMath::Abs(LocalTarget.Z);
                                if (DX <= DY && DX <= DZ) EffHalf.X = FMath::Abs(LocalTarget.X);
                                else if (DY <= DZ) EffHalf.Y = FMath::Abs(LocalTarget.Y);
                                else EffHalf.Z = FMath::Abs(LocalTarget.Z);
                            }
                            const FVector LocalPos = Col.WorldRot.UnrotateVector(Node.SimPosWS - Col.PointA);
                            if (FMath::Abs(LocalPos.X) < EffHalf.X && FMath::Abs(LocalPos.Y) < EffHalf.Y && FMath::Abs(LocalPos.Z) < EffHalf.Z)
                            {
                                const double PenX = EffHalf.X - FMath::Abs(LocalPos.X);
                                const double PenY = EffHalf.Y - FMath::Abs(LocalPos.Y);
                                const double PenZ = EffHalf.Z - FMath::Abs(LocalPos.Z);
                                FVector LocalPushed = LocalPos;
                                FVector LocalNormal = FVector::ZeroVector;
                                if (PenX <= PenY && PenX <= PenZ)
                                {
                                    const double S = LocalPos.X >= 0.0 ? 1.0 : -1.0;
                                    LocalPushed.X = S * EffHalf.X;
                                    LocalNormal.X = S;
                                }
                                else if (PenY <= PenZ)
                                {
                                    const double S = LocalPos.Y >= 0.0 ? 1.0 : -1.0;
                                    LocalPushed.Y = S * EffHalf.Y;
                                    LocalNormal.Y = S;
                                }
                                else
                                {
                                    const double S = LocalPos.Z >= 0.0 ? 1.0 : -1.0;
                                    LocalPushed.Z = S * EffHalf.Z;
                                    LocalNormal.Z = S;
                                }
                                const FVector WorldPushed = Col.PointA + Col.WorldRot.RotateVector(LocalPushed);
                                const FVector NewDir = (WorldPushed - Anchor).GetSafeNormal();
                                if (!NewDir.IsNearlyZero())
                                {
                                    SegmentDir = NewDir;
                                    Node.SimPosWS = Anchor + SegmentDir * Length;
                                    const FVector WorldNormal = Col.WorldRot.RotateVector(LocalNormal);
                                    const double InwardSpeed = FVector::DotProduct(Node.VelocityWS - ParentVelocity, WorldNormal);
                                    if (InwardSpeed < 0.0) Node.VelocityWS -= WorldNormal * InwardSpeed;
                                }
                            }
                        }
                    }
                    // Positional projection is NOT converted back into velocity. Remove
                    // radial energy and bound only relative motion, retaining parent travel.
                    FVector RelativeVelocity = FVector::VectorPlaneProject(Node.VelocityWS - ParentVelocity, SegmentDir);
                    RelativeVelocity = RelativeVelocity.GetClampedToMaxSize(FMath::Max(120.0, Length * 12.0));
                    Node.VelocityWS = ParentVelocity + RelativeVelocity;
                }

                if (Node.SimPosWS.ContainsNaN() || Node.VelocityWS.ContainsNaN())
                {
                    Node.bInitialized = false;
                    continue;
                }
                // Pause (dt == 0) still follows a moved anchor but creates no new energy.
                SegmentDir = (Node.SimPosWS - ParentWS.GetLocation()).GetSafeNormal();
                if (SegmentDir.IsNearlyZero()) SegmentDir = RestOffset / Length;
                Node.SimPosWS = ParentWS.GetLocation() + SegmentDir * Length;
                FTransform Solved = AuthoredBoneWS;
                Solved.SetLocation(Node.SimPosWS);
                Solved.SetRotation((FQuat::FindBetweenNormals(RestOffset / Length, SegmentDir)
                    * AuthoredBoneWS.GetRotation()).GetNormalized());
                FTransform SolvedLocal = Solved.GetRelativeTransform(ParentWS);
                SolvedLocal.SetScale3D(Local.GetScale3D());
                SolvedLocal.NormalizeRotation();
                if (!SolvedLocal.ContainsNaN())
                {
                    Output.Pose[BoneIndex] = SolvedLocal;
                    Node.SolvedBoneWS = SolvedLocal * ParentWS;
                    Node.bSolvedThisEvaluation = true;
                }
                Node.PreviousParentWS = ParentWS;
            }
        }

        void BlendRecovery(FPoseContext& Output) const
        {
            const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
            for (FCompactPoseBoneIndex Index : Output.Pose.ForEachBoneIndex())
            {
                const int32 MeshIndex = Bones.MakeMeshPoseIndex(Index).GetInt();
                if (const FTransform* Saved = LocalPoseByMeshBone.Find(MeshIndex))
                {
                    FTransform Blended;
                    Blended.Blend(Output.Pose[Index], *Saved, SnapshotWeight);
                    Blended.NormalizeRotation();
                    Output.Pose[Index] = Blended;
                }
            }
        }

        float SnapshotWeight = 0.0f;
        TMap<int32, FTransform> LocalPoseByMeshBone;

        // Weak identity is compared only on the game thread. An unloaded mesh cannot be
        // mistaken for a newly allocated mesh that happens to reuse the same address.
        TWeakObjectPtr<const AActor> CachedOwnerActor;
        TWeakObjectPtr<const UCharacterComponent> CachedCharacterComponent;
        TWeakObjectPtr<const UCharacterMovementComponent> CachedMovementComponent;
        TWeakObjectPtr<const USkeletalMesh> CachedHairMeshAsset;
        TWeakObjectPtr<const UPhysicsAsset> CachedHairPhysicsAsset;
        TArray<FHairAnimNode> HairNodes;
        TArray<FHairAnchor> HairAnchors;
        TArray<FHairColliderPrimitive> HairColliders;
        FTransform HairMeshWorldTransform = FTransform::Identity;
        FVector HairGravityDirWS = FVector(0.0, 0.0, -1.0);
        FVector PrevHairMeshPos = FVector::ZeroVector;
        float HairDeltaSeconds = 1.0f / 60.0f;
        float HairUnderwaterAlpha = 0.0f;
        double HairSimTimeSeconds = 0.0;
        double PreviousEvaluationTime = 0.0;
        bool bHasPreviousEvaluationTime = false;
        bool bWasRagdoll = false;
        bool bHasPrevHairMeshPos = false;
        bool bHairTeleported = false;
        bool bSimHairActive = false;
    };
}

FAnimInstanceProxy* UCharacterAnimInstance::CreateAnimInstanceProxy()
{
    return new FCharacterRecoveryAnimProxy(this);
}

void UCharacterAnimInstance::DestroyAnimInstanceProxy(FAnimInstanceProxy* InProxy)
{
    delete InProxy;
}


namespace CharacterAnimTuning
{
    constexpr float MinDivingVelocity = 1000.0f;
    constexpr float GetUpDelay = 0.2f;
    constexpr float SwimVerticalSpeedInterpRate = 7.0f;
    constexpr float SwimVerticalSpeedReturnInterpRate = 9.0f;
    constexpr float SwimVerticalSpeedDeadZone = 0.01f;
}

void UCharacterAnimInstance::ResetRuntimeAnimationState()
{
    Velocity = FVector::ZeroVector;
    Speed = 0.0f;
    MoveSpeed = 0.0f;
    UpSpeed = 0.0f;
    RotationSpeed = 0.0f;
    YawAngularVelocity = 0.0f;
    PreviousActorForward = FVector::ForwardVector;
    PreviousGravityUp = FVector::UpVector;
    bHasPreviousActorFrame = false;
    bShouldMove = false;
    bIsFlying = false;
    bIsSwimming = false;
    bIsFalling = false;
    bIsGrounded = false;
    bIsCrouch = false;
    bIsDiving = false;
    bIsRagdoll = false;
    bIsGettingUp = false;
    bIsWaterRagdollRecovery = false;
    bRagdollEnvironmentOnGround = false;
    bRagdollEnvironmentInWater = false;
    bTreatRagdollWaterAsGround = false;
    bShouldRecoverRagdollInWater = false;
    RagdollEnvironmentWaterLevel = 0.0f;
    bRagdollMeaningfullySubmerged = false;
    RagdollMaxSubmersionDepth = 0.0f;
    RagdollAverageSubmersionDepth = 0.0f;
    bGetUpTrigger = false;
    IsLieOnBack = 0.0f;
    CapturedMeshLocation = FVector::ZeroVector;
    CapturedMeshRotation = FRotator::ZeroRotator;
    bHasWeaponIK = false;
    WeaponRightHandIKLocationCS = FVector::ZeroVector;
    WeaponRightHandIKRotationCS = FRotator::ZeroRotator;
    WeaponLeftHandIKLocationCS = FVector::ZeroVector;
    WeaponLeftHandIKRotationCS = FRotator::ZeroRotator;
    WeaponMuzzleLocationWS = FVector::ZeroVector;
}


void UCharacterAnimInstance::RefreshWeaponIKState()
{
    bHasWeaponIK = false;
    WeaponRightHandIKLocationCS = FVector::ZeroVector;
    WeaponRightHandIKRotationCS = FRotator::ZeroRotator;
    WeaponLeftHandIKLocationCS = FVector::ZeroVector;
    WeaponLeftHandIKRotationCS = FRotator::ZeroRotator;
    WeaponMuzzleLocationWS = FVector::ZeroVector;

    USkeletalMeshComponent* MeshComponent = GetSkelMeshComponent();
    UWorld* World = GetWorld();
    if (!IsValid(MeshComponent) || !IsValid(World))
    {
        return;
    }

    UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(World);
    AWeaponActor* Weapon = Manager ? Manager->GetEquippedWeaponActor() : nullptr;
    if (!IsValid(Weapon) || Weapon->GetOwner() != GetOwningActor())
    {
        return;
    }

    const FTransform MeshToWorld = MeshComponent->GetComponentTransform();
    const FTransform RightHandCS = Weapon->GetRightHandIKWorldTransform().GetRelativeTransform(MeshToWorld);
    const FTransform LeftHandCS = Weapon->GetLeftHandIKWorldTransform().GetRelativeTransform(MeshToWorld);

    bHasWeaponIK = true;
    WeaponRightHandIKLocationCS = RightHandCS.GetLocation();
    WeaponRightHandIKRotationCS = RightHandCS.Rotator();
    WeaponLeftHandIKLocationCS = LeftHandCS.GetLocation();
    WeaponLeftHandIKRotationCS = LeftHandCS.Rotator();
    WeaponMuzzleLocationWS = Weapon->GetMuzzleWorldLocation();
}

void UCharacterAnimInstance::RefreshCachedReferences()
{
    AActor* Owner = GetOwningActor();
    ACharacterController* Character = IsValid(Owner) ? Cast<ACharacterController>(Owner) : nullptr;
    if (!IsValid(Character))
    {
        Component = nullptr;
        Movement = nullptr;
        return;
    }

    Component = Character->GetCharacterComponent();
    Movement = Character->GetCharacterMovement();
}

void UCharacterAnimInstance::RefreshCharacterAnimationState(float DeltaSeconds)
{
    // 1. Always re-cache the owner/component pair. Runtime mesh replacement can recreate
    // the AnimInstance or swap ownership while the old weak-looking UObject pointers are
    // still technically valid for a frame; relying on the cached pair can leave the AnimBP
    // with stale ragdoll/get-up variables.
    RefreshCachedReferences();

    if (!IsValid(Movement.Get()) || !IsValid(Component.Get()))
    {
        ResetRuntimeAnimationState();
        return;
    }

    const float SafeDeltaSeconds = FMath::IsFinite(DeltaSeconds)
        ? FMath::Max(0.0f, DeltaSeconds) : 0.0f;

    // State-only refreshes happen during physics/recovery transitions. They must
    // not consume the previous yaw or divide an old angle by a new frame time.
    const AActor* AnimationOwner = GetOwningActor();
    const FVector GravityUp = -Movement->GetGravityDirection();
    if (IsValid(AnimationOwner) && !AnimationOwner->GetActorQuat().ContainsNaN())
    {
        const FVector Forward = V3DGravityMath::PlanarForward(AnimationOwner->GetActorQuat(), GravityUp);
        if (!bHasPreviousActorFrame || Component->IsRagdollTransitionInProgress())
        {
            PreviousActorForward = Forward;
            PreviousGravityUp = GravityUp;
            bHasPreviousActorFrame = true;
            YawAngularVelocity = 0.0f;
        }
        else if (SafeDeltaSeconds > SMALL_NUMBER)
        {
            const FVector Transported = FQuat::FindBetweenNormals(PreviousGravityUp, GravityUp).RotateVector(PreviousActorForward);
            const double SinAngle = FVector::DotProduct(FVector::CrossProduct(Transported, Forward), GravityUp);
            const double CosAngle = FMath::Clamp(FVector::DotProduct(Transported, Forward), -1.0, 1.0);
            YawAngularVelocity = FMath::RadiansToDegrees(FMath::Atan2(SinAngle, CosAngle)) / SafeDeltaSeconds;
            PreviousActorForward = Forward;
            PreviousGravityUp = GravityUp;
        }
    }
    else
    {
        YawAngularVelocity = 0.0f;
        bHasPreviousActorFrame = false;
    }
    RotationSpeed = FMath::Clamp(YawAngularVelocity / 180.0f, -1.0f, 1.0f);

    // 3. Refresh the filtered ragdoll water snapshot before animation variables are read.
    Component->RefreshRagdollWaterStateForAnimation();

    // 4. Cache physics data once to avoid duplicate movement queries.
    const FVector CurrentVelocity = Movement->Velocity;
    const FVector CurrentAccel = Movement->GetCurrentAcceleration();

    // 4. Compute speed values with built-in vector helpers.
    Velocity = CurrentVelocity.ContainsNaN() ? FVector::ZeroVector : CurrentVelocity;
    Speed = FVector::VectorPlaneProject(Velocity, GravityUp).Size();
    MoveSpeed = Velocity.Size();

    // 5. Update state flags directly from CharacterMovement and the filtered ragdoll snapshot.
    bIsRagdoll = Component->IsRagdollActive();
    const bool bRagdollLikeState = bIsRagdoll || Component->IsGettingUp() || Component->GetRagdollWeight() > KINDA_SMALL_NUMBER;
    const FCharacterRagdollEnvironmentState RagdollEnvironmentState = Component->GetRagdollEnvironmentState();
    bRagdollEnvironmentOnGround = RagdollEnvironmentState.bIsOnGround;
    bRagdollEnvironmentInWater = RagdollEnvironmentState.bIsInWater;
    bTreatRagdollWaterAsGround = RagdollEnvironmentState.bTreatWaterAsGround;
    bShouldRecoverRagdollInWater = RagdollEnvironmentState.bShouldRecoverInWater;
    RagdollEnvironmentWaterLevel = RagdollEnvironmentState.WaterLevel;
    bRagdollMeaningfullySubmerged = RagdollEnvironmentState.bRagdollMeaningfullySubmerged;
    RagdollMaxSubmersionDepth = RagdollEnvironmentState.RagdollMaxSubmersionDepth;
    RagdollAverageSubmersionDepth = RagdollEnvironmentState.RagdollAverageSubmersionDepth;

    float DetectedRagdollWaterLevel = RagdollEnvironmentState.WaterLevel;
    const bool bRagdollWaterTreatedAsGround = bRagdollLikeState && RagdollEnvironmentState.bTreatWaterAsGround;
    const bool bRagdollBodyDetectedInWater = bRagdollLikeState && !bRagdollWaterTreatedAsGround && Component->FindRagdollWaterLevel(DetectedRagdollWaterLevel);
    const bool bMovementCurrentlyFlying = Movement->IsFlying();
    const bool bMovementCurrentlySwimming = Movement->IsSwimming();
    const bool bCurrentWaterAnimationAllowed = !bMovementCurrentlyFlying
        && !bRagdollWaterTreatedAsGround
        && (bRagdollBodyDetectedInWater || (bMovementCurrentlySwimming && !Movement->IsMovingOnGround()));
    const bool bComponentWaterRagdollState = Component->IsWaterRagdollAnimationState() && bCurrentWaterAnimationAllowed;
    const bool bKeepSwimmingAfterWaterRagdoll = Component->ShouldKeepSwimmingAfterWaterRagdoll() && bCurrentWaterAnimationAllowed;
    const bool bMovementSwimming = !bMovementCurrentlyFlying
        && bMovementCurrentlySwimming
        && (!bRagdollLikeState || bComponentWaterRagdollState || bRagdollBodyDetectedInWater || bKeepSwimmingAfterWaterRagdoll);
    const bool bWaterRagdollState = bComponentWaterRagdollState
        || bRagdollBodyDetectedInWater
        || (bRagdollLikeState && bMovementSwimming)
        || bKeepSwimmingAfterWaterRagdoll;
    const bool bWaterRagdollRecovery = (Component->IsRecoveringRagdollInWater() && bCurrentWaterAnimationAllowed) || (Component->IsGettingUp() && bWaterRagdollState);
    bIsWaterRagdollRecovery = bWaterRagdollRecovery;
    bIsSwimming = !bMovementCurrentlyFlying && (bMovementSwimming || bWaterRagdollState || bKeepSwimmingAfterWaterRagdoll);
    bIsFlying = bMovementCurrentlyFlying;
    bIsGrounded = Movement->IsMovingOnGround() || (bRagdollLikeState && RagdollEnvironmentState.bIsOnGround && !RagdollEnvironmentState.bShouldRecoverInWater);
    bIsFalling = Movement->IsFalling() && !bIsSwimming && !bIsFlying && !bIsGrounded;
    bIsCrouch = !bRagdollLikeState && Movement->IsCrouching();
    // ABP_Humanoid has only one exit from Ragdoll: bIsGettingUp -> GetUp.
    // GetUp itself selects AS_Treading_Water with bIsSwimming. Suppressing this
    // flag underwater leaves the native blend targeting Ragdoll's AS_Falling pose.
    bIsGettingUp = Component->IsGettingUp();
    bGetUpTrigger = bIsGettingUp && (bWaterRagdollRecovery
        || Component->GetRagdollWeight()
            < (CharacterConstants::MaxRagdollWeight - CharacterAnimTuning::GetUpDelay));
    IsLieOnBack = Component->IsLieOnBack() ? 1.0f: 0.0f;
    CapturedMeshLocation = Component->GetCapturedMeshLocation();
    CapturedMeshRotation = Component->GetCapturedMeshRotation();
    RefreshWeaponIKState();

    // 6. Movement intent: acceleration must be non-zero and speed must be visible.
    // Built-in IsNearlyZero keeps this branch cheap and readable.
    bShouldMove = !bRagdollLikeState && !CurrentAccel.ContainsNaN() && !CurrentAccel.IsNearlyZero() && Speed > 3.0f;

    // 7. Vertical swim ratio with temporal smoothing.
    // Surface correction can clamp Velocity.Z instantly, but the animation graph
    // should see a continuous up/down value so swim poses do not pop on sharp input
    // changes, ceiling hits, or mode transitions.
    const float MaxSwim = Movement->MaxSwimSpeed;
    const float TargetUpSpeed = (bIsSwimming && MaxSwim > KINDA_SMALL_NUMBER)
        ? FMath::Clamp(FVector::DotProduct(Velocity, GravityUp) / MaxSwim, -0.9f, 0.9f)
        : 0.0f;
    const float UpSpeedInterpRate = bIsSwimming
        ? CharacterAnimTuning::SwimVerticalSpeedInterpRate
        : CharacterAnimTuning::SwimVerticalSpeedReturnInterpRate;
    UpSpeed = FMath::FInterpTo(UpSpeed, TargetUpSpeed, SafeDeltaSeconds, UpSpeedInterpRate);
    if (FMath::Abs(UpSpeed) < CharacterAnimTuning::SwimVerticalSpeedDeadZone
        && FMath::Abs(TargetUpSpeed) < CharacterAnimTuning::SwimVerticalSpeedDeadZone)
    {
        UpSpeed = 0.0f;
    }

    // 8. Diving state and ground trace.
    // Keep owner lookup inside the branch so normal animation frames do no extra work.

    if (!bWaterRagdollState && bIsSwimming && FVector::DotProduct(Velocity, GravityUp) < -CharacterAnimTuning::MinDivingVelocity)
    {
        // Use the already-known movement location as the trace start.
        const FVector Start = Movement->GetActorLocation();
        // End is derived from current downward speed so fast dives trace farther.
        const float TraceDistance = CharacterAnimTuning::MinDivingVelocity
            + FMath::Abs(FVector::DotProduct(Velocity, GravityUp)) * FMath::Min(SafeDeltaSeconds, 1.0f);
        const FVector End = Start - GravityUp * TraceDistance;

        // Cache CharacterOwner once for the raycast.
        if (ACharacter *Owner = Movement->GetCharacterOwner())
        {
            if(FPhysicsHelper::Raycast(Owner, Start, End))
            {
                bIsDiving = false;
            }
            else
            {
                bIsDiving = true;
            }
        }
        else
        {
            UE_LOG(LogTemp, Warning, TEXT("Diving Ground Check: CharacterMovement's Owner Actor is nullptr."));
            bIsDiving = false;
        }
    }
    else
    {
        bIsDiving = false; // Reset when the dive condition is not active.
    }
}

void UCharacterAnimInstance::PlayFootstep(EControllerHand FootSide)
{
    // Notify dispatch is on the game thread. Never access the owner from a thread-safe AnimBP graph.
    if (!IsInGameThread()) return;
    auto* Character = Cast<ACharacterController>(GetOwningActor());
    USkeletalMeshComponent* Mesh = GetSkelMeshComponent();
    if (!IsValid(Character) || !IsValid(Mesh) || Character->GetMesh() != Mesh) return;
    Character->TriggerFootstepTrace(FootSide);
}


void UCharacterAnimInstance::AnimNotify_FootstepLeft() { PlayFootstep(EControllerHand::Left); }
void UCharacterAnimInstance::AnimNotify_FootstepRight() { PlayFootstep(EControllerHand::Right); }

void UCharacterAnimInstance::NativeUpdateAnimation(float DeltaSeconds)
{
    Super::NativeUpdateAnimation(DeltaSeconds);
    RefreshCharacterAnimationState(DeltaSeconds);
}

void UCharacterAnimInstance::NativeInitializeAnimation()
{
    Super::NativeInitializeAnimation();
    ResetRuntimeAnimationState();
    RefreshCachedReferences();
    RefreshCharacterAnimationState(0.0f);
    if (auto* Character=Cast<ACharacterController>(GetOwningActor()))
        InstallModelAnimations(Character->GetModelAnimations());
}

UAnimSequence* UCharacterAnimInstance::ResolveModelAnimation(UAnimSequence* DefaultSequence) const
{
    const auto* Replacement=ModelSequenceOverrides.Find(DefaultSequence);
    return Replacement?Replacement->Get():DefaultSequence;
}
UBlendSpace* UCharacterAnimInstance::ResolveModelBlendSpace(UBlendSpace* DefaultBlendSpace) const
{
    const auto* Replacement=ModelBlendSpaceOverrides.Find(DefaultBlendSpace);
    return Replacement?Replacement->Get():DefaultBlendSpace;
}
void UCharacterAnimInstance::InstallModelAnimations(const TMap<FName, TObjectPtr<UAnimSequence>>& Clips)
{
    check(IsInGameThread());
    if (auto* Mesh=GetSkelMeshComponent()) Mesh->HandleExistingParallelEvaluationTask(true,true);
    ModelSequenceOverrides.Reset();ModelBlendSpaceOverrides.Reset();
    if (Clips.IsEmpty()) return;
    TArray<FName> Names;Clips.GetKeys(Names);Names.Sort(FNameLexicalLess());
    TMap<FString,UAnimSequence*> Named;
    for (const FName Name:Names)
    {
        const FString Canonical=V3DModelAnimation::ResolveAnimationKey(Name.ToString());
        if (Canonical.IsEmpty()) continue;
        if (Named.Contains(Canonical))
        {
            // Explicit canonical spelling wins over an alias, independently of map iteration order.
            if (!Name.ToString().Equals(Canonical,ESearchCase::IgnoreCase)) continue;
        }
        if (const TObjectPtr<UAnimSequence>* FoundClip = Clips.Find(Name); FoundClip && IsValid(*FoundClip)) Named.Add(Canonical, *FoundClip);
    }
    const auto FindReplacement=[&](UAnimSequence* Default)->UAnimSequence*
    {
        if (!Default) return nullptr;
        for (const FString& Key:V3DModelAnimation::GetAnimationCandidates(Default->GetName()))
            if (UAnimSequence** Clip=Named.Find(Key)) return *Clip;
        return nullptr;
    };
    for (UAnimSequence* Default:DefaultModelSequences)
        if (UAnimSequence* Replacement=FindReplacement(Default)) ModelSequenceOverrides.Add(Default,Replacement);
    for (UBlendSpace* Default:DefaultModelBlendSpaces)
    {
        if (!Default) continue;
        TMap<UObject*,UObject*> Replacements;
        for (const FBlendSample& Sample:Default->GetBlendSamples())
            if (UAnimSequence* Replacement=FindReplacement(Sample.Animation)) Replacements.Add(Sample.Animation,Replacement);
        if (Replacements.IsEmpty()) continue;
        UBlendSpace* Instance=DuplicateObject<UBlendSpace>(Default,this);
        if (!Instance) continue;
        Instance->SetFlags(RF_Transient);
        Instance->ClearFlags(RF_Public|RF_Standalone);
        // Runtime serialization visits sample UPROPERTY references; no editor-only sample mutation API.
        // Preserve sample coordinates, triangulation and the original BlendSpace asset.
        FArchiveReplaceObjectRef<UObject> Replace(Instance,Replacements,
            EArchiveReplaceObjectFlags::IgnoreOuterRef|EArchiveReplaceObjectFlags::IgnoreArchetypeRef);
        // glTF clips carry no UE sync markers. Clear the copied marker list before disabling
        // marker sync so neither sample blending nor an AnimBP sync group uses stale markers.
        // Use the UAnimationAsset virtual interface: UBlendSpace's internal marker validator
        // is not exported from Engine in modular installed builds (including Mac arm64).
        UAnimationAsset* RuntimeAnimation = Instance;
        if (TArray<FName>* MarkerNames = RuntimeAnimation->GetUniqueMarkerNames())
        {
            MarkerNames->Reset();
        }
        Instance->bAllowMarkerBasedSync = false;
        ModelBlendSpaceOverrides.Add(Default,Instance);
    }
}
