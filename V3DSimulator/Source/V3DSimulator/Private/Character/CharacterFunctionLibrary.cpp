// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file CharacterFunctionLibrary.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Character/CharacterFunctionLibrary.h"
#include "Character/HairBonePolicy.h"
#include "System/MacroLibrary.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/RigidBodyIndexPair.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "Components/SkeletalMeshComponent.h"
#include "PhysicsEngine/ShapeElem.h"
#include "PhysicsEngine/ConstraintInstance.h"
#include "PhysicsEngine/PhysicsConstraintTemplate.h"
#include "Engine/SkeletalMesh.h"
#include "Animation/Skeleton.h"
#include "Misc/PackageName.h" // GetTransientPackage
#include "ReferenceSkeleton.h"
#include "UObject/UnrealType.h"
#include "Engine/World.h"
#include "CollisionQueryParams.h"

#define SECONDARY_BODY_RADIUS 1.0f
#define BONE_HAIR_ROOT_WEIGHT 1.0f

namespace SecondaryPhysicsTuning
{
    // Keep hair body mass large enough (150g) to prevent extreme inverse-inertia (1/I)
    // Chaos solver impulses / AccumulatedImpulse NaN. ParentDominates + ContactTransferScale=0
    // + ECR_Ignore keep hair completely weightless on the character.
    constexpr float HairBodyMassKg = 0.15f;
    // Smooth aerodynamic drag + rotational damping to prevent whipping/popping during fast travel.
    // Lower world-space linear damping prevents high-speed character movement from dragging hair backward.
    constexpr float HairLinearDamping = 1.1f;
    constexpr float HairAngularDamping = 8.5f;
    constexpr float HairMaxAngularVelocityDeg = 220.0f;
    constexpr float HairMaxDepenetrationVelocity = 40.0f;
    constexpr float HairMaxRelativeLinearSpeedCmPerSec = 220.0f;
    constexpr float HairSwingLimitDegrees = 30.0f;
    constexpr float HairTwistLimitDegrees = 18.0f;
    constexpr float HairAngularDriveStiffness = 30.0f;
    constexpr float HairAngularDriveDamping = 8.5f;
    constexpr float HairProjectionLinearToleranceCm = 2.0f;
    constexpr float HairProjectionAngularToleranceDeg = 15.0f;
    constexpr float HairSoftLimitStiffness = 45.0f;
    constexpr float HairSoftLimitDamping = 9.0f;
    constexpr float DynamicSwingLimitDegrees = 32.0f;
    constexpr float DynamicTwistLimitDegrees = 20.0f;
}

FTransform UCharacterFunctionLibrary::GetBoneDeltaTransform(const USkeletalMesh &MeshAsset, const int32 BoneIndex, const int32 InParentIndex)
{
    const FReferenceSkeleton& RefSkeleton = MeshAsset.GetRefSkeleton();
    if (!RefSkeleton.GetRefBonePose().IsValidIndex(BoneIndex))
    {
        return FTransform::Identity;
    }

    FTransform Transform = RefSkeleton.GetRefBonePose()[BoneIndex];
    int32 ParentIndex = RefSkeleton.GetParentIndex(BoneIndex);
    int32 SafetyCounter = 0;
    const int32 MaxBoneCount = RefSkeleton.GetNum();

    while (ParentIndex > INDEX_NONE && ParentIndex != InParentIndex && SafetyCounter++ < MaxBoneCount)
    {
        if (!RefSkeleton.GetRefBonePose().IsValidIndex(ParentIndex))
        {
            return FTransform::Identity;
        }
        Transform *= RefSkeleton.GetRefBonePose()[ParentIndex];
        ParentIndex = RefSkeleton.GetParentIndex(ParentIndex);
    }
    return Transform.ContainsNaN() ? FTransform::Identity : Transform;
}

// Both hairRoot and dynRoot chains belong exclusively to the animation solver.
// Both paths share the same hair classification, including imported namespaces,
// so full ragdoll never reclaims a strand owned by animation.
namespace SecondaryMotionRouting
{
    static bool IsHairLikeBoneName(const FName BoneName)
    {
        return HairBonePolicy::IsHairLike(BoneName);
    }

    // Facial, eye, and cosmetic attachment bones must stay rigidly attached to their parent
    // head/skull bone during full ragdoll instead of simulating as loose rigid bodies.
    static bool IsFacialOrEyeBoneName(const FName BoneName)
    {
        const HairBonePolicy::FNormalizedName Name(BoneName);
        return Name.Contains(TEXT("eye"))
            || Name.Contains(TEXT("pupil"))
            || Name.Contains(TEXT("iris"))
            || Name.Contains(TEXT("brow"))
            || Name.Contains(TEXT("lash"))
            || Name.Contains(TEXT("jaw"))
            || Name.Contains(TEXT("mouth"))
            || Name.Contains(TEXT("tongue"))
            || Name.Contains(TEXT("tooth"))
            || Name.Contains(TEXT("teeth"))
            || Name.Contains(TEXT("lip"))
            || Name.Contains(TEXT("cheek"))
            || Name.Contains(TEXT("nose"))
            || Name.Contains(TEXT("facial"));
    }

    static bool MatchesCanonicalRoot(const FName BoneName, const TCHAR* CanonicalRoot)
    {
        if (BoneName == FName(CanonicalRoot))
        {
            return true;
        }
        const HairBonePolicy::FNormalizedName Bone(BoneName);
        const HairBonePolicy::FNormalizedName Canonical{FName(CanonicalRoot)};
        return Bone.EndsWith(Canonical.GetData());
    }

    static bool IsBoneInSubtree(const USkeletalMeshComponent& SkeletalMesh, FName BoneName, const FName RootBone)
    {
        const int32 MaxDepth = FMath::Max(1, SkeletalMesh.GetNumBones());
        for (int32 Depth = 0; Depth < MaxDepth && BoneName != NAME_None; ++Depth)
        {
            if (BoneName == RootBone)
            {
                return true;
            }
            const FName Parent = SkeletalMesh.GetParentBone(BoneName);
            if (Parent == BoneName)
            {
                break;
            }
            BoneName = Parent;
        }
        return false;
    }

    static void GatherHairPhysicsRoots(const USkeletalMeshComponent& SkeletalMesh, TArray<FName>& OutRoots)
    {
        OutRoots.Reset();
        const FName Canonical(BONE_HAIR_ROOT);
        if (SkeletalMesh.GetBoneIndex(Canonical) != INDEX_NONE)
        {
            OutRoots.Add(Canonical);
        }

        const int32 BoneCount = SkeletalMesh.GetNumBones();
        for (int32 BoneIndex = 0; BoneIndex < BoneCount; ++BoneIndex)
        {
            const FName BoneName = SkeletalMesh.GetBoneName(BoneIndex);
            if (MatchesCanonicalRoot(BoneName, BONE_HAIR_ROOT))
            {
                OutRoots.AddUnique(BoneName);
                continue;
            }
            if (!IsHairLikeBoneName(BoneName))
            {
                continue;
            }
            const FName Parent = SkeletalMesh.GetParentBone(BoneName);
            if (Parent == NAME_None || !IsHairLikeBoneName(Parent))
            {
                OutRoots.AddUnique(BoneName);
            }
        }
    }

    static void GatherHairPhysicsRoots(const USkeletalMesh& MeshAsset, TArray<FName>& OutRoots)
    {
        OutRoots.Reset();
        const FReferenceSkeleton& RefSkeleton = MeshAsset.GetRefSkeleton();
        const FName Canonical(BONE_HAIR_ROOT);
        if (RefSkeleton.FindBoneIndex(Canonical) != INDEX_NONE)
        {
            OutRoots.Add(Canonical);
        }

        for (int32 BoneIndex = 0; BoneIndex < RefSkeleton.GetNum(); ++BoneIndex)
        {
            const FName BoneName = RefSkeleton.GetBoneName(BoneIndex);
            if (MatchesCanonicalRoot(BoneName, BONE_HAIR_ROOT))
            {
                OutRoots.AddUnique(BoneName);
                continue;
            }
            if (!IsHairLikeBoneName(BoneName))
            {
                continue;
            }
            const int32 ParentIndex = RefSkeleton.GetParentIndex(BoneIndex);
            const FName Parent = ParentIndex != INDEX_NONE ? RefSkeleton.GetBoneName(ParentIndex) : NAME_None;
            if (Parent == NAME_None || !IsHairLikeBoneName(Parent))
            {
                OutRoots.AddUnique(BoneName);
            }
        }
    }

    static void GatherDynPhysicsRoots(const USkeletalMeshComponent& SkeletalMesh, TArray<FName>& OutRoots)
    {
        OutRoots.Reset();
        const FName Canonical(BONE_DYN_ROOT);
        if (SkeletalMesh.GetBoneIndex(Canonical) != INDEX_NONE)
        {
            OutRoots.Add(Canonical);
            return;
        }
        for (int32 BoneIndex = 0; BoneIndex < SkeletalMesh.GetNumBones(); ++BoneIndex)
        {
            const FName BoneName = SkeletalMesh.GetBoneName(BoneIndex);
            if (MatchesCanonicalRoot(BoneName, BONE_DYN_ROOT))
            {
                OutRoots.AddUnique(BoneName);
            }
        }
    }

    static void GatherDynPhysicsRoots(const USkeletalMesh& MeshAsset, TArray<FName>& OutRoots)
    {
        OutRoots.Reset();
        const FReferenceSkeleton& RefSkeleton = MeshAsset.GetRefSkeleton();
        const FName Canonical(BONE_DYN_ROOT);
        if (RefSkeleton.FindBoneIndex(Canonical) != INDEX_NONE)
        {
            OutRoots.Add(Canonical);
            return;
        }
        for (int32 BoneIndex = 0; BoneIndex < RefSkeleton.GetNum(); ++BoneIndex)
        {
            const FName BoneName = RefSkeleton.GetBoneName(BoneIndex);
            if (MatchesCanonicalRoot(BoneName, BONE_DYN_ROOT))
            {
                OutRoots.AddUnique(BoneName);
            }
        }
    }

    static bool IsHairPhysicsBone(const USkeletalMeshComponent& SkeletalMesh, FName BoneName)
    {
        for (int32 Depth = 0; Depth < SkeletalMesh.GetNumBones() && BoneName != NAME_None; ++Depth)
        {
            // A normalized hairRoot already contains "hair". Do not normalize it twice.
            if (IsHairLikeBoneName(BoneName))
            {
                return true;
            }
            const FName Parent = SkeletalMesh.GetParentBone(BoneName);
            if (Parent == BoneName) break;
            BoneName = Parent;
        }
        return false;
    }

    static bool IsSecondaryPhysicsBone(const USkeletalMeshComponent& SkeletalMesh, const FName BoneName)
    {
        if (BoneName == NAME_None)
        {
            return false;
        }

        FName CurrentBone = BoneName;
        const int32 MaxDepth = FMath::Max(1, SkeletalMesh.GetNumBones());
        for (int32 Depth = 0; Depth < MaxDepth && CurrentBone != NAME_None; ++Depth)
        {
            // One conversion per ancestor; no persistent cache can outlive a mesh replacement.
            const HairBonePolicy::FNormalizedName Name(CurrentBone);
            if (Name.EndsWith(TEXT("dynroot")) || HairBonePolicy::IsHairLike(Name))
            {
                return true;
            }
            const FName ParentBone = SkeletalMesh.GetParentBone(CurrentBone);
            if (ParentBone == CurrentBone)
            {
                break;
            }
            CurrentBone = ParentBone;
        }
        return false;
    }
}

bool UCharacterFunctionLibrary::IsSecondaryPhysicsBone(const USkeletalMeshComponent& Mesh, const FName BoneName)
{
    return SecondaryMotionRouting::IsSecondaryPhysicsBone(Mesh, BoneName);
}

void UCharacterFunctionLibrary::ConfigureHairPhysics(USkeletalMeshComponent& SkeletalMesh)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("ConfigureHairPhysics must run on the game thread"))) return;
    const UPhysicsAsset* Asset = SkeletalMesh.GetPhysicsAsset();
    if (!IsValid(Asset)) return;

    // Operate on this component's bodies, never mutate a shared default PhysicsAsset.
    // Profile changes (CharacterMesh/Ragdoll) can restore blocking responses, so
    // reapply the policy both after activation and after physics-state recreation.
    for (const USkeletalBodySetup* Setup : Asset->SkeletalBodySetups)
    {
        if (!IsValid(Setup) || !SecondaryMotionRouting::IsHairPhysicsBone(SkeletalMesh, Setup->BoneName)) continue;
        FBodyInstance* Body = SkeletalMesh.GetBodyInstance(Setup->BoneName, false);
        if (!Body || !Body->IsValidBodyInstance()) continue;
        Body->SetResponseToAllChannels(ECR_Ignore);
        if (!FMath::IsNearlyEqual(Body->LinearDamping, SecondaryPhysicsTuning::HairLinearDamping)
            || !FMath::IsNearlyEqual(Body->AngularDamping, SecondaryPhysicsTuning::HairAngularDamping))
        {
            Body->LinearDamping = SecondaryPhysicsTuning::HairLinearDamping;
            Body->AngularDamping = SecondaryPhysicsTuning::HairAngularDamping;
            Body->UpdateDampingProperties();
        }
        if (!Body->bOverrideMass || !FMath::IsNearlyEqual(Body->GetMassOverride(), SecondaryPhysicsTuning::HairBodyMassKg, UE_SMALL_NUMBER))
        {
            Body->SetMassOverride(SecondaryPhysicsTuning::HairBodyMassKg, true);
            Body->UpdateMassProperties();
        }
        Body->SetMaxAngularVelocityInRadians(FMath::DegreesToRadians(SecondaryPhysicsTuning::HairMaxAngularVelocityDeg), false, true);
        Body->SetMaxDepenetrationVelocity(SecondaryPhysicsTuning::HairMaxDepenetrationVelocity);
    }

    for (const UPhysicsConstraintTemplate* Template : Asset->ConstraintSetup)
    {
        if (!IsValid(Template)) continue;
        const FConstraintInstance& Definition = Template->DefaultInstance;
        if (!SecondaryMotionRouting::IsHairPhysicsBone(SkeletalMesh, Definition.ConstraintBone1)) continue;
        if (FConstraintInstance* Joint = SkeletalMesh.FindConstraintInstance(Definition.JointName))
        {
            if (!Joint->IsParentDominatesEnabled()) Joint->EnableParentDominates();
            // Lock all three linear axes and enable Chaos projection so hair joints can pivot naturally
            // without stretching behind the head during fast locomotion or async physics substeps.
            Joint->SetLinearXLimit(LCM_Locked, 0.0f);
            Joint->SetLinearYLimit(LCM_Locked, 0.0f);
            Joint->SetLinearZLimit(LCM_Locked, 0.0f);
            Joint->ProfileInstance.bEnableProjection = true;
            Joint->ProfileInstance.ProjectionLinearTolerance = SecondaryPhysicsTuning::HairProjectionLinearToleranceCm;
            Joint->ProfileInstance.ProjectionAngularTolerance = SecondaryPhysicsTuning::HairProjectionAngularToleranceDeg;
            Joint->UpdateLinearLimit();
            // Preserve intentionally locked/free authored axes; tighten limited hair axes only.
            if (Joint->GetAngularSwing1Motion() == ACM_Limited
                && Joint->GetAngularSwing1Limit() > SecondaryPhysicsTuning::HairSwingLimitDegrees)
                Joint->SetAngularSwing1Limit(ACM_Limited, SecondaryPhysicsTuning::HairSwingLimitDegrees);
            if (Joint->GetAngularSwing2Motion() == ACM_Limited
                && Joint->GetAngularSwing2Limit() > SecondaryPhysicsTuning::HairSwingLimitDegrees)
                Joint->SetAngularSwing2Limit(ACM_Limited, SecondaryPhysicsTuning::HairSwingLimitDegrees);
            if (Joint->GetAngularTwistMotion() == ACM_Limited
                && Joint->GetAngularTwistLimit() > SecondaryPhysicsTuning::HairTwistLimitDegrees)
                Joint->SetAngularTwistLimit(ACM_Limited, SecondaryPhysicsTuning::HairTwistLimitDegrees);
            Joint->SetAngularDriveMode(EAngularDriveMode::SLERP);
            Joint->SetOrientationDriveSLERP(true);
            Joint->SetAngularVelocityDriveSLERP(true);
            Joint->SetAngularDriveParams(
                SecondaryPhysicsTuning::HairAngularDriveStiffness,
                SecondaryPhysicsTuning::HairAngularDriveDamping,
                0.0f);
            Joint->SetAngularOrientationTarget(FQuat::Identity);
            Joint->SetAngularVelocityTarget(FVector::ZeroVector);
            Joint->SetContactTransferScale(0.0f);
            Joint->SetDisableCollision(true);
        }
    }
}

void UCharacterFunctionLibrary::ConfigureBodyPhysics(
    USkeletalMeshComponent &SkeletalMesh,
    const FName &RootBone,
    const bool bSimulate,
    const float BlendWeight,
    const bool bIncludeSelf)
{
    if (SkeletalMesh.GetBoneIndex(RootBone) == INDEX_NONE)
    {
        return;
    }

    if (!bSimulate)
    {
        SkeletalMesh.SetAllBodiesBelowSimulatePhysics(RootBone, false, bIncludeSelf);
        SkeletalMesh.SetEnableGravityOnAllBodiesBelow(false, RootBone, bIncludeSelf);
        SkeletalMesh.SetAllBodiesBelowPhysicsBlendWeight(RootBone, 0.0f, false, bIncludeSelf);
        SkeletalMesh.SetAllBodiesBelowPhysicsDisabled(RootBone, true, bIncludeSelf);
        return;
    }

    // Repair actual body instances after asset/state recreation. Change simulation state
    // only when necessary so periodic audits preserve velocity and sleeping bodies.
    SkeletalMesh.SetAllBodiesBelowPhysicsDisabled(RootBone, false, true);

    const int32 BoneCount = SkeletalMesh.GetNumBones();
    for (int32 BoneIndex = 0; BoneIndex < BoneCount; ++BoneIndex)
    {
        const FName BoneName = SkeletalMesh.GetBoneName(BoneIndex);
        if (!SecondaryMotionRouting::IsBoneInSubtree(SkeletalMesh, BoneName, RootBone))
        {
            continue;
        }

        FBodyInstance* Body = SkeletalMesh.GetBodyInstance(BoneName);
        if (!Body || !Body->IsValidBodyInstance())
        {
            continue;
        }

        const bool bIsAnchor = BoneName == RootBone && !bIncludeSelf;
        Body->SetPhysicsDisabled(false);
        Body->SetUpdateKinematicFromSimulation(false);
        const bool bWasSimulating = Body->IsInstanceSimulatingPhysics();
        if (bWasSimulating != !bIsAnchor)
        {
            Body->SetInstanceSimulatePhysics(!bIsAnchor, true, true);
        }
        Body->SetEnableGravity(!bIsAnchor);
        Body->PhysicsBlendWeight = bIsAnchor ? 0.0f : BlendWeight;
        if (!bIsAnchor && !bWasSimulating)
        {
            Body->WakeInstance();
        }
    }

    // Explicit holder roots stay animation-driven in normal motion. Discovered strands
    // include their first bone and use the parent body as their kinematic anchor.
    if (!bIncludeSelf)
    {
        SkeletalMesh.SetBodySimulatePhysics(RootBone, false);
        SkeletalMesh.SetEnableBodyGravity(false, RootBone);
        if (FBodyInstance* RootBody = SkeletalMesh.GetBodyInstance(RootBone); RootBody && RootBody->IsValidBodyInstance())
        {
            RootBody->SetPhysicsDisabled(false);
            RootBody->SetUpdateKinematicFromSimulation(false);
            RootBody->PhysicsBlendWeight = 0.0f;
        }
    }
}

void UCharacterFunctionLibrary::SetBodiesBelowPhysics(
    USkeletalMeshComponent &SkeletalMesh,
    const bool bWakeSecondaryBodies)
{
    // Partial ragdoll requires physics blending to remain enabled even while the component itself is
    // not in full-ragdoll mode. Non-secondary bodies keep zero blend weight, so this does not promote
    // normal character bodies into simulation.
    // CharacterMesh is commonly QueryOnly. Partial Chaos simulation still needs physics
    // enabled on the component; preserve the profile's channel responses.
    if (SkeletalMesh.GetCollisionEnabled() != ECollisionEnabled::QueryAndPhysics)
    {
        SkeletalMesh.SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
    }
    SkeletalMesh.SetEnablePhysicsBlending(true);
    SkeletalMesh.KinematicBonesUpdateType = EKinematicBonesUpdateToPhysics::SkipSimulatingBones;
    SkeletalMesh.PhysicsTransformUpdateMode = EPhysicsTransformUpdateMode::ComponentTransformIsKinematic;
    SkeletalMesh.bDeferKinematicBoneUpdate = false;
    SkeletalMesh.bSkipKinematicUpdateWhenInterpolating = false;
    SkeletalMesh.bUpdateMeshWhenKinematic = false;
    SkeletalMesh.bUpdateJointsFromAnimation = false;
    SkeletalMesh.SetTeleportDistanceThreshold(120.0f);
    SkeletalMesh.SetTeleportRotationThreshold(90.0f);

    // The native critically damped solver in UCharacterAnimInstance owns visual hair.
    // Keep hair bodies kinematic so Chaos does not overwrite or independently drive the
    // same chain. Other body contacts and imported constraints still need runtime validation.
    TArray<FName> HairRoots;
    SecondaryMotionRouting::GatherHairPhysicsRoots(SkeletalMesh, HairRoots);
    for (const FName HairRoot : HairRoots)
    {
        ConfigureBodyPhysics(SkeletalMesh, HairRoot, false, 0.0f, true);
    }

    TArray<FName> DynRoots;
    SecondaryMotionRouting::GatherDynPhysicsRoots(SkeletalMesh, DynRoots);
    for (const FName DynRoot : DynRoots)
    {
        ConfigureBodyPhysics(SkeletalMesh, DynRoot, false, 0.0f, true);
    }

    ConfigureHairPhysics(SkeletalMesh);

    if (bWakeSecondaryBodies)
    {
        int32 SimulatingSecondaryBodies = 0;
        for (const FBodyInstance* Body : SkeletalMesh.Bodies)
        {
            if (Body && Body->IsValidBodyInstance() && Body->IsInstanceSimulatingPhysics()
                && Body->InstanceBoneIndex >= 0 && Body->InstanceBoneIndex < SkeletalMesh.GetNumBones()
                && SecondaryMotionRouting::IsSecondaryPhysicsBone(
                    SkeletalMesh, SkeletalMesh.GetBoneName(Body->InstanceBoneIndex)))
            {
                ++SimulatingSecondaryBodies;
            }
        }

        if (SimulatingSecondaryBodies > 0)
        {
            // Initial activation/recovery gets one explicit wake. Periodic audits do not force wake,
            // so settled tips can still sleep instead of fluttering forever.
            SkeletalMesh.WakeAllRigidBodies();
        }

        if (SimulatingSecondaryBodies > 0)
        {
            UE_LOG(LogTemp, Display,
                TEXT("Secondary physics activation: HairRoots=%d DynRoots=%d SimulatingBodies=%d Mesh=%s"),
                HairRoots.Num(), DynRoots.Num(), SimulatingSecondaryBodies, *GetNameSafe(&SkeletalMesh));
        }
        else if (!DynRoots.IsEmpty())
        {
            UE_LOG(LogTemp, Verbose,
                TEXT("Secondary physics activation found no simulating bodies. HairRoots=%d DynRoots=%d Mesh=%s"),
                HairRoots.Num(), DynRoots.Num(), *GetNameSafe(&SkeletalMesh));
        }
    }
}

void UCharacterFunctionLibrary::PrepareHairForRagdoll(
    USkeletalMeshComponent &SkeletalMesh,
    const FVector &LinearVelocity)
{
    // Hair is animated by the native critically damped solver; keep hair bodies non-simulating
    // even during full ragdoll so hair stays naturally attached to the ragdolling head without stretching.
    if (!ensureMsgf(IsInGameThread(), TEXT("PrepareHairForRagdoll must run on the game thread"))) return;
    TArray<FName> HairRoots;
    SecondaryMotionRouting::GatherHairPhysicsRoots(SkeletalMesh, HairRoots);
    for (const FName HairRoot : HairRoots)
    {
        ConfigureBodyPhysics(SkeletalMesh, HairRoot, false, 0.0f, true);
    }
    TArray<FName> DynRoots;
    SecondaryMotionRouting::GatherDynPhysicsRoots(SkeletalMesh, DynRoots);
    for (const FName DynRoot : DynRoots)
    {
        ConfigureBodyPhysics(SkeletalMesh, DynRoot, false, 0.0f, true);
    }
}

void UCharacterFunctionLibrary::KeepSecondaryPhysicsBodies(USkeletalMeshComponent &SkeletalMesh)
{
    SetBodiesBelowPhysics(SkeletalMesh, false);
}

void UCharacterFunctionLibrary::StabilizeSecondaryPhysicsBodies(
    USkeletalMeshComponent &SkeletalMesh,
    const FVector &ReferenceLinearVelocity,
    const float DeltaSeconds)
{
    // Visual hair motion is solved inside UCharacterAnimInstance's critically damped proxy.
    // Only clamp non-hair dynRoot Chaos bodies here if any are simulating.
    if (!IsInGameThread() || SkeletalMesh.Bodies.IsEmpty())
    {
        return;
    }
    const FVector SafeRefVel = ReferenceLinearVelocity.ContainsNaN()
        ? FVector::ZeroVector
        : ReferenceLinearVelocity.GetClampedToMaxSize(12000.0);
    const double MaxRelSpeed = SecondaryPhysicsTuning::HairMaxRelativeLinearSpeedCmPerSec;
    const double MaxRelSpeedSq = MaxRelSpeed * MaxRelSpeed;
    for (FBodyInstance* Body : SkeletalMesh.Bodies)
    {
        if (!Body || !Body->IsValidBodyInstance() || !Body->IsInstanceSimulatingPhysics())
        {
            continue;
        }
        const FName BoneName = (Body->InstanceBoneIndex != INDEX_NONE) ? SkeletalMesh.GetBoneName(Body->InstanceBoneIndex) : NAME_None;
        if (SecondaryMotionRouting::IsHairPhysicsBone(SkeletalMesh, BoneName)
            || SecondaryMotionRouting::IsSecondaryPhysicsBone(SkeletalMesh, BoneName))
        {
            // Both hairRoot and dynRoot are solved by UCharacterAnimInstance; never simulate them in Chaos.
            Body->SetInstanceSimulatePhysics(false, true, true);
            Body->PhysicsBlendWeight = 0.0f;
            continue;
        }
        const FVector Vel = Body->GetUnrealWorldVelocity();
        if (Vel.ContainsNaN())
        {
            Body->SetLinearVelocity(SafeRefVel, false, false);
        }
        else
        {
            const FVector RelVel = Vel - SafeRefVel;
            const double RelSq = RelVel.SizeSquared();
            if (RelSq > MaxRelSpeedSq)
            {
                Body->SetLinearVelocity(SafeRefVel + RelVel * (MaxRelSpeed / FMath::Sqrt(RelSq)), false, false);
            }
        }
    }
}

void UCharacterFunctionLibrary::DisableRagdollPhysicsButKeepSecondary(USkeletalMeshComponent &SkeletalMesh)
{
    // Release Euphoria active-ragdoll angular drives on non-secondary joints before returning to animation.
    for (FConstraintInstance* Joint : SkeletalMesh.Constraints)
    {
        if (!Joint || SecondaryMotionRouting::IsSecondaryPhysicsBone(SkeletalMesh, Joint->ConstraintBone1))
        {
            continue;
        }
        Joint->SetOrientationDriveSLERP(false);
        Joint->SetAngularVelocityDriveSLERP(false);
        Joint->SetAngularDriveParams(0.0f, 0.0f, 0.0f);
    }

    SkeletalMesh.SetAllBodiesPhysicsBlendWeight(0.0f);
    SkeletalMesh.SetAllBodiesSimulatePhysics(false);
    SkeletalMesh.SetSimulatePhysics(false);
    SetBodiesBelowPhysics(SkeletalMesh, true);
}

bool UCharacterFunctionLibrary::HasNonSecondarySimulatingPhysicsBodies(USkeletalMeshComponent &SkeletalMesh)
{
    const int32 BoneCount = SkeletalMesh.GetNumBones();
    // Physics assets normally have far fewer bodies than the render skeleton has
    // bones. Audit only live bodies instead of a name/hash lookup for every bone.
    for (const FBodyInstance* BodyInstance : SkeletalMesh.Bodies)
    {
        if (!BodyInstance || !BodyInstance->IsValidBodyInstance() || !BodyInstance->IsInstanceSimulatingPhysics())
        {
            continue;
        }

        const int32 BoneIndex = BodyInstance->InstanceBoneIndex;
        // A stale/malformed index cannot be classified as a safe secondary body.
        if (BoneIndex < 0 || BoneIndex >= BoneCount) return true;
        const FName BoneName = SkeletalMesh.GetBoneName(BoneIndex);
        if (!SecondaryMotionRouting::IsSecondaryPhysicsBone(SkeletalMesh, BoneName))
        {
            return true;
        }
    }

    return false;
}

// Bitwise state test. Keeps the caller independent from enum wrappers.
bool UCharacterFunctionLibrary::IsStateActive(int32 State, int32 BitFlag)
{
    return (State & BitFlag) != 0;
}

namespace
{
    FORCEINLINE FName ResolveRagdollBodyBoneName(const USkeletalMeshComponent& SkeletalMesh, const FBodyInstance& Body)
    {
        if (Body.InstanceBoneIndex != INDEX_NONE)
        {
            return SkeletalMesh.GetBoneName(Body.InstanceBoneIndex);
        }
        const UBodySetup* BodySetup = Body.GetBodySetup();
        return BodySetup ? BodySetup->BoneName : NAME_None;
    }

    FORCEINLINE bool IsPelvisOrRootBoneName(const TCHAR* BoneNameStr)
    {
        return FCString::Stristr(BoneNameStr, TEXT("hip")) != nullptr
            || FCString::Stristr(BoneNameStr, TEXT("pelvis")) != nullptr
            || FCString::Stristr(BoneNameStr, TEXT("root")) != nullptr;
    }
}

void UCharacterFunctionLibrary::BlendRagdoll(USkeletalMeshComponent &SkeletalMesh, const float Weight, const float Threshold, const bool bKeepPelvisFullPhysics)
{
    if (Weight <= Threshold)
    {
        DisableRagdollPhysicsButKeepSecondary(SkeletalMesh);
        return;
    }

    // Full ragdoll owns ALL bodies, including secondary anchors. Never run the
    // ordinary secondary setup here: it pins roots back to animation.
    // Hidden first-person meshes still evaluate animation. No animation-driven
    // kinematic targets may be submitted while the full physics pose owns the mesh.
    // SetBodiesBelowPhysics restores SkipSimulatingBones on recovery.
    SkeletalMesh.KinematicBonesUpdateType = EKinematicBonesUpdateToPhysics::SkipAllBones;
    SkeletalMesh.SetEnablePhysicsBlending(true);
    SkeletalMesh.SetAllBodiesSimulatePhysics(true);
    SkeletalMesh.SetAllBodiesPhysicsBlendWeight(FMath::Clamp(Weight, 0.0f, 1.0f));
    SkeletalMesh.SetEnableGravityOnAllBodiesBelow(true, NAME_None, true);

    const UPhysicsSettings* PhysSettings = UPhysicsSettings::Get();
    const bool bAsyncPhysics = PhysSettings && PhysSettings->bTickPhysicsAsync;

    // Keep hair & facial/eye bones strictly non-simulating and physics-disabled during full ragdoll
    // so a kinematic secondary body can never act as a mid-air anchor pinning the skeleton via constraints.
    for (FBodyInstance* Body : SkeletalMesh.Bodies)
    {
        if (!Body || !Body->IsValidBodyInstance())
        {
            continue;
        }
        const FName BoneName = ResolveRagdollBodyBoneName(SkeletalMesh, *Body);
        if (SecondaryMotionRouting::IsSecondaryPhysicsBone(SkeletalMesh, BoneName)
            || SecondaryMotionRouting::IsFacialOrEyeBoneName(BoneName))
        {
            if (Body->IsInstanceSimulatingPhysics())
            {
                Body->SetInstanceSimulatePhysics(false, true, true);
            }
            Body->PhysicsBlendWeight = 0.0f;
            Body->SetEnableGravity(false);
            Body->SetResponseToAllChannels(ECR_Ignore);
            Body->SetPhysicsDisabled(true);
            continue;
        }
        Body->SetPhysicsDisabled(false);
        if (!Body->IsInstanceSimulatingPhysics())
        {
            if (Body->InstanceBoneIndex != INDEX_NONE)
            {
                const FTransform BoneWorldTM = SkeletalMesh.GetBoneTransform(Body->InstanceBoneIndex, SkeletalMesh.GetComponentTransform());
                if (!BoneWorldTM.ContainsNaN())
                {
                    Body->SetBodyTransform(BoneWorldTM, ETeleportType::TeleportPhysics);
                }
            }
            Body->SetInstanceSimulatePhysics(true, true, true);
        }
        Body->SetEnableGravity(true);
        Body->SetUseCCD(true);
        Body->SetMaxDepenetrationVelocity(bAsyncPhysics ? 240.0f : 360.0f);
        Body->SetMaxAngularVelocityInRadians(FMath::DegreesToRadians(bAsyncPhysics ? 480.0f : 600.0f), false, true);
        // Balanced native damping: low enough for crisp gravity falls, stable for async Chaos solver.
        Body->LinearDamping = 0.04f;
        Body->AngularDamping = bAsyncPhysics ? 1.45f : 1.15f;
        if (bKeepPelvisFullPhysics && BoneName != NAME_None)
        {
            TCHAR PelvisBuf[FName::StringBufferSize];
            BoneName.ToString(PelvisBuf);
            if (IsPelvisOrRootBoneName(PelvisBuf))
            {
                Body->PhysicsBlendWeight = 1.0f;
            }
        }
        Body->UpdateDampingProperties();
        Body->WakeInstance();
    }

    // Enable Chaos constraint projection on all ragdoll joints so Async Physics never dislocates limbs.
    for (FConstraintInstance* Joint : SkeletalMesh.Constraints)
    {
        if (!Joint || SecondaryMotionRouting::IsSecondaryPhysicsBone(SkeletalMesh, Joint->ConstraintBone1))
        {
            continue;
        }
        Joint->ProfileInstance.bEnableProjection = true;
        Joint->ProfileInstance.ProjectionLinearTolerance = 1.5f;
        Joint->ProfileInstance.ProjectionAngularTolerance = 12.0f;
    }

    SkeletalMesh.WakeAllRigidBodies();
}

void UCharacterFunctionLibrary::UpdateEuphoriaActiveRagdoll(
    USkeletalMeshComponent &SkeletalMesh,
    const FVector &GravityUp,
    const float VitalityAlpha,
    const float DeltaSeconds,
    FEuphoriaRagdollState* InOutState)
{
    if (!IsInGameThread() || SkeletalMesh.Bodies.IsEmpty() || !FMath::IsFinite(DeltaSeconds) || DeltaSeconds <= 0.0f)
    {
        return;
    }

    const float SafeDelta = FMath::Clamp(DeltaSeconds, 0.001f, 0.05f);
    const FVector SafeUp = (GravityUp.ContainsNaN() || GravityUp.IsNearlyZero())
        ? FVector::UpVector
        : GravityUp.GetSafeNormal();
    const float RequestedVitality = FMath::Clamp(FMath::IsFinite(VitalityAlpha) ? VitalityAlpha : 0.75f, 0.0f, 1.0f);

    const UPhysicsSettings* PhysSettings = UPhysicsSettings::Get();
    const bool bAsyncPhysics = PhysSettings && PhysSettings->bTickPhysicsAsync;

    // Single-pass classification of key anatomical bodies (zero heap allocation) + velocity/NaN guard.
    FVector CoreVel = FVector::ZeroVector;
    FVector CorePos = FVector::ZeroVector;
    int32 CoreSamples = 0;
    FVector FallbackVel = FVector::ZeroVector;
    FVector FallbackPos = FVector::ZeroVector;
    int32 FallbackSamples = 0;

    FBodyInstance* PelvisBody = nullptr;
    FBodyInstance* ChestBody = nullptr;
    FBodyInstance* HeadBody = nullptr;
    FBodyInstance* NeckBody = nullptr;
    FBodyInstance* LeftUpperArmBody = nullptr;
    FBodyInstance* RightUpperArmBody = nullptr;
    FBodyInstance* LeftHandBody = nullptr;
    FBodyInstance* RightHandBody = nullptr;
    FBodyInstance* LeftForearmBody = nullptr;
    FBodyInstance* RightForearmBody = nullptr;
    FBodyInstance* LeftFootBody = nullptr;
    FBodyInstance* RightFootBody = nullptr;
    FBodyInstance* LeftCalfBody = nullptr;
    FBodyInstance* RightCalfBody = nullptr;
    TArray<FBodyInstance*, TInlineAllocator<4>> LeftLegBodies;
    TArray<FBodyInstance*, TInlineAllocator<4>> RightLegBodies;

    auto IsRightSideBone = [](const TCHAR* NameBuf, const int32 Len) -> bool
    {
        return FCString::Stristr(NameBuf, TEXT("right")) != nullptr
            || (Len >= 2 && (NameBuf[Len - 2] == TEXT('_') || NameBuf[Len - 2] == TEXT('.'))
                && (NameBuf[Len - 1] == TEXT('r') || NameBuf[Len - 1] == TEXT('R')));
    };

    for (FBodyInstance* Body : SkeletalMesh.Bodies)
    {
        if (!Body || !Body->IsValidBodyInstance() || !Body->IsInstanceSimulatingPhysics())
        {
            continue;
        }

        const FVector Vel = Body->GetUnrealWorldVelocity();
        const bool bNaNLinearVelocity = Vel.ContainsNaN();
        const double SpeedSq = bNaNLinearVelocity ? 0.0 : Vel.SizeSquared();
        constexpr double MaxRagdollLinearSpeed = 12000.0;
        constexpr double EmergencyOverwriteSpeed = 30000.0;
        if (bNaNLinearVelocity)
        {
            Body->SetLinearVelocity(FVector::ZeroVector, false, false);
        }
        else if (SpeedSq > FMath::Square(EmergencyOverwriteSpeed))
        {
            Body->SetLinearVelocity(Vel.GetClampedToMaxSize(MaxRagdollLinearSpeed), false, false);
        }
        else if (SpeedSq > FMath::Square(MaxRagdollLinearSpeed))
        {
            const double Speed = FMath::Sqrt(SpeedSq);
            const double Excess = FMath::Min(Speed - MaxRagdollLinearSpeed, 2000.0);
            const FVector OpposingDelta = -(Vel / Speed) * Excess;
            Body->AddImpulse(OpposingDelta, /*bVelChange=*/true);
        }

        const FVector AngVel = Body->GetUnrealWorldAngularVelocityInRadians();
        if (AngVel.ContainsNaN())
        {
            Body->SetAngularVelocityInRadians(FVector::ZeroVector, false, false);
        }
        else if (!bAsyncPhysics && AngVel.SizeSquared() > 196.0) // > 14 rad/s
        {
            Body->SetAngularVelocityInRadians(AngVel.GetClampedToMaxSize(14.0), false, false);
        }

        if (bNaNLinearVelocity)
        {
            continue;
        }

        const FVector SampleVel = (SpeedSq > FMath::Square(MaxRagdollLinearSpeed))
            ? Vel.GetClampedToMaxSize(MaxRagdollLinearSpeed)
            : Vel;
        const FVector BodyPos = Body->GetUnrealWorldTransform().GetLocation();
        if (BodyPos.ContainsNaN())
        {
            continue;
        }

        const FName BoneName = ResolveRagdollBodyBoneName(SkeletalMesh, *Body);

        TCHAR NameBuf[FName::StringBufferSize];
        const int32 NameLen = (BoneName != NAME_None) ? BoneName.ToString(NameBuf) : 0;
        if (NameLen > 0)
        {
            const bool bRight = IsRightSideBone(NameBuf, NameLen);
            if (FCString::Stristr(NameBuf, TEXT("hip")) != nullptr || FCString::Stristr(NameBuf, TEXT("pelvis")) != nullptr)
            {
                if (!PelvisBody) PelvisBody = Body;
                CoreVel += SampleVel;
                CorePos += BodyPos;
                ++CoreSamples;
            }
            else if (FCString::Stristr(NameBuf, TEXT("chest")) != nullptr
                || FCString::Stristr(NameBuf, TEXT("spine")) != nullptr
                || FCString::Stristr(NameBuf, TEXT("torso")) != nullptr
                || FCString::Stristr(NameBuf, TEXT("waist")) != nullptr)
            {
                // Prefer higher chest/upper spine as ChestBody for better torso-up axis.
                if (!ChestBody || FCString::Stristr(NameBuf, TEXT("chest")) != nullptr || FCString::Stristr(NameBuf, TEXT("spine_03")) != nullptr || FCString::Stristr(NameBuf, TEXT("spine2")) != nullptr)
                {
                    ChestBody = Body;
                }
                CoreVel += SampleVel;
                CorePos += BodyPos;
                ++CoreSamples;
            }
            else if (FCString::Stristr(NameBuf, TEXT("head")) != nullptr)
            {
                if (!HeadBody) HeadBody = Body;
            }
            else if (FCString::Stristr(NameBuf, TEXT("neck")) != nullptr)
            {
                if (!NeckBody) NeckBody = Body;
            }
            else if (FCString::Stristr(NameBuf, TEXT("hand")) != nullptr || FCString::Stristr(NameBuf, TEXT("wrist")) != nullptr)
            {
                if (bRight) { if (!RightHandBody) RightHandBody = Body; }
                else { if (!LeftHandBody) LeftHandBody = Body; }
            }
            else if (FCString::Stristr(NameBuf, TEXT("forearm")) != nullptr || FCString::Stristr(NameBuf, TEXT("lowerarm")) != nullptr)
            {
                if (bRight) { if (!RightForearmBody) RightForearmBody = Body; }
                else { if (!LeftForearmBody) LeftForearmBody = Body; }
            }
            else if (FCString::Stristr(NameBuf, TEXT("upperarm")) != nullptr || FCString::Stristr(NameBuf, TEXT("shoulder")) != nullptr)
            {
                if (bRight) { if (!RightUpperArmBody) RightUpperArmBody = Body; }
                else { if (!LeftUpperArmBody) LeftUpperArmBody = Body; }
            }
            else if (FCString::Stristr(NameBuf, TEXT("foot")) != nullptr || FCString::Stristr(NameBuf, TEXT("ankle")) != nullptr)
            {
                if (bRight) { if (!RightFootBody) RightFootBody = Body; RightLegBodies.Add(Body); }
                else { if (!LeftFootBody) LeftFootBody = Body; LeftLegBodies.Add(Body); }
            }
            else if (FCString::Stristr(NameBuf, TEXT("calf")) != nullptr || FCString::Stristr(NameBuf, TEXT("shin")) != nullptr || FCString::Stristr(NameBuf, TEXT("lowerleg")) != nullptr)
            {
                if (bRight) { if (!RightCalfBody) RightCalfBody = Body; RightLegBodies.Add(Body); }
                else { if (!LeftCalfBody) LeftCalfBody = Body; LeftLegBodies.Add(Body); }
            }
            else if (FCString::Stristr(NameBuf, TEXT("thigh")) != nullptr || FCString::Stristr(NameBuf, TEXT("upleg")) != nullptr || FCString::Stristr(NameBuf, TEXT("upperleg")) != nullptr)
            {
                if (bRight) RightLegBodies.Add(Body);
                else LeftLegBodies.Add(Body);
            }
        }

        FallbackVel += SampleVel;
        FallbackPos += BodyPos;
        ++FallbackSamples;
    }

    if (CoreSamples > 0)
    {
        CoreVel /= static_cast<double>(CoreSamples);
        CorePos /= static_cast<double>(CoreSamples);
    }
    else if (FallbackSamples > 0)
    {
        CoreVel = FallbackVel / static_cast<double>(FallbackSamples);
        CorePos = FallbackPos / static_cast<double>(FallbackSamples);
    }

    // Use forearm/calf fallbacks if the PhysicsAsset has no dedicated hand/foot rigid bodies.
    FBodyInstance* ActiveLeftHand = LeftHandBody ? LeftHandBody : LeftForearmBody;
    FBodyInstance* ActiveRightHand = RightHandBody ? RightHandBody : RightForearmBody;
    FBodyInstance* ActiveLeftFoot = LeftFootBody ? LeftFootBody : LeftCalfBody;
    FBodyInstance* ActiveRightFoot = RightFootBody ? RightFootBody : RightCalfBody;
    FBodyInstance* TorsoAnchor = ChestBody ? ChestBody : PelvisBody;

    const float CoreSpeed = static_cast<float>(CoreVel.Size());
    const float CoreVertDot = static_cast<float>(FVector::DotProduct(CoreVel, SafeUp));
    const float CoreVertSpeed = FMath::Abs(CoreVertDot);
    const float DownwardSpeed = FMath::Max(0.0f, -CoreVertDot);

    FEuphoriaRagdollState LocalFallbackState;
    FEuphoriaRagdollState& State = InOutState ? *InOutState : LocalFallbackState;
    const bool bFirstInit = !State.bInitialized;

    // Throttled downward ground proximity trace (~20 Hz) for impact anticipation and ground-bracing.
    State.GroundTraceCooldown -= SafeDelta;
    if ((bFirstInit || State.GroundTraceCooldown <= 0.0f) && !CorePos.ContainsNaN())
    {
        State.GroundTraceCooldown = 0.05f;
        if (const UWorld* World = SkeletalMesh.GetWorld())
        {
            FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(EuphoriaGroundBraceProbe), false, SkeletalMesh.GetOwner());
            QueryParams.AddIgnoredComponent(&SkeletalMesh);
            FHitResult GroundHit;
            constexpr float MaxProbeDist = 380.0f;
            const FVector TraceStart = CorePos + SafeUp * 15.0f;
            const FVector TraceEnd = CorePos - SafeUp * MaxProbeDist;
            if (World->LineTraceSingleByChannel(GroundHit, TraceStart, TraceEnd, ECC_Visibility, QueryParams)
                && GroundHit.bBlockingHit)
            {
                State.bHasGroundContactNear = true;
                State.GroundDistanceCm = FMath::Max(0.0f, GroundHit.Distance - 15.0f);
                State.CachedGroundPoint = GroundHit.ImpactPoint;
                State.CachedGroundNormal = GroundHit.ImpactNormal.IsNearlyZero() ? SafeUp : GroundHit.ImpactNormal.GetSafeNormal();
            }
            else
            {
                State.bHasGroundContactNear = false;
                State.GroundDistanceCm = MaxProbeDist;
                State.CachedGroundPoint = CorePos - SafeUp * 140.0f;
                State.CachedGroundNormal = SafeUp;
            }
        }
    }

    // Continuous airborne/ground blend combining velocity and actual ground clearance.
    const float VerticalAirFactor = FMath::Clamp((CoreVertSpeed - 65.0f) / 240.0f, 0.0f, 1.0f);
    const float TotalSpeedAirFactor = FMath::Clamp((CoreSpeed - 150.0f) / 360.0f, 0.0f, 1.0f);
    const float ClearanceAirFactor = State.bHasGroundContactNear
        ? FMath::Clamp((State.GroundDistanceCm - 65.0f) / 110.0f, 0.0f, 1.0f)
        : 1.0f;
    const float TargetAirborneAlpha = FMath::Clamp(
        FMath::Max(FMath::Max(VerticalAirFactor, TotalSpeedAirFactor * 0.78f), ClearanceAirFactor * 0.85f),
        0.0f, 1.0f);

    // Impact-anticipation bracing alpha: spikes when falling toward the ground within ~0.70s or tumbling low.
    const float TimeToImpact = (DownwardSpeed > 90.0f && State.bHasGroundContactNear)
        ? (State.GroundDistanceCm / DownwardSpeed)
        : 99.0f;
    const float FallBrace = (DownwardSpeed > 140.0f && State.bHasGroundContactNear)
        ? FMath::Clamp((0.72f - TimeToImpact) / 0.52f, 0.0f, 1.0f)
        : 0.0f;
    const float LowTumbleBrace = (State.bHasGroundContactNear && State.GroundDistanceCm < 115.0f && CoreSpeed > 160.0f)
        ? FMath::Clamp((CoreSpeed - 160.0f) / 340.0f, 0.0f, 0.85f)
        : 0.0f;
    const float TargetBraceAlpha = FMath::Clamp(FMath::Max(FallBrace, LowTumbleBrace), 0.0f, 1.0f);

    // Ground-sliding settle friction engages ONLY when nearly horizontal AND already slow.
    const float HorizontalSlideWeight = 1.0f - FMath::Clamp((CoreVertSpeed - 12.0f) / 24.0f, 0.0f, 1.0f);
    const float LowSpeedSettleWeight = 1.0f - FMath::Clamp((CoreSpeed - 180.0f) / 270.0f, 0.0f, 1.0f);
    const float GroundNearWeight = State.bHasGroundContactNear
        ? (1.0f - FMath::Clamp((State.GroundDistanceCm - 55.0f) / 60.0f, 0.0f, 1.0f))
        : 0.0f;
    const float TargetPlanarDrag = 1.15f * HorizontalSlideWeight * LowSpeedSettleWeight * FMath::Max(0.35f, GroundNearWeight);

    if (bFirstInit)
    {
        State.bInitialized = true;
        State.ActiveTime = 0.0f;
        State.MotionPhase = static_cast<float>(GetTypeHash(SkeletalMesh.GetOwner()) & 0xFF) * 0.025f;
        // Start from 0 so falling transitions smoothly into ragdoll flailing over ~1.35s instead of snapping.
        State.SmoothedAirborneAlpha = 0.0f;
        State.FallFlailBlendAlpha = 0.0f;
        State.SmoothedGroundDragScale = TargetPlanarDrag;
        State.SmoothedVitality = RequestedVitality;
        State.SmoothedBraceAlpha = TargetBraceAlpha;
        State.ImpactShockAlpha = 0.0f;
        State.PrevCoreVelocity = CoreVel;
    }
    else
    {
        // Detect sudden impact decelerations (ground slam / wall collision) to trigger protective curl & head guard.
        const float ImpactDeltaV = static_cast<float>((CoreVel - State.PrevCoreVelocity).Size());
        if (State.ActiveTime > 0.06f && ImpactDeltaV > 250.0f)
        {
            const float ShockStrength = FMath::Clamp((ImpactDeltaV - 220.0f) / 620.0f, 0.35f, 1.0f);
            State.ImpactShockAlpha = FMath::Max(State.ImpactShockAlpha, ShockStrength);
        }
        State.ImpactShockAlpha = FMath::FInterpTo(State.ImpactShockAlpha, 0.0f, SafeDelta, 1.25f);
        State.PrevCoreVelocity = CoreVel;

        State.ActiveTime += SafeDelta;
        const float AirInterpRate = (TargetAirborneAlpha > State.SmoothedAirborneAlpha) ? 2.1f : 6.5f;
        State.SmoothedAirborneAlpha = FMath::FInterpTo(State.SmoothedAirborneAlpha, TargetAirborneAlpha, SafeDelta, AirInterpRate);
        const float FlailRampRate = (TargetAirborneAlpha > State.FallFlailBlendAlpha) ? 1.35f : 6.5f;
        State.FallFlailBlendAlpha = FMath::FInterpTo(State.FallFlailBlendAlpha, TargetAirborneAlpha, SafeDelta, FlailRampRate);
        if (State.FallEntryBlendAlpha < 1.0f)
        {
            // Smooth quintic ramp for every ragdoll activation (0.35s ground/impact, 0.70s airborne fall).
            const float BlendDuration = State.bEnteredFromFall ? 0.70f : 0.35f;
            if (State.bEnteredFromFall && (GroundNearWeight > 0.20f || State.ImpactShockAlpha > 0.15f))
            {
                State.FallEntryBlendAlpha = FMath::FInterpTo(State.FallEntryBlendAlpha, 1.0f, SafeDelta, 5.5f);
            }
            else
            {
                const float T = FMath::Clamp(State.ActiveTime / BlendDuration, 0.0f, 1.0f);
                const float Quintic = T * T * T * (T * (T * 6.0f - 15.0f) + 10.0f);
                State.FallEntryBlendAlpha = FMath::Max(State.FallEntryBlendAlpha, Quintic);
            }
            if (State.FallEntryBlendAlpha >= 0.995f)
            {
                State.FallEntryBlendAlpha = 1.0f;
                State.bEnteredFromFall = false;
            }
        }
        State.SmoothedGroundDragScale = FMath::FInterpTo(State.SmoothedGroundDragScale, TargetPlanarDrag, SafeDelta, 6.5f);
        State.SmoothedVitality = FMath::FInterpTo(State.SmoothedVitality, RequestedVitality, SafeDelta, 3.0f);
        State.SmoothedBraceAlpha = FMath::FInterpTo(State.SmoothedBraceAlpha, TargetBraceAlpha, SafeDelta, 9.0f);
    }

    // Monotonic phase integration for lively, natural Euphoria windmilling & stepping cadence (~1.5-2.6 Hz).
    const float SmoothCadenceRadPerSec = FMath::Lerp(9.5f, 16.5f, State.SmoothedAirborneAlpha);
    State.MotionPhase = FMath::Fmod(State.MotionPhase + SmoothCadenceRadPerSec * SafeDelta, UE_TWO_PI * 100.0f);

    // Real-world sea-level quadratic air drag + low-speed ground sliding friction.
    constexpr double SeaLevelAeroDragK = 0.000048; // cm^-1 (terminal velocity ~45 m/s)
    const double Dt = static_cast<double>(SafeDelta);
    const double GroundSlideRate = static_cast<double>(State.SmoothedGroundDragScale);
    for (FBodyInstance* Body : SkeletalMesh.Bodies)
    {
        if (!Body || !Body->IsValidBodyInstance() || !Body->IsInstanceSimulatingPhysics())
        {
            continue;
        }
        const FVector Vel = Body->GetUnrealWorldVelocity();
        if (Vel.ContainsNaN() || Vel.SizeSquared() <= 25.0)
        {
            continue;
        }

        const double Speed = Vel.Size();
        const double AeroStep = SeaLevelAeroDragK * Speed * Dt;
        const double AeroFraction = AeroStep / (1.0 + AeroStep);
        FVector DragDeltaV = -Vel * AeroFraction;

        if (GroundSlideRate > KINDA_SMALL_NUMBER)
        {
            const double VertComp = FVector::DotProduct(Vel, SafeUp);
            const FVector PlanarVel = Vel - SafeUp * VertComp;
            if (PlanarVel.SizeSquared() > 25.0)
            {
                const double SlideDecay = 1.0 - FMath::Exp(-GroundSlideRate * Dt);
                DragDeltaV -= PlanarVel * SlideDecay;
            }
        }

        if (DragDeltaV.SizeSquared() > 0.01)
        {
            Body->AddImpulse(DragDeltaV, /*bVelChange=*/true);
        }
    }

    // Soft skeleton-independent lateral separation between left & right legs so they never scissor into an X.
    for (FBodyInstance* LeftBody : LeftLegBodies)
    {
        const FVector LPos = LeftBody->GetUnrealWorldTransform().GetLocation();
        for (FBodyInstance* RightBody : RightLegBodies)
        {
            const FVector RPos = RightBody->GetUnrealWorldTransform().GetLocation();
            const FVector Diff = RPos - LPos;
            const double DistSq = Diff.SizeSquared();
            constexpr double MinLegSepCm = 26.0;
            if (DistSq > 1.0 && DistSq < MinLegSepCm * MinLegSepCm)
            {
                const double Dist = FMath::Sqrt(DistSq);
                const FVector Dir = Diff / Dist;
                const double PushAccel = ((MinLegSepCm - Dist) / MinLegSepCm) * 1800.0;
                RightBody->AddForce(Dir * PushAccel, false, true);
                LeftBody->AddForce(-Dir * PushAccel, false, true);
            }
        }
    }

    // Activity envelope: fluid flailing/bracing in air, soft protective curl on impact, natural relaxation at rest.
    const float TimeRelaxFactor = FMath::Lerp(1.0f, 0.42f, FMath::Clamp((State.ActiveTime - 3.0f) / 4.5f, 0.0f, 1.0f));
    const float MotionActivity = FMath::Clamp((CoreSpeed - 45.0f) / 240.0f, 0.0f, 1.0f);
    const float FlailAlpha = State.SmoothedAirborneAlpha * State.FallFlailBlendAlpha * TimeRelaxFactor;
    const float ReflexStrength = State.SmoothedVitality * TimeRelaxFactor * State.FallEntryBlendAlpha;
    const float PhaseBase = State.MotionPhase;

    // =========================================================================
    // LIVE RAGDOLL-FALL ANIMATION PHYSICAL BLENDING (Pelvis = 100% Pure Physics)
    // =========================================================================
    // Blends the active RagdollFall (flailing) animation smoothly into non-pelvis limbs
    // while airborne, then returns to 1.0 (100% pure physics) on ground contact or impact
    // so limbs conform naturally to terrain and never feel stiff or robotic.
    const float AnimFlailBlend = FMath::Clamp(
        FlailAlpha * State.SmoothedVitality * (1.0f - State.ImpactShockAlpha * 0.85f) * (1.0f - GroundNearWeight * 0.72f),
        0.0f, 1.0f);
    for (FBodyInstance* Body : SkeletalMesh.Bodies)
    {
        if (!Body || !Body->IsValidBodyInstance() || !Body->IsInstanceSimulatingPhysics())
        {
            continue;
        }
        const FName BoneName = ResolveRagdollBodyBoneName(SkeletalMesh, *Body);
        if (BoneName == NAME_None)
        {
            continue;
        }
        TCHAR BlendBuf[FName::StringBufferSize];
        BoneName.ToString(BlendBuf);
        if (IsPelvisOrRootBoneName(BlendBuf))
        {
            // Smooth 0.15s pelvis ramp from exact animated pose to full physics so root never pops on frame 0.
            Body->PhysicsBlendWeight = FMath::SmoothStep(0.0f, 0.15f, State.ActiveTime);
        }
        else if (FCString::Stristr(BlendBuf, TEXT("hand")) != nullptr
            || FCString::Stristr(BlendBuf, TEXT("wrist")) != nullptr
            || FCString::Stristr(BlendBuf, TEXT("forearm")) != nullptr
            || FCString::Stristr(BlendBuf, TEXT("lowerarm")) != nullptr
            || FCString::Stristr(BlendBuf, TEXT("upperarm")) != nullptr
            || FCString::Stristr(BlendBuf, TEXT("shoulder")) != nullptr
            || FCString::Stristr(BlendBuf, TEXT("clavicle")) != nullptr
            || FCString::Stristr(BlendBuf, TEXT("arm")) != nullptr)
        {
            // Cap airborne Falling animation blend weight to 0.15 (85% pure physics).
            const float TargetWeight = FMath::Lerp(1.0f, 0.85f, AnimFlailBlend);
            Body->PhysicsBlendWeight = FMath::Lerp(0.0f, TargetWeight, State.FallEntryBlendAlpha);
        }
        else if (FCString::Stristr(BlendBuf, TEXT("thigh")) != nullptr
            || FCString::Stristr(BlendBuf, TEXT("upleg")) != nullptr
            || FCString::Stristr(BlendBuf, TEXT("upperleg")) != nullptr
            || FCString::Stristr(BlendBuf, TEXT("calf")) != nullptr
            || FCString::Stristr(BlendBuf, TEXT("shin")) != nullptr
            || FCString::Stristr(BlendBuf, TEXT("lowerleg")) != nullptr
            || FCString::Stristr(BlendBuf, TEXT("foot")) != nullptr
            || FCString::Stristr(BlendBuf, TEXT("leg")) != nullptr)
        {
            // Subtle 0.12 airborne Falling animation weight on legs (88% pure physics).
            const float TargetWeight = FMath::Lerp(1.0f, 0.88f, AnimFlailBlend);
            Body->PhysicsBlendWeight = FMath::Lerp(0.0f, TargetWeight, State.FallEntryBlendAlpha);
        }
        else
        {
            // Subtle 0.07 airborne Falling animation weight on torso/head (93% pure physics).
            const float TargetWeight = FMath::Lerp(1.0f, 0.93f, AnimFlailBlend);
            Body->PhysicsBlendWeight = FMath::Lerp(0.0f, TargetWeight, State.FallEntryBlendAlpha);
        }
    }

    // =========================================================================
    // COMPLIANT WORLD-SPACE EUPHORIA REFLEXES (bAccelChange = true)
    // =========================================================================
    // Soft, weighty world-space reflexes complement the RagdollFall animation without
    // stiffening joints; Newton's 3rd-law internal counter-reaction preserves true gravity.
    if (ReflexStrength > 0.08f && TorsoAnchor)
    {
        const FVector PelvisPos = PelvisBody ? PelvisBody->GetUnrealWorldTransform().GetLocation() : CorePos;
        const FVector ChestPos = ChestBody ? ChestBody->GetUnrealWorldTransform().GetLocation() : (PelvisPos + SafeUp * 38.0f);
        const FVector HeadPos = HeadBody ? HeadBody->GetUnrealWorldTransform().GetLocation() : (ChestPos + SafeUp * 26.0f);

        FVector SpineUp = (ChestPos - PelvisPos).GetSafeNormal();
        if (SpineUp.IsNearlyZero()) SpineUp = SafeUp;

        FVector ShoulderRight = FVector::ZeroVector;
        if (LeftUpperArmBody && RightUpperArmBody)
        {
            ShoulderRight = (RightUpperArmBody->GetUnrealWorldTransform().GetLocation()
                - LeftUpperArmBody->GetUnrealWorldTransform().GetLocation()).GetSafeNormal();
        }
        else if (ActiveLeftHand && ActiveRightHand)
        {
            ShoulderRight = (ActiveRightHand->GetUnrealWorldTransform().GetLocation()
                - ActiveLeftHand->GetUnrealWorldTransform().GetLocation()).GetSafeNormal();
        }
        if (ShoulderRight.IsNearlyZero() || FMath::Abs(FVector::DotProduct(ShoulderRight, SpineUp)) > 0.96f)
        {
            const FVector RefAxis = (FMath::Abs(FVector::DotProduct(SpineUp, FVector::RightVector)) < 0.9f)
                ? FVector::RightVector
                : FVector::ForwardVector;
            ShoulderRight = FVector::CrossProduct(SpineUp, RefAxis).GetSafeNormal();
        }
        const FVector TorsoForward = FVector::CrossProduct(ShoulderRight, SpineUp).GetSafeNormal();
        const FVector TorsoVel = TorsoAnchor->GetUnrealWorldVelocity();

        auto ApplyInternalLimbPD = [](FBodyInstance* Limb, FBodyInstance* Anchor,
            const FVector& TargetWorldPos, const FVector& AnchorVel,
            const float Kp, const float Kd, const float MaxAccel, const float Weight)
        {
            if (!Limb || !Limb->IsValidBodyInstance() || !Limb->IsInstanceSimulatingPhysics() || Weight <= 0.02f)
            {
                return;
            }
            const FVector LimbPos = Limb->GetUnrealWorldTransform().GetLocation();
            const FVector LimbVel = Limb->GetUnrealWorldVelocity();
            if (LimbPos.ContainsNaN() || LimbVel.ContainsNaN() || TargetWorldPos.ContainsNaN())
            {
                return;
            }
            const FVector PosErr = TargetWorldPos - LimbPos;
            const FVector RelVel = LimbVel - AnchorVel;
            FVector Accel = (PosErr * Kp - RelVel * Kd) * Weight;
            Accel = Accel.GetClampedToMaxSize(MaxAccel);
            if (!Accel.ContainsNaN() && Accel.SizeSquared() > 1.0)
            {
                Limb->AddForce(Accel, /*bAllowSubstepping=*/false, /*bAccelChange=*/true);
                if (Anchor && Anchor->IsValidBodyInstance() && Anchor->IsInstanceSimulatingPhysics())
                {
                    const float LimbMass = FMath::Max(0.25f, Limb->GetBodyMass());
                    const float AnchorMass = FMath::Max(1.0f, Anchor->GetBodyMass());
                    const float MassRatio = FMath::Clamp(LimbMass / AnchorMass, 0.05f, 0.45f);
                    Anchor->AddForce(-Accel * MassRatio, /*bAllowSubstepping=*/false, /*bAccelChange=*/true);
                }
            }
        };

        // (1) Soft Head Stabilization & Ground Avoidance:
        if (HeadBody)
        {
            const float HeadNearGround = State.bHasGroundContactNear
                ? (1.0f - FMath::Clamp((State.GroundDistanceCm - 35.0f) / 115.0f, 0.0f, 1.0f))
                : 0.0f;
            const float HeadProtectWeight = ReflexStrength * FMath::Clamp(
                FMath::Max(HeadNearGround * 0.85f, State.ImpactShockAlpha * 0.85f) + FlailAlpha * 0.25f,
                0.0f, 1.0f);

            const FVector IdealHeadPos = ChestPos
                + SpineUp * 26.0f
                + SafeUp * (12.0f * HeadNearGround)
                + TorsoForward * (8.0f * State.ImpactShockAlpha);
            ApplyInternalLimbPD(HeadBody, TorsoAnchor, IdealHeadPos, TorsoVel, 12.0f, 3.2f, 520.0f, HeadProtectWeight);

            const FVector HeadAngVel = HeadBody->GetUnrealWorldAngularVelocityInRadians();
            if (!HeadAngVel.ContainsNaN() && HeadAngVel.SizeSquared() > 0.25)
            {
                const FVector HeadDampTorque = (-HeadAngVel * (3.2f * ReflexStrength)).GetClampedToMaxSize(16.0);
                HeadBody->AddTorqueInRadians(HeadDampTorque, /*bAllowSubstepping=*/false, /*bAccelChange=*/true);
            }
        }

        // (2) Ground Impact Bracing (arms reach softly toward predicted ground impact):
        const float BraceWeight = ReflexStrength * State.SmoothedBraceAlpha * (1.0f - State.ImpactShockAlpha * 0.55f);
        if (BraceWeight > 0.05f)
        {
            const FVector PlanarVel = FVector::VectorPlaneProject(CoreVel, SafeUp).GetClampedToMaxSize(260.0);
            const FVector LeadOffset = PlanarVel * 0.16;
            const FVector BraceBase = State.bHasGroundContactNear
                ? (State.CachedGroundPoint + State.CachedGroundNormal * 10.0f)
                : (ChestPos - SafeUp * 75.0f);
            const FVector ToBrace = (BraceBase + LeadOffset - ChestPos).GetClampedToMaxSize(74.0);
            const FVector LeftBraceTarget = ChestPos + ToBrace - ShoulderRight * 28.0f;
            const FVector RightBraceTarget = ChestPos + ToBrace + ShoulderRight * 28.0f;

            ApplyInternalLimbPD(ActiveLeftHand, TorsoAnchor, LeftBraceTarget, TorsoVel, 11.5f, 3.0f, 780.0f, BraceWeight);
            ApplyInternalLimbPD(ActiveRightHand, TorsoAnchor, RightBraceTarget, TorsoVel, 11.5f, 3.0f, 780.0f, BraceWeight);
        }

        // (3) Subtle Airborne Physical Asymmetry (adds organic momentum alongside RagdollFall animation):
        const float WindmillWeight = ReflexStrength * FlailAlpha * (1.0f - State.SmoothedBraceAlpha * 0.65f) * (1.0f - State.ImpactShockAlpha * 0.50f);
        if (WindmillWeight > 0.05f)
        {
            const FVector LeftShoulder = LeftUpperArmBody ? LeftUpperArmBody->GetUnrealWorldTransform().GetLocation() : (ChestPos - ShoulderRight * 20.0f);
            const FVector RightShoulder = RightUpperArmBody ? RightUpperArmBody->GetUnrealWorldTransform().GetLocation() : (ChestPos + ShoulderRight * 20.0f);

            const float LPhase = PhaseBase;
            const float RPhase = PhaseBase + PI + 0.35f * FMath::Sin(PhaseBase * 0.43f);
            const FVector LeftWindmillTarget = LeftShoulder
                + TorsoForward * (40.0f * FMath::Cos(LPhase) + 14.0f)
                + SpineUp * (40.0f * FMath::Sin(LPhase) + 8.0f)
                - ShoulderRight * (26.0f + 14.0f * FMath::Sin(LPhase * 0.72f));
            const FVector RightWindmillTarget = RightShoulder
                + TorsoForward * (40.0f * FMath::Cos(RPhase) + 14.0f)
                + SpineUp * (40.0f * FMath::Sin(RPhase) + 8.0f)
                + ShoulderRight * (26.0f + 14.0f * FMath::Sin(RPhase * 0.72f));

            ApplyInternalLimbPD(ActiveLeftHand, TorsoAnchor, LeftWindmillTarget, TorsoVel, 7.5f, 2.4f, 460.0f, WindmillWeight);
            ApplyInternalLimbPD(ActiveRightHand, TorsoAnchor, RightWindmillTarget, TorsoVel, 7.5f, 2.4f, 460.0f, WindmillWeight);

            const float LegCycleL = PhaseBase * 1.12f + 1.1f;
            const float LegCycleR = LegCycleL + PI;
            const FVector LeftFootTarget = PelvisPos
                - SpineUp * (64.0f - 16.0f * FMath::Max(0.0f, FMath::Sin(LegCycleL)))
                + TorsoForward * (34.0f * FMath::Sin(LegCycleL))
                - ShoulderRight * 18.0f;
            const FVector RightFootTarget = PelvisPos
                - SpineUp * (64.0f - 16.0f * FMath::Max(0.0f, FMath::Sin(LegCycleR)))
                + TorsoForward * (34.0f * FMath::Sin(LegCycleR))
                + ShoulderRight * 18.0f;

            ApplyInternalLimbPD(ActiveLeftFoot, PelvisBody ? PelvisBody : TorsoAnchor, LeftFootTarget, TorsoVel, 6.5f, 2.2f, 380.0f, WindmillWeight);
            ApplyInternalLimbPD(ActiveRightFoot, PelvisBody ? PelvisBody : TorsoAnchor, RightFootTarget, TorsoVel, 6.5f, 2.2f, 380.0f, WindmillWeight);
        }

        // (4) Soft Impact Shock Protective Curl & Face Guard:
        const float GuardWeight = ReflexStrength * State.ImpactShockAlpha;
        if (GuardWeight > 0.05f)
        {
            const FVector LeftGuardTarget = HeadPos + TorsoForward * 18.0f - ShoulderRight * 14.0f - SpineUp * 6.0f;
            const FVector RightGuardTarget = HeadPos + TorsoForward * 18.0f + ShoulderRight * 14.0f - SpineUp * 6.0f;
            ApplyInternalLimbPD(ActiveLeftHand, TorsoAnchor, LeftGuardTarget, TorsoVel, 12.5f, 3.4f, 720.0f, GuardWeight);
            ApplyInternalLimbPD(ActiveRightHand, TorsoAnchor, RightGuardTarget, TorsoVel, 12.5f, 3.4f, 720.0f, GuardWeight);

            const FVector LeftTuckTarget = PelvisPos + TorsoForward * 28.0f - SpineUp * 44.0f - ShoulderRight * 16.0f;
            const FVector RightTuckTarget = PelvisPos + TorsoForward * 28.0f - SpineUp * 44.0f + ShoulderRight * 16.0f;
            ApplyInternalLimbPD(ActiveLeftFoot, PelvisBody ? PelvisBody : TorsoAnchor, LeftTuckTarget, TorsoVel, 8.5f, 2.6f, 520.0f, GuardWeight * 0.85f);
            ApplyInternalLimbPD(ActiveRightFoot, PelvisBody ? PelvisBody : TorsoAnchor, RightTuckTarget, TorsoVel, 8.5f, 2.6f, 520.0f, GuardWeight * 0.85f);
        }

        // (5) Gentle Torso Roll-Control on Ground:
        if (GroundNearWeight > 0.35f && CoreSpeed < 340.0f)
        {
            const FVector TorsoAngVel = TorsoAnchor->GetUnrealWorldAngularVelocityInRadians();
            if (!TorsoAngVel.ContainsNaN() && TorsoAngVel.SizeSquared() > 0.5)
            {
                const float RollDampStrength = 2.0f * GroundNearWeight * ReflexStrength;
                const FVector RollDampTorque = (-TorsoAngVel * RollDampStrength).GetClampedToMaxSize(14.0);
                TorsoAnchor->AddTorqueInRadians(RollDampTorque, /*bAllowSubstepping=*/false, /*bAccelChange=*/true);
            }
        }
    }

    // =========================================================================
    // SOFT MASS-SCALED SLERP JOINT DRIVES (Compliant Muscle Tone, Zero Stiffness)
    // =========================================================================
    const float ToneScale = State.SmoothedVitality
        * FMath::Lerp(0.22f, 1.05f, FMath::Max(FMath::Max(FlailAlpha, State.SmoothedBraceAlpha),
            FMath::Max(State.ImpactShockAlpha * 0.85f, MotionActivity * 0.40f * TimeRelaxFactor)));

    auto MakeLimitSafeTarget = [](const FConstraintInstance* Joint, const float PitchDeg, const float YawDeg, const float RollDeg) -> FQuat
    {
        if (!Joint)
        {
            return FQuat::Identity;
        }
        const auto ClampToMotion = [](const float AngleDeg, const EAngularConstraintMotion Motion, const float LimitDeg) -> float
        {
            if (Motion == ACM_Locked)
            {
                return 0.0f;
            }
            if (Motion == ACM_Limited)
            {
                const float SafeBound = FMath::Max(0.0f, LimitDeg * 0.86f);
                return FMath::Clamp(AngleDeg, -SafeBound, SafeBound);
            }
            return FMath::Clamp(AngleDeg, -68.0f, 68.0f);
        };

        const float SafePitch = ClampToMotion(PitchDeg, Joint->GetAngularSwing2Motion(), Joint->GetAngularSwing2Limit());
        const float SafeYaw = ClampToMotion(YawDeg, Joint->GetAngularSwing1Motion(), Joint->GetAngularSwing1Limit());
        const float SafeRoll = ClampToMotion(RollDeg, Joint->GetAngularTwistMotion(), Joint->GetAngularTwistLimit());
        const FQuat Result = FRotator(SafePitch, SafeYaw, SafeRoll).Quaternion().GetNormalized();
        return Result.ContainsNaN() ? FQuat::Identity : Result;
    };

    for (FConstraintInstance* Joint : SkeletalMesh.Constraints)
    {
        if (!Joint || SecondaryMotionRouting::IsSecondaryPhysicsBone(SkeletalMesh, Joint->ConstraintBone1))
        {
            continue;
        }

        TCHAR BoneBuf[FName::StringBufferSize];
        const int32 BoneLen = Joint->ConstraintBone1.ToString(BoneBuf);
        const bool bRightSide = IsRightSideBone(BoneBuf, BoneLen);
        const float SidePhase = bRightSide ? PI : 0.0f;
        const float SideSign = bRightSide ? 1.0f : -1.0f;
        const float OrganicWave = 0.22f * FMath::Sin(PhaseBase * 0.47f + SidePhase * 0.65f);

        const FBodyInstance* ChildBody = SkeletalMesh.GetBodyInstance(Joint->ConstraintBone1, false);
        const float ChildMassKg = (ChildBody && ChildBody->IsValidBodyInstance())
            ? FMath::Clamp(ChildBody->GetBodyMass(), 0.5f, 25.0f)
            : 4.0f;
        const float MassScale = FMath::Clamp(ChildMassKg / 4.5f, 0.35f, 2.4f);

        // Compliant, springy human-tendon stiffness values so joints yield fluidly on impact.
        float BaseStiffness = 40.0f;
        float BaseDamping = 9.0f;
        float BaseForceLimit = 2200.0f;
        float TargetPitch = 0.0f;
        float TargetYaw = 0.0f;
        float TargetRoll = 0.0f;

        if (FCString::Stristr(BoneBuf, TEXT("head")) != nullptr || FCString::Stristr(BoneBuf, TEXT("neck")) != nullptr)
        {
            BaseStiffness = 125.0f;
            BaseDamping = 22.0f;
            BaseForceLimit = 6500.0f;
            TargetPitch = (-12.0f - 10.0f * State.ImpactShockAlpha + 8.0f * FMath::Sin(PhaseBase * 0.68f)) * FMath::Max(FlailAlpha, State.ImpactShockAlpha);
            TargetYaw = (12.0f * FMath::Cos(PhaseBase * 0.54f)) * FlailAlpha;
        }
        else if (FCString::Stristr(BoneBuf, TEXT("spine")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("chest")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("torso")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("waist")) != nullptr)
        {
            BaseStiffness = 135.0f;
            BaseDamping = 26.0f;
            BaseForceLimit = 8500.0f;
            const float CurlPitch = -18.0f * State.ImpactShockAlpha;
            TargetPitch = CurlPitch + (-8.0f + 10.0f * FMath::Sin(PhaseBase * 0.62f)) * FlailAlpha;
            TargetYaw = (12.0f * FMath::Sin(PhaseBase * 0.70f)) * FlailAlpha;
        }
        else if (FCString::Stristr(BoneBuf, TEXT("forearm")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("lowerarm")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("elbow")) != nullptr)
        {
            BaseStiffness = 60.0f;
            BaseDamping = 12.0f;
            BaseForceLimit = 3200.0f;
            const float GuardFlex = 46.0f * State.ImpactShockAlpha;
            const float BraceFlex = 20.0f * State.SmoothedBraceAlpha;
            TargetPitch = FMath::Max(GuardFlex, BraceFlex)
                + (22.0f + 22.0f * (FMath::Sin(PhaseBase * 1.08f + SidePhase + 0.8f) + OrganicWave)) * FlailAlpha * (1.0f - State.ImpactShockAlpha * 0.6f);
        }
        else if (FCString::Stristr(BoneBuf, TEXT("upperarm")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("shoulder")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("clavicle")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("arm")) != nullptr)
        {
            BaseStiffness = 75.0f;
            BaseDamping = 14.0f;
            BaseForceLimit = 4500.0f;
            TargetPitch = (26.0f + 38.0f * (FMath::Sin(PhaseBase + SidePhase) + OrganicWave)) * FlailAlpha;
            TargetRoll = (SideSign * (22.0f + 24.0f * FMath::Cos(PhaseBase * 0.92f + SidePhase))) * FlailAlpha;
            TargetYaw = (SideSign * 18.0f * FMath::Sin(PhaseBase * 0.80f + SidePhase)) * FlailAlpha;
        }
        else if (FCString::Stristr(BoneBuf, TEXT("calf")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("shin")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("lowerleg")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("knee")) != nullptr)
        {
            BaseStiffness = 80.0f;
            BaseDamping = 15.0f;
            BaseForceLimit = 4800.0f;
            const float RestBend = bRightSide ? -26.0f : -16.0f;
            const float TuckBend = -50.0f * State.ImpactShockAlpha;
            const float AirBend = -42.0f - 26.0f * (FMath::Sin(PhaseBase * 1.08f + SidePhase + 0.6f) + OrganicWave * 0.85f);
            TargetPitch = FMath::Lerp(RestBend, AirBend, FlailAlpha) + TuckBend * (1.0f - FlailAlpha);
        }
        else if (FCString::Stristr(BoneBuf, TEXT("thigh")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("upleg")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("upperleg")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("leg")) != nullptr)
        {
            BaseStiffness = 95.0f;
            BaseDamping = 18.0f;
            BaseForceLimit = 6000.0f;
            const float RestHipPitch = bRightSide ? 14.0f : 8.0f;
            const float TuckHipPitch = 34.0f * State.ImpactShockAlpha;
            const float AirHipPitch = 28.0f + 38.0f * (FMath::Sin(PhaseBase * 1.12f + SidePhase + 1.3f) + OrganicWave * 0.85f);
            TargetPitch = FMath::Lerp(RestHipPitch, AirHipPitch, FlailAlpha) + TuckHipPitch * (1.0f - FlailAlpha);
        }

        const bool bEnableOrientationDrive = (BaseStiffness > KINDA_SMALL_NUMBER) && (ToneScale >= 0.08f);
        const bool bEnableVelocityDrive = (ToneScale >= 0.08f);
        const FQuat TargetOrientation = bEnableOrientationDrive
            ? MakeLimitSafeTarget(Joint, TargetPitch, TargetYaw, TargetRoll)
            : FQuat::Identity;

        Joint->SetAngularDriveMode(EAngularDriveMode::SLERP);
        Joint->SetOrientationDriveSLERP(bEnableOrientationDrive);
        Joint->SetAngularVelocityDriveSLERP(bEnableVelocityDrive);
        if (bEnableVelocityDrive)
        {
            const float AsyncScale = bAsyncPhysics ? 0.82f : 1.0f;
            Joint->SetAngularDriveParams(
                bEnableOrientationDrive ? (BaseStiffness * ToneScale * MassScale * AsyncScale) : 0.0f,
                BaseDamping * ToneScale * MassScale * AsyncScale,
                FMath::Max(250.0f, BaseForceLimit * ToneScale * MassScale));
        }
        else
        {
            Joint->SetAngularDriveParams(0.0f, 0.0f, 0.0f);
        }
        Joint->SetAngularOrientationTarget(TargetOrientation);
        Joint->SetAngularVelocityTarget(FVector::ZeroVector);
    }
}

bool UCharacterFunctionLibrary::ValidateRagdollActivation(USkeletalMeshComponent& Mesh, FString& OutReason)
{
    check(IsInGameThread());
    OutReason.Reset();
    const auto ValidTransform = [](const FTransform& Transform)
    {
        return !Transform.ContainsNaN() && Transform.IsRotationNormalized()
            && Transform.GetScale3D().GetAbsMin() > UE_KINDA_SMALL_NUMBER;
    };
    if (!ValidTransform(Mesh.GetComponentTransform()))
    {
        OutReason = TEXT("non-finite/degenerate mesh transform");
        return false;
    }
    const UPhysicsAsset* Asset = Mesh.GetPhysicsAsset();
    if (!IsValid(Asset) || Asset->SkeletalBodySetups.IsEmpty())
    {
        OutReason = TEXT("missing physics bodies");
        return false;
    }
    int32 ValidBodyCount = 0;
    for (const USkeletalBodySetup* Setup : Asset->SkeletalBodySetups)
    {
        if (!IsValid(Setup) || Mesh.GetBoneIndex(Setup->BoneName) == INDEX_NONE) continue;
        const FTransform BonePose = Mesh.GetSocketTransform(Setup->BoneName, RTS_World);
        if (!ValidTransform(BonePose))
        {
            OutReason = FString::Printf(TEXT("non-finite/degenerate pose: bone=%s"), *Setup->BoneName.ToString());
            return false;
        }
        const FBodyInstance* Body = Mesh.GetBodyInstance(Setup->BoneName, false);
        if (!Body || !Body->IsValidBodyInstance()) continue;
        const float Mass = Body->GetBodyMass();
        const FVector Inertia = Body->GetBodyInertiaTensor();
        if (!ValidTransform(Body->GetUnrealWorldTransform()) || !FMath::IsFinite(Mass) || Mass <= 0.0f
            || Inertia.ContainsNaN() || Inertia.GetMin() <= 0.0)
        {
            OutReason = FString::Printf(TEXT("invalid physics body: bone=%s mass=%g inertia=%s"),
                *Setup->BoneName.ToString(), Mass, *Inertia.ToString());
            return false;
        }
        ++ValidBodyCount;
    }
    if (ValidBodyCount == 0) OutReason = TEXT("no initialized physics bodies");
    return ValidBodyCount > 0;
}

namespace
{
    static bool PhysicsBoneExists(const USkeletalMesh* MeshAsset, const FName BoneName)
    {
        return IsValid(MeshAsset) && BoneName != NAME_None &&
            MeshAsset->GetRefSkeleton().FindBoneIndex(BoneName) != INDEX_NONE;
    }

    static int32 FindConstraintByBones(const UPhysicsAsset* PhysicsAsset, const FName BoneA, const FName BoneB)
    {
        if (!IsValid(PhysicsAsset))
        {
            return INDEX_NONE;
        }

        for (int32 Index = 0; Index < PhysicsAsset->ConstraintSetup.Num(); ++Index)
        {
            const UPhysicsConstraintTemplate* Constraint = PhysicsAsset->ConstraintSetup[Index];
            if (!IsValid(Constraint))
            {
                continue;
            }

            const FConstraintInstance& Instance = Constraint->DefaultInstance;
            const bool bSameOrder = Instance.ConstraintBone1 == BoneA && Instance.ConstraintBone2 == BoneB;
            const bool bReverseOrder = Instance.ConstraintBone1 == BoneB && Instance.ConstraintBone2 == BoneA;
            if (bSameOrder || bReverseOrder)
            {
                return Index;
            }
        }
        return INDEX_NONE;
    }

}

bool UCharacterFunctionLibrary::SanitizeRuntimePhysicsAsset(UPhysicsAsset *PhysicsAsset, const USkeletalMesh *MeshAsset)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("SanitizeRuntimePhysicsAsset must run on the game thread")))
    {
        return false;
    }

    if (!IsValid(PhysicsAsset) || !IsValid(MeshAsset))
    {
        return false;
    }

    // The runtime asset is a private DuplicateObject of the authored default PhysicsAsset. Remove
    // only entries that cannot be used by the newly imported skeleton; preserve authored body and
    // constraint settings instead of replacing them with another layer of duplicated subobjects.
    // Save authored collision exclusions by bone name BEFORE removing/reindexing bodies.
    // Not every excluded pair has a joint (e.g. overlapping torso/head colliders).
    TArray<TPair<FName, FName>> AuthoredDisabledPairs;
    for (const auto& Pair : PhysicsAsset->CollisionDisableTable)
    {
        const int32 A = Pair.Key.Indices[0];
        const int32 B = Pair.Key.Indices[1];
        if (PhysicsAsset->SkeletalBodySetups.IsValidIndex(A) && PhysicsAsset->SkeletalBodySetups.IsValidIndex(B)
            && IsValid(PhysicsAsset->SkeletalBodySetups[A]) && IsValid(PhysicsAsset->SkeletalBodySetups[B]))
        {
            AuthoredDisabledPairs.Emplace(PhysicsAsset->SkeletalBodySetups[A]->BoneName,
                PhysicsAsset->SkeletalBodySetups[B]->BoneName);
        }
    }
    TSet<FName> SeenBones;
    SeenBones.Reserve(PhysicsAsset->SkeletalBodySetups.Num());
    for (int32 Index = PhysicsAsset->SkeletalBodySetups.Num() - 1; Index >= 0; --Index)
    {
        USkeletalBodySetup* BodySetup = PhysicsAsset->SkeletalBodySetups[Index];
        if (!IsValid(BodySetup) || !PhysicsBoneExists(MeshAsset, BodySetup->BoneName) ||
            SeenBones.Contains(BodySetup->BoneName))
        {
            PhysicsAsset->SkeletalBodySetups.RemoveAt(Index);
            continue;
        }

        SeenBones.Add(BodySetup->BoneName);
        BodySetup->ClearFlags(RF_Public | RF_Standalone);
        BodySetup->SetFlags(RF_Transient);
    }

    TSet<FString> SeenConstraintPairs;
    SeenConstraintPairs.Reserve(PhysicsAsset->ConstraintSetup.Num());
    for (int32 Index = PhysicsAsset->ConstraintSetup.Num() - 1; Index >= 0; --Index)
    {
        UPhysicsConstraintTemplate* Constraint = PhysicsAsset->ConstraintSetup[Index];
        if (!IsValid(Constraint))
        {
            PhysicsAsset->ConstraintSetup.RemoveAt(Index);
            continue;
        }

        const FName BoneA = Constraint->DefaultInstance.ConstraintBone1;
        const FName BoneB = Constraint->DefaultInstance.ConstraintBone2;
        if (BoneA == BoneB || !PhysicsBoneExists(MeshAsset, BoneA) || !PhysicsBoneExists(MeshAsset, BoneB) ||
            !SeenBones.Contains(BoneA) || !SeenBones.Contains(BoneB))
        {
            PhysicsAsset->ConstraintSetup.RemoveAt(Index);
            continue;
        }

        FString A = BoneA.ToString();
        FString B = BoneB.ToString();
        if (A.Compare(B, ESearchCase::CaseSensitive) > 0)
        {
            Swap(A, B);
        }
        const FString PairKey = A + TEXT("\n") + B;
        if (SeenConstraintPairs.Contains(PairKey))
        {
            PhysicsAsset->ConstraintSetup.RemoveAt(Index);
            continue;
        }

        SeenConstraintPairs.Add(PairKey);
        Constraint->ClearFlags(RF_Public | RF_Standalone);
        Constraint->SetFlags(RF_Transient);
        Constraint->DefaultInstance.SetDisableCollision(true);
        Constraint->DefaultInstance.EnableProjection();
    }

    // Remap exclusions to surviving bodies, then include adjacent constraint pairs.
    PhysicsAsset->CollisionDisableTable.Empty();
    PhysicsAsset->UpdateBodySetupIndexMap();
    PhysicsAsset->UpdateBoundsBodiesArray();
    for (const auto& Pair : AuthoredDisabledPairs)
    {
        const int32 A = PhysicsAsset->FindBodyIndex(Pair.Key);
        const int32 B = PhysicsAsset->FindBodyIndex(Pair.Value);
        if (A != INDEX_NONE && B != INDEX_NONE && A != B) PhysicsAsset->DisableCollision(A, B);
    }
    for (const UPhysicsConstraintTemplate* Constraint : PhysicsAsset->ConstraintSetup)
    {
        if (!IsValid(Constraint))
        {
            continue;
        }

        const int32 BodyA = PhysicsAsset->FindBodyIndex(Constraint->DefaultInstance.ConstraintBone1);
        const int32 BodyB = PhysicsAsset->FindBodyIndex(Constraint->DefaultInstance.ConstraintBone2);
        if (BodyA != INDEX_NONE && BodyB != INDEX_NONE && BodyA != BodyB)
        {
            PhysicsAsset->DisableCollision(BodyA, BodyB);
        }
    }
    return true;
}

void UCharacterFunctionLibrary::FinalizeRuntimePhysicsAsset(UPhysicsAsset *PhysicsAsset)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("FinalizeRuntimePhysicsAsset must run on the game thread")) ||
        !IsValid(PhysicsAsset))
    {
        return;
    }

    PhysicsAsset->UpdateBodySetupIndexMap();
    PhysicsAsset->UpdateBoundsBodiesArray();

#if WITH_EDITOR
    // Editor refresh stays in the runtime module at compile time. There is no project editor DLL
    // dependency, and packaged targets compile this block out completely.
    if (!IsRunningCommandlet()
        && !PhysicsAsset->HasAnyFlags(RF_BeginDestroyed | RF_FinishDestroyed))
    {
        PhysicsAsset->InvalidateAllPhysicsMeshes();
        PhysicsAsset->RefreshPhysicsAssetChange();
    }
#endif
}

void UCharacterFunctionLibrary::RemoveHairPhysicsBodiesAndConstraints(
    UPhysicsAsset *PhysicsAsset,
    const USkeletalMesh *MeshAsset)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("RemoveHairPhysicsBodiesAndConstraints must run on the game thread")))
    {
        return;
    }
    if (!IsValid(PhysicsAsset) || !IsValid(MeshAsset))
    {
        return;
    }

    const FReferenceSkeleton& RefSkeleton = MeshAsset->GetRefSkeleton();
    const int32 NumBones = RefSkeleton.GetNum();
    TArray<bool> IsHairBoneMask;
    IsHairBoneMask.Init(false, NumBones);
    for (int32 BoneIndex = 0; BoneIndex < NumBones; ++BoneIndex)
    {
        const FName BoneName = RefSkeleton.GetBoneName(BoneIndex);
        const int32 ParentIndex = RefSkeleton.GetParentIndex(BoneIndex);
        const bool bParentIsHair = (IsHairBoneMask.IsValidIndex(ParentIndex) && ParentIndex < BoneIndex && IsHairBoneMask[ParentIndex]);
        IsHairBoneMask[BoneIndex] = bParentIsHair
            || SecondaryMotionRouting::MatchesCanonicalRoot(BoneName, BONE_HAIR_ROOT)
            || SecondaryMotionRouting::MatchesCanonicalRoot(BoneName, BONE_DYN_ROOT)
            || SecondaryMotionRouting::IsHairLikeBoneName(BoneName);
    }

    const auto IsHairBoneName = [&](const FName BoneName) -> bool
    {
        if (BoneName == NAME_None) return false;
        if (SecondaryMotionRouting::IsFacialOrEyeBoneName(BoneName)) return true;
        const int32 BoneIdx = RefSkeleton.FindBoneIndex(BoneName);
        if (IsHairBoneMask.IsValidIndex(BoneIdx))
        {
            return IsHairBoneMask[BoneIdx];
        }
        return SecondaryMotionRouting::MatchesCanonicalRoot(BoneName, BONE_HAIR_ROOT)
            || SecondaryMotionRouting::MatchesCanonicalRoot(BoneName, BONE_DYN_ROOT)
            || SecondaryMotionRouting::IsHairLikeBoneName(BoneName);
    };

    // Snapshot authored and sanitized collision exclusions by bone name BEFORE removing bodies
    // shifts SkeletalBodySetups indices. Wiping CollisionDisableTable without remapping lets
    // overlapping torso/limb colliders self-collide and fight Chaos joint projection.
    TArray<TPair<FName, FName>> SurvivingDisabledPairs;
    SurvivingDisabledPairs.Reserve(PhysicsAsset->CollisionDisableTable.Num());
    for (const auto& Pair : PhysicsAsset->CollisionDisableTable)
    {
        const int32 A = Pair.Key.Indices[0];
        const int32 B = Pair.Key.Indices[1];
        if (PhysicsAsset->SkeletalBodySetups.IsValidIndex(A) && PhysicsAsset->SkeletalBodySetups.IsValidIndex(B)
            && IsValid(PhysicsAsset->SkeletalBodySetups[A]) && IsValid(PhysicsAsset->SkeletalBodySetups[B]))
        {
            SurvivingDisabledPairs.Emplace(
                PhysicsAsset->SkeletalBodySetups[A]->BoneName,
                PhysicsAsset->SkeletalBodySetups[B]->BoneName);
        }
    }

    bool bModified = false;
    for (int32 Index = PhysicsAsset->ConstraintSetup.Num() - 1; Index >= 0; --Index)
    {
        const UPhysicsConstraintTemplate* Template = PhysicsAsset->ConstraintSetup[Index];
        if (!IsValid(Template)
            || IsHairBoneName(Template->DefaultInstance.ConstraintBone1)
            || IsHairBoneName(Template->DefaultInstance.ConstraintBone2))
        {
            PhysicsAsset->ConstraintSetup.RemoveAt(Index);
            bModified = true;
        }
    }

    for (int32 Index = PhysicsAsset->SkeletalBodySetups.Num() - 1; Index >= 0; --Index)
    {
        const USkeletalBodySetup* Setup = PhysicsAsset->SkeletalBodySetups[Index];
        if (!IsValid(Setup) || IsHairBoneName(Setup->BoneName))
        {
            PhysicsAsset->SkeletalBodySetups.RemoveAt(Index);
            bModified = true;
        }
    }

    if (bModified)
    {
        PhysicsAsset->CollisionDisableTable.Empty();
        PhysicsAsset->UpdateBodySetupIndexMap();
        PhysicsAsset->UpdateBoundsBodiesArray();

        for (const TPair<FName, FName>& Pair : SurvivingDisabledPairs)
        {
            const int32 BodyA = PhysicsAsset->FindBodyIndex(Pair.Key);
            const int32 BodyB = PhysicsAsset->FindBodyIndex(Pair.Value);
            if (BodyA != INDEX_NONE && BodyB != INDEX_NONE && BodyA != BodyB)
            {
                PhysicsAsset->DisableCollision(BodyA, BodyB);
            }
        }
        for (const UPhysicsConstraintTemplate* Constraint : PhysicsAsset->ConstraintSetup)
        {
            if (!IsValid(Constraint))
            {
                continue;
            }
            const int32 BodyA = PhysicsAsset->FindBodyIndex(Constraint->DefaultInstance.ConstraintBone1);
            const int32 BodyB = PhysicsAsset->FindBodyIndex(Constraint->DefaultInstance.ConstraintBone2);
            if (BodyA != INDEX_NONE && BodyB != INDEX_NONE && BodyA != BodyB)
            {
                PhysicsAsset->DisableCollision(BodyA, BodyB);
            }
        }
    }
}

void UCharacterFunctionLibrary::SetupAllBodiesBelowCollidersAndConstraints(
    UPhysicsAsset *PhysicsAsset,
    const USkeletalMesh *MeshAsset,
    const FName &RootBoneName)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("PhysicsAsset body/constraint creation must run on the game thread")))
    {
        return;
    }

    if (!IsValid(PhysicsAsset) || !IsValid(MeshAsset))
    {
        return;
    }

    const bool bHairChain = SecondaryMotionRouting::MatchesCanonicalRoot(RootBoneName, BONE_HAIR_ROOT)
        || SecondaryMotionRouting::IsHairLikeBoneName(RootBoneName);
    const bool bDynChain = SecondaryMotionRouting::MatchesCanonicalRoot(RootBoneName, BONE_DYN_ROOT);
    if (!bHairChain && !bDynChain)
    {
        return;
    }

    const FReferenceSkeleton& RefSkeleton = MeshAsset->GetRefSkeleton();
    const int32 RootBoneIndex = RefSkeleton.FindBoneIndex(RootBoneName);
    if (RootBoneIndex == INDEX_NONE)
    {
        // Canonical labels are authoring conventions, not a reason to disable motion when an importer
        // keeps a namespace/prefix or exposes top-level hair chains directly.
        TArray<FName> ResolvedRoots;
        if (bHairChain)
        {
            SecondaryMotionRouting::GatherHairPhysicsRoots(*MeshAsset, ResolvedRoots);
        }
        else
        {
            SecondaryMotionRouting::GatherDynPhysicsRoots(*MeshAsset, ResolvedRoots);
        }
        for (const FName ResolvedRoot : ResolvedRoots)
        {
            if (ResolvedRoot != RootBoneName)
            {
                SetupAllBodiesBelowCollidersAndConstraints(PhysicsAsset, MeshAsset, ResolvedRoot);
            }
        }
        return;
    }

    TArray<TArray<int32>> ChildrenByParent;
    ChildrenByParent.SetNum(RefSkeleton.GetNum());
    for (int32 BoneIndex = 0; BoneIndex < RefSkeleton.GetNum(); ++BoneIndex)
    {
        const int32 ParentIndex = RefSkeleton.GetParentIndex(BoneIndex);
        if (ChildrenByParent.IsValidIndex(ParentIndex))
        {
            ChildrenByParent[ParentIndex].Add(BoneIndex);
        }
    }

    TArray<int32> BoneIndicesToProcess;
    BoneIndicesToProcess.Reserve(RefSkeleton.GetNum());
    BoneIndicesToProcess.Add(RootBoneIndex);
    for (int32 QueueIndex = 0; QueueIndex < BoneIndicesToProcess.Num(); ++QueueIndex)
    {
        const int32 ParentIndex = BoneIndicesToProcess[QueueIndex];
        if (ChildrenByParent.IsValidIndex(ParentIndex))
        {
            BoneIndicesToProcess.Append(ChildrenByParent[ParentIndex]);
        }
    }

    // Bound the actual secondary subtree, not the total imported skeleton. Face/finger/helper bones
    // outside hairRoot/dynRoot must never disable secondary motion.
    constexpr int32 MaxGeneratedSecondaryBodiesPerRoot = 512;
    if (BoneIndicesToProcess.Num() > MaxGeneratedSecondaryBodiesPerRoot)
    {
        UE_LOG(LogTemp, Warning,
            TEXT("Secondary physics subtree is too large; generated fallback skipped. Root=%s Bodies=%d Limit=%d"),
            *RootBoneName.ToString(), BoneIndicesToProcess.Num(), MaxGeneratedSecondaryBodiesPerRoot);
        return;
    }

    TMap<FName, USkeletalBodySetup*> BodyByBone;
    BodyByBone.Reserve(PhysicsAsset->SkeletalBodySetups.Num() + BoneIndicesToProcess.Num());
    for (USkeletalBodySetup* ExistingBody : PhysicsAsset->SkeletalBodySetups)
    {
        if (IsValid(ExistingBody) && ExistingBody->BoneName != NAME_None)
        {
            BodyByBone.FindOrAdd(ExistingBody->BoneName) = ExistingBody;
        }
    }

    // A standalone strand needs an animation-driven parent even when the imported
    // asset has no head body. Add only a missing immediate parent, never replace it.
    int32 GeneratedAnchorIndex = INDEX_NONE;
    const int32 AnchorIndex = RefSkeleton.GetParentIndex(RootBoneIndex);
    if (AnchorIndex != INDEX_NONE)
    {
        const FName AnchorName = RefSkeleton.GetBoneName(AnchorIndex);
        if (!BodyByBone.Contains(AnchorName))
        {
            USkeletalBodySetup* Anchor = NewObject<USkeletalBodySetup>(PhysicsAsset, NAME_None, RF_Transient);
            if (IsValid(Anchor))
            {
                Anchor->BoneName = AnchorName;
                Anchor->PhysicsType = PhysType_Default;
                FKSphereElem Shape;
                Shape.Radius = SECONDARY_BODY_RADIUS;
                Anchor->AggGeom.SphereElems.Add(Shape);
                Anchor->DefaultInstance.SetCollisionEnabled(ECollisionEnabled::PhysicsOnly);
                Anchor->DefaultInstance.SetResponseToAllChannels(ECR_Ignore);
                PhysicsAsset->SkeletalBodySetups.Add(Anchor);
                BodyByBone.Add(AnchorName, Anchor);
                GeneratedAnchorIndex = AnchorIndex;
            }
        }
    }

    TArray<int32> SecondaryBodyIndices;
    SecondaryBodyIndices.Reserve(BoneIndicesToProcess.Num());
    for (const int32 BoneIndex : BoneIndicesToProcess)
    {
        if (BoneIndex < 0 || BoneIndex >= RefSkeleton.GetNum())
        {
            continue;
        }

        const FName BoneName = RefSkeleton.GetBoneName(BoneIndex);
        USkeletalBodySetup* BodySetup = BodyByBone.FindRef(BoneName);
        const bool bHasAuthoredBody = IsValid(BodySetup);
        if (!bHasAuthoredBody)
        {
            BodySetup = NewObject<USkeletalBodySetup>(
                PhysicsAsset,
                MakeUniqueObjectName(PhysicsAsset, USkeletalBodySetup::StaticClass(), BoneName),
                RF_Transient);
            if (!IsValid(BodySetup))
            {
                continue;
            }
            BodySetup->BoneName = BoneName;
            PhysicsAsset->SkeletalBodySetups.Add(BodySetup);
            BodyByBone.Add(BoneName, BodySetup);

            // Generate a bounded fallback collider only when the imported PhysicsAsset has no body.
            // Never clear an authored collider from the working asset.
            FKSphereElem Sphere;
            Sphere.Radius = SECONDARY_BODY_RADIUS;
            // A sphere centered exactly on the locked joint has no gravity lever arm.
            // Place fallback mass along the segment so even a terminal bone can swing.
            FVector Segment = FVector::ZeroVector;
            for (const int32 ChildIndex : ChildrenByParent[BoneIndex])
            {
                Segment = RefSkeleton.GetRefBonePose()[ChildIndex].GetLocation();
                if (!Segment.IsNearlyZero()) break;
            }
            if (Segment.IsNearlyZero())
            {
                const FTransform& LocalPose = RefSkeleton.GetRefBonePose()[BoneIndex];
                Segment = LocalPose.GetRotation().UnrotateVector(LocalPose.GetLocation());
            }
            if (!Segment.ContainsNaN() && !Segment.IsNearlyZero())
            {
                Sphere.Center = Segment.GetClampedToMaxSize(20.0f) * 0.5f;
            }
            Sphere.SetName(BoneName);
            BodySetup->AggGeom.SphereElems.Add(Sphere);

            BodySetup->DefaultInstance.InertiaTensorScale = FVector(1.0f);
            BodySetup->DefaultInstance.bOverrideMaxAngularVelocity = true;
            BodySetup->DefaultInstance.MaxAngularVelocity = SecondaryPhysicsTuning::HairMaxAngularVelocityDeg;
            BodySetup->DefaultInstance.SetMaxDepenetrationVelocity(SecondaryPhysicsTuning::HairMaxDepenetrationVelocity);
            BodySetup->DefaultInstance.SetOverrideIterationCounts(true);
            BodySetup->DefaultInstance.SetPositionSolverIterationCount(10);
            BodySetup->DefaultInstance.SetVelocitySolverIterationCount(4);
            BodySetup->DefaultInstance.SetProjectionSolverIterationCount(2);
            BodySetup->DefaultInstance.SleepFamily = ESleepFamily::Sensitive;

            const bool bIsAnchor = BoneIndex == RootBoneIndex;
            BodySetup->DefaultInstance.SetCollisionEnabled(
                bIsAnchor ? ECollisionEnabled::NoCollision : ECollisionEnabled::QueryAndPhysics);
            BodySetup->CollisionReponse = bIsAnchor
                ? EBodyCollisionResponse::BodyCollision_Disabled
                : EBodyCollisionResponse::BodyCollision_Enabled;
            BodySetup->DefaultInstance.SetResponseToChannel(ECC_WorldStatic, ECR_Ignore);
            BodySetup->DefaultInstance.SetResponseToChannel(ECC_WorldDynamic, ECR_Ignore);
        }

        // Keep an active Chaos particle and mass-bearing shape. Suppress contacts
        // with response filters, not NoCollision (which removes physics participation).
        BodySetup->DefaultInstance.SetResponseToAllChannels(ECR_Ignore);
        BodySetup->DefaultInstance.SetCollisionEnabled(ECollisionEnabled::PhysicsOnly);
        BodySetup->CollisionReponse = EBodyCollisionResponse::BodyCollision_Enabled;
        if (bHairChain)
        {
            BodySetup->DefaultInstance.SetMassScale(1.0f);
            BodySetup->DefaultInstance.SetMassOverride(SecondaryPhysicsTuning::HairBodyMassKg, true);
        }
        else
        {
            BodySetup->DefaultInstance.SetMassScale(0.02f);
        }
        BodySetup->DefaultInstance.LinearDamping = bHairChain ? SecondaryPhysicsTuning::HairLinearDamping : 0.5f;
        BodySetup->DefaultInstance.AngularDamping = bHairChain ? SecondaryPhysicsTuning::HairAngularDamping : 1.75f;
        BodySetup->DefaultInstance.InertiaTensorScale = FVector(1.0f);
        BodySetup->DefaultInstance.SleepFamily = ESleepFamily::Sensitive;
        BodySetup->DefaultInstance.bStartAwake = true;

        // Runtime state selects kinematic anchors in normal motion. Do not hard-code
        // Kinematic in the asset: full ragdoll must also simulate these bodies.
        BodySetup->PhysicsType = PhysType_Default;
        // Kinematic anchors must receive animation targets immediately; simulation-update mode is for
        // reading back a kinematic actor from Chaos and can leave the anchor stale for this use case.
        BodySetup->DefaultInstance.SetUpdateKinematicFromSimulation(false);
    }

    PhysicsAsset->UpdateBodySetupIndexMap();

    for (const int32 BoneIndex : BoneIndicesToProcess)
    {
        const int32 BodyIndex = PhysicsAsset->FindBodyIndex(RefSkeleton.GetBoneName(BoneIndex));
        if (BodyIndex != INDEX_NONE)
        {
            SecondaryBodyIndices.AddUnique(BodyIndex);
        }
    }

    // Keep the asset-level collision-disable table consistent for every pair in the secondary
    // subtree. Channel filters suppress other contacts while these pairs remain disabled
    // even if a later profile refresh changes the filter responses.
    for (int32 A = 0; A < SecondaryBodyIndices.Num(); ++A)
    {
        if (bHairChain)
        {
            // Hair must not push the head, limbs or a different secondary chain.
            for (int32 B = 0; B < PhysicsAsset->SkeletalBodySetups.Num(); ++B)
            {
                if (SecondaryBodyIndices[A] != B) PhysicsAsset->DisableCollision(SecondaryBodyIndices[A], B);
            }
        }
        else
        {
            for (int32 B = A + 1; B < SecondaryBodyIndices.Num(); ++B)
            {
                PhysicsAsset->DisableCollision(SecondaryBodyIndices[A], SecondaryBodyIndices[B]);
            }
        }
    }

    TArray<int32> ConstraintBoneIndices = BoneIndicesToProcess;
    if (GeneratedAnchorIndex != INDEX_NONE)
    {
        ConstraintBoneIndices.Add(GeneratedAnchorIndex);
    }
    for (const int32 ChildBoneIndex : ConstraintBoneIndices)
    {
        // Include the secondary root itself. The older working Chaos path constrained hairRoot/dynRoot
        // to the nearest authored parent body (for example head/chest) when one exists. Descendants
        // are then constrained to their direct secondary parents. This anchors the chain without
        // importing any of the old ragdoll behavior.
        int32 ParentBoneIndex = RefSkeleton.GetParentIndex(ChildBoneIndex);
        while (ParentBoneIndex != INDEX_NONE &&
            PhysicsAsset->FindBodyIndex(RefSkeleton.GetBoneName(ParentBoneIndex)) == INDEX_NONE)
        {
            ParentBoneIndex = RefSkeleton.GetParentIndex(ParentBoneIndex);
        }
        if (ParentBoneIndex == INDEX_NONE || ParentBoneIndex >= RefSkeleton.GetNum())
        {
            continue;
        }

        const FName ChildBoneName = RefSkeleton.GetBoneName(ChildBoneIndex);
        const FName ParentBoneName = RefSkeleton.GetBoneName(ParentBoneIndex);
        const int32 ChildBodyIndex = PhysicsAsset->FindBodyIndex(ChildBoneName);
        const int32 ParentBodyIndex = PhysicsAsset->FindBodyIndex(ParentBoneName);
        if (ChildBodyIndex == INDEX_NONE || ParentBodyIndex == INDEX_NONE || ChildBodyIndex == ParentBodyIndex)
        {
            continue;
        }

        const int32 ExistingConstraintIndex = FindConstraintByBones(PhysicsAsset, ChildBoneName, ParentBoneName);
        if (ExistingConstraintIndex != INDEX_NONE && PhysicsAsset->ConstraintSetup.IsValidIndex(ExistingConstraintIndex))
        {
            // Secondary chains need a known, non-locked angular profile. Imported constraints can be
            // fixed/locked and make the chain look completely rigid, so replace only constraints
            // whose child belongs to the canonical hairRoot/dynRoot subtree. No ragdoll constraint
            // outside this subtree is touched.
            PhysicsAsset->ConstraintSetup.RemoveAt(ExistingConstraintIndex);
        }

        UPhysicsConstraintTemplate* NewConstraint = NewObject<UPhysicsConstraintTemplate>(
            PhysicsAsset,
            MakeUniqueObjectName(PhysicsAsset, UPhysicsConstraintTemplate::StaticClass(), ChildBoneName),
            RF_Transient);
        if (!IsValid(NewConstraint))
        {
            continue;
        }

        const FTransform ChildToParentTransform = GetBoneDeltaTransform(*MeshAsset, ChildBoneIndex, ParentBoneIndex);
        FConstraintInstance& DefaultInstance = NewConstraint->DefaultInstance;
        DefaultInstance.JointName = ChildBoneName;
        DefaultInstance.ConstraintBone1 = ChildBoneName;
        DefaultInstance.ConstraintBone2 = ParentBoneName;
        const FVector SafeRefPos = ChildToParentTransform.GetLocation().ContainsNaN()
            ? FVector::ZeroVector
            : ChildToParentTransform.GetLocation();
        FVector RefPriAxis = ChildToParentTransform.GetUnitAxis(EAxis::X).GetSafeNormal();
        FVector RefSecAxis = ChildToParentTransform.GetUnitAxis(EAxis::Y).GetSafeNormal();
        if (RefPriAxis.ContainsNaN() || RefPriAxis.IsNearlyZero()) RefPriAxis = FVector::ForwardVector;
        if (RefSecAxis.ContainsNaN() || RefSecAxis.IsNearlyZero()) RefSecAxis = FVector::RightVector;
        DefaultInstance.SetRefPosition(EConstraintFrame::Frame2, SafeRefPos);
        DefaultInstance.SetRefOrientation(
            EConstraintFrame::Frame2,
            RefPriAxis,
            RefSecAxis);

        const float SwingLimitDegrees = bHairChain
            ? SecondaryPhysicsTuning::HairSwingLimitDegrees
            : SecondaryPhysicsTuning::DynamicSwingLimitDegrees;
        const float TwistLimitDegrees = bHairChain
            ? SecondaryPhysicsTuning::HairTwistLimitDegrees
            : SecondaryPhysicsTuning::DynamicTwistLimitDegrees;

        // A newly required parent follows its authored ancestor rigidly during full
        // ragdoll. Only secondary joints receive the hair/dynamic angular limits.
        const bool bGeneratedAnchor = ChildBoneIndex == GeneratedAnchorIndex;
        const EAngularConstraintMotion AngularMotion = bGeneratedAnchor
            ? EAngularConstraintMotion::ACM_Locked : EAngularConstraintMotion::ACM_Limited;
        DefaultInstance.SetLinearXLimit(ELinearConstraintMotion::LCM_Locked, 0.0f);
        DefaultInstance.SetLinearYLimit(ELinearConstraintMotion::LCM_Locked, 0.0f);
        DefaultInstance.SetLinearZLimit(ELinearConstraintMotion::LCM_Locked, 0.0f);
        DefaultInstance.SetAngularSwing1Limit(AngularMotion, SwingLimitDegrees);
        DefaultInstance.SetAngularSwing2Limit(AngularMotion, SwingLimitDegrees);
        DefaultInstance.SetAngularTwistLimit(AngularMotion, TwistLimitDegrees);
        DefaultInstance.SetDisableCollision(true);
        // Hair is a visual secondary chain, never a source of force for the character ragdoll.
        DefaultInstance.ProfileInstance.bParentDominates = bHairChain;
        if (bHairChain)
        {
            DefaultInstance.ProfileInstance.ContactTransferScale = 0.0f;
            DefaultInstance.ProfileInstance.ConeLimit.bSoftConstraint = true;
            DefaultInstance.ProfileInstance.ConeLimit.Stiffness = SecondaryPhysicsTuning::HairSoftLimitStiffness;
            DefaultInstance.ProfileInstance.ConeLimit.Damping = SecondaryPhysicsTuning::HairSoftLimitDamping;
            DefaultInstance.ProfileInstance.TwistLimit.bSoftConstraint = true;
            DefaultInstance.ProfileInstance.TwistLimit.Stiffness = SecondaryPhysicsTuning::HairSoftLimitStiffness;
            DefaultInstance.ProfileInstance.TwistLimit.Damping = SecondaryPhysicsTuning::HairSoftLimitDamping;
            DefaultInstance.SetAngularDriveMode(EAngularDriveMode::SLERP);
            DefaultInstance.SetOrientationDriveSLERP(true);
            DefaultInstance.SetAngularVelocityDriveSLERP(true);
            DefaultInstance.SetAngularDriveParams(
                SecondaryPhysicsTuning::HairAngularDriveStiffness,
                SecondaryPhysicsTuning::HairAngularDriveDamping,
                0.0f);
        }
        DefaultInstance.EnableProjection();
#if WITH_EDITOR
        NewConstraint->SetDefaultProfile(DefaultInstance);
#endif
        PhysicsAsset->ConstraintSetup.Add(NewConstraint);
        PhysicsAsset->DisableCollision(ChildBodyIndex, ParentBodyIndex);
    }

    PhysicsAsset->UpdateBodySetupIndexMap();
    PhysicsAsset->UpdateBoundsBodiesArray();
}


USkeleton *UCharacterFunctionLibrary::DuplicateSkeleton(const USkeleton *SourceSkeleton)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("DuplicateSkeleton must run on the game thread")))
    {
        return nullptr;
    }

    if (!IsValid(SourceSkeleton))
    {
        return nullptr;
    }

    USkeleton* NewSkeleton = DuplicateObject<USkeleton>(
        SourceSkeleton,
        GetTransientPackage(),
        MakeUniqueObjectName(GetTransientPackage(), USkeleton::StaticClass(), FName(TEXT("RuntimeCharacterSkeleton"))));
    if (IsValid(NewSkeleton))
    {
        NewSkeleton->ClearFlags(RF_Public | RF_Standalone);
        NewSkeleton->SetFlags(RF_Transient);
    }
    return NewSkeleton;
}

USkeleton *UCharacterFunctionLibrary::MergeSkeleton(const USkeleton *Source, const USkeleton *Target)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("MergeSkeleton must run on the game thread")))
    {
        return nullptr;
    }

    if (!IsValid(Source))
    {
        return nullptr;
    }

    USkeleton* NewSkeleton = DuplicateSkeleton(Source);
    if (!IsValid(NewSkeleton) || !IsValid(Target))
    {
        return NewSkeleton;
    }

    const FReferenceSkeleton& TargetRefSkeleton = Target->GetReferenceSkeleton();
    int32 AddedCount = 0;
    {
        FReferenceSkeletonModifier SkeletonModifier(NewSkeleton);

        for (int32 BoneIndex = 0; BoneIndex < TargetRefSkeleton.GetRawBoneNum(); ++BoneIndex)
        {
            const FMeshBoneInfo& BoneInfo = TargetRefSkeleton.GetRawRefBoneInfo()[BoneIndex];
            if (BoneInfo.Name == NAME_None || SkeletonModifier.FindBoneIndex(BoneInfo.Name) != INDEX_NONE)
            {
                continue;
            }

            const int32 TargetParentIndex = TargetRefSkeleton.GetParentIndex(BoneIndex);
            if (TargetParentIndex == INDEX_NONE || !TargetRefSkeleton.GetRawRefBoneInfo().IsValidIndex(TargetParentIndex))
            {
                // A merged runtime skeleton must keep a single valid root. Ignore an unrelated root.
                continue;
            }

            const FName ParentName = TargetRefSkeleton.GetRawRefBoneInfo()[TargetParentIndex].Name;
            const int32 NewParentIndex = SkeletonModifier.FindBoneIndex(ParentName);
            if (NewParentIndex == INDEX_NONE)
            {
                // Parentless/orphaned target bones are unsafe for runtime animation evaluation.
                continue;
            }

            const FTransform& BoneTransform = TargetRefSkeleton.GetRawRefBonePose()[BoneIndex];
            if (BoneTransform.ContainsNaN())
            {
                continue;
            }

            FMeshBoneInfo NewBoneInfo(BoneInfo.Name, BoneInfo.Name.ToString(), NewParentIndex);
            SkeletonModifier.Add(NewBoneInfo, BoneTransform);
            ++AddedCount;
        }
    }

    if (AddedCount > 0)
    {
        const int32 TargetBoneCount = NewSkeleton->GetReferenceSkeleton().GetRawBoneNum();
        if (FArrayProperty* BoneTreeProp = FindFProperty<FArrayProperty>(USkeleton::StaticClass(), TEXT("BoneTree")))
        {
            FScriptArrayHelper ArrayHelper(BoneTreeProp, BoneTreeProp->ContainerPtrToValuePtr<void>(NewSkeleton));
            if (ArrayHelper.Num() < TargetBoneCount)
            {
                ArrayHelper.Resize(TargetBoneCount);
            }
        }
    }
    return NewSkeleton;
}

FVector UCharacterFunctionLibrary::GetBoneLocation(const USkeletalMeshComponent &SkeletalMesh, const FName &BoneName)
{
    if (SkeletalMesh.DoesSocketExist(BoneName))
    {
        return SkeletalMesh.GetSocketLocation(BoneName);
    }
    return FVector::ZeroVector;
}

FRotator UCharacterFunctionLibrary::GetBoneRotation(const USkeletalMeshComponent &SkeletalMesh, const FName &BoneName)
{
    if (SkeletalMesh.DoesSocketExist(BoneName))
    {
        return SkeletalMesh.GetSocketRotation(BoneName);
    }
    return FRotator::ZeroRotator;
}

#undef SECONDARY_BODY_RADIUS
#undef BONE_HAIR_ROOT_WEIGHT
