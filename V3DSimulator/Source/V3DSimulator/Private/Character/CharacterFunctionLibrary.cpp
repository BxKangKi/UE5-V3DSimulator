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

#define SECONDARY_BODY_RADIUS 1.0f
#define BONE_HAIR_ROOT_WEIGHT 1.0f
#define DYN_ROOT_WEIGHT 0.85f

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

// Hair belongs exclusively to the animation solver; dynRoot chains use Chaos.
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
        ConfigureBodyPhysics(SkeletalMesh, DynRoot, true, DYN_ROOT_WEIGHT, false);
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
            UE_LOG(LogTemp, Warning,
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
        if (SecondaryMotionRouting::IsHairPhysicsBone(SkeletalMesh, BoneName))
        {
            // Ensure hair never accidentally simulates in Chaos.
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

void UCharacterFunctionLibrary::BlendRagdoll(USkeletalMeshComponent &SkeletalMesh, const float Weight, const float Threshold)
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
        const FName BoneName = (Body->InstanceBoneIndex != INDEX_NONE)
            ? SkeletalMesh.GetBoneName(Body->InstanceBoneIndex)
            : NAME_None;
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
            Body->SetInstanceSimulatePhysics(true, true, true);
        }
        Body->SetEnableGravity(true);
        Body->SetUseCCD(true);
        Body->SetMaxDepenetrationVelocity(bAsyncPhysics ? 240.0f : 360.0f);
        Body->SetMaxAngularVelocityInRadians(FMath::DegreesToRadians(bAsyncPhysics ? 480.0f : 600.0f), false, true);
        // Balanced native damping: low enough for crisp gravity falls, stable for async Chaos solver.
        Body->LinearDamping = 0.04f;
        Body->AngularDamping = bAsyncPhysics ? 1.45f : 1.15f;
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

    // Sample true core torso/pelvis bodies (not arbitrary distal limbs) so arm/leg spin cannot
    // falsely keep airborne bracing active while the character is already resting on the ground.
    FVector CoreVel = FVector::ZeroVector;
    int32 CoreSamples = 0;
    FVector FallbackVel = FVector::ZeroVector;
    int32 FallbackSamples = 0;

    auto IsCoreTorsoBone = [](const FName BoneName) -> bool
    {
        if (BoneName == NAME_None)
        {
            return false;
        }
        // The numeric FName suffix also needs space; never truncate a classification key.
        TCHAR NameBuf[FName::StringBufferSize];
        BoneName.ToString(NameBuf);
        return FCString::Stristr(NameBuf, TEXT("hip")) != nullptr
            || FCString::Stristr(NameBuf, TEXT("pelvis")) != nullptr
            || FCString::Stristr(NameBuf, TEXT("spine")) != nullptr
            || FCString::Stristr(NameBuf, TEXT("chest")) != nullptr
            || FCString::Stristr(NameBuf, TEXT("torso")) != nullptr
            || FCString::Stristr(NameBuf, TEXT("waist")) != nullptr;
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
            // True solver explosion (> 300 m/s): hard-clamp to safe ceiling.
            Body->SetLinearVelocity(Vel.GetClampedToMaxSize(MaxRagdollLinearSpeed), false, false);
        }
        else if (SpeedSq > FMath::Square(MaxRagdollLinearSpeed))
        {
            // Use AddImpulse(..., bVelChange=true) rather than SetLinearVelocity(..., bAddToCurrent=true).
            // Under UE5 Chaos Async Physics, SetLinearVelocity reads stale GT velocity and marks V dirty,
            // overwriting PT gravity and collision impulses; AddImpulse accumulates into Chaos's additive
            // impulse buffer on PT without touching V.
            const double Speed = FMath::Sqrt(SpeedSq);
            const double Excess = FMath::Min(Speed - MaxRagdollLinearSpeed, 2000.0);
            const FVector OpposingDelta = -(Vel / Speed) * Excess;
            Body->AddImpulse(OpposingDelta, /*bVelChange=*/true);
        }
        // Repair both channels in the same frame. A bad linear velocity must not skip the
        // angular NaN guard, especially when both came from the same unstable solver step.
        const FVector AngVel = Body->GetUnrealWorldAngularVelocityInRadians();
        if (AngVel.ContainsNaN())
        {
            Body->SetAngularVelocityInRadians(FVector::ZeroVector, false, false);
        }
        else if (!bAsyncPhysics && AngVel.SizeSquared() > 144.0) // > 12 rad/s
        {
            Body->SetAngularVelocityInRadians(AngVel.GetClampedToMaxSize(12.0), false, false);
        }

        if (bNaNLinearVelocity) continue; // Only skip NaN samples; high-speed bodies still feed bracing.

        const FVector SampleVel = (SpeedSq > FMath::Square(MaxRagdollLinearSpeed))
            ? Vel.GetClampedToMaxSize(MaxRagdollLinearSpeed)
            : Vel;
        const FName BoneName = (Body->InstanceBoneIndex != INDEX_NONE)
            ? SkeletalMesh.GetBoneName(Body->InstanceBoneIndex)
            : NAME_None;
        if (IsCoreTorsoBone(BoneName))
        {
            CoreVel += SampleVel;
            ++CoreSamples;
        }
        FallbackVel += SampleVel;
        ++FallbackSamples;
    }

    if (CoreSamples > 0)
    {
        CoreVel /= static_cast<double>(CoreSamples);
    }
    else if (FallbackSamples > 0)
    {
        CoreVel = FallbackVel / static_cast<double>(FallbackSamples);
    }

    const float CoreSpeed = static_cast<float>(CoreVel.Size());
    const float CoreVertSpeed = static_cast<float>(FMath::Abs(FVector::DotProduct(CoreVel, SafeUp)));

    // Continuous airborne/ground blend with exponential smoothing (no discontinuous threshold snaps).
    const float VerticalAirFactor = FMath::Clamp((CoreVertSpeed - 65.0f) / 260.0f, 0.0f, 1.0f);
    const float TotalSpeedAirFactor = FMath::Clamp((CoreSpeed - 150.0f) / 380.0f, 0.0f, 1.0f);
    const float TargetAirborneAlpha = FMath::Clamp(FMath::Max(VerticalAirFactor, TotalSpeedAirFactor * 0.80f), 0.0f, 1.0f);

    // Ground-sliding settle friction engages ONLY when nearly horizontal AND already slow
    // (never during high-speed horizontal mid-air flight where CoreVertSpeed is briefly ~0).
    const float HorizontalSlideWeight = 1.0f - FMath::Clamp((CoreVertSpeed - 12.0f) / 24.0f, 0.0f, 1.0f);
    const float LowSpeedSettleWeight = 1.0f - FMath::Clamp((CoreSpeed - 180.0f) / 270.0f, 0.0f, 1.0f);
    const float TargetPlanarDrag = 0.85f * HorizontalSlideWeight * LowSpeedSettleWeight;

    FEuphoriaRagdollState LocalFallbackState;
    FEuphoriaRagdollState& State = InOutState ? *InOutState : LocalFallbackState;
    if (!State.bInitialized)
    {
        State.bInitialized = true;
        State.ActiveTime = 0.0f;
        State.MotionPhase = static_cast<float>(GetTypeHash(SkeletalMesh.GetOwner()) & 0xFF) * 0.025f;
        State.SmoothedAirborneAlpha = TargetAirborneAlpha;
        State.SmoothedGroundDragScale = TargetPlanarDrag;
        State.SmoothedVitality = RequestedVitality;
    }
    else
    {
        State.ActiveTime += SafeDelta;
        State.SmoothedAirborneAlpha = FMath::FInterpTo(State.SmoothedAirborneAlpha, TargetAirborneAlpha, SafeDelta, 6.0f);
        State.SmoothedGroundDragScale = FMath::FInterpTo(State.SmoothedGroundDragScale, TargetPlanarDrag, SafeDelta, 6.5f);
        State.SmoothedVitality = FMath::FInterpTo(State.SmoothedVitality, RequestedVitality, SafeDelta, 3.0f);
    }

    // Increment phase monotonically with lively, natural Euphoria panic-flailing cadence (~1.15-1.85 Hz).
    // Monotonic integration guarantees zero phase-jump spasms even at huge WorldTime or sudden bounces.
    const float SmoothCadenceRadPerSec = FMath::Lerp(11.0f, 17.5f, State.SmoothedAirborneAlpha);
    State.MotionPhase = FMath::Fmod(State.MotionPhase + SmoothCadenceRadPerSec * SafeDelta, UE_TWO_PI * 100.0f);

    // Physically realistic aerodynamic quadratic drag + ground sliding friction:
    // - Quadratic horizontal aero drag (-k * |v_h| * v_h) strongly decelerates high-speed launches
    //   (e.g. bailing from a fast car) without ever making low-speed ledge falls float.
    // - Vertical aero drag activates ONLY above 1150 cm/s (realistic terminal velocity ~2800 cm/s)
    //   so normal gravity falls stay 100% crisp.
    // - Linear planar friction slows ground sliding smoothly to a stop.
    // Real-world sea-level air drag for a human body: a_drag = -(0.5 * rho * Cd * A / m) * |v| * v
    // rho = 1.225 kg/m^3, Cd ~= 1.0, A ~= 0.65 m^2, m ~= 65 kg => k ~= 0.000061 cm^-1 (terminal velocity ~40-45 m/s).
    // Exact real-world sea-level Earth atmospheric drag (purely quadratic, isotropic 3D):
    //   a_drag = -(0.5 * rho * Cd * A / m) * |v| * v
    //   rho = 1.225 kg/m^3, Cd = 0.95, A = 0.58 m^2, m = 70 kg => k = 0.000048 cm^-1
    //   Terminal velocity under 980 cm/s^2 gravity: sqrt(980 / 0.000048) ~= 45.2 m/s (163 km/h).
    // Integrated analytically (dv = -v * (k*|v|*dt)/(1 + k*|v|*dt)) and applied as an additive
    // velocity delta (bAddToCurrent=true, bAutoWake=false) so gravity and Chaos collisions
    // are never interrupted and Async Physics never drops the drag.
    constexpr double SeaLevelAeroDragK = 0.000048; // cm^-1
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

        // Only apply when meaningful (> 0.1 cm/s) so resting bodies can sleep cleanly, and use
        // AddImpulse(..., bVelChange=true) so Chaos Async Physics adds this delta on top of live
        // PT gravity and collision impulses instead of overwriting PT velocity with stale GT V().
        if (DragDeltaV.SizeSquared() > 0.01)
        {
            Body->AddImpulse(DragDeltaV, /*bVelChange=*/true);
        }
    }

    // Soft skeleton-independent lateral separation between left & right legs so they never scissor into an X.
    TArray<FBodyInstance*, TInlineAllocator<4>> LeftLegBodies;
    TArray<FBodyInstance*, TInlineAllocator<4>> RightLegBodies;
    for (FBodyInstance* Body : SkeletalMesh.Bodies)
    {
        if (!Body || !Body->IsValidBodyInstance() || !Body->IsInstanceSimulatingPhysics()) continue;
        TCHAR LegBuf[FName::StringBufferSize];
        const int32 LegLen = Body->GetBodySetup() ? Body->GetBodySetup()->BoneName.ToString(LegBuf) : 0;
        if (LegLen <= 0) continue;
        const bool bIsLeg = FCString::Stristr(LegBuf, TEXT("thigh")) != nullptr
            || FCString::Stristr(LegBuf, TEXT("upleg")) != nullptr
            || FCString::Stristr(LegBuf, TEXT("calf")) != nullptr
            || FCString::Stristr(LegBuf, TEXT("shin")) != nullptr
            || FCString::Stristr(LegBuf, TEXT("lowerleg")) != nullptr
            || FCString::Stristr(LegBuf, TEXT("foot")) != nullptr;
        if (!bIsLeg) continue;
        const bool bRight = FCString::Stristr(LegBuf, TEXT("right")) != nullptr
            || (LegLen >= 2 && (LegBuf[LegLen - 2] == TEXT('_') || LegBuf[LegLen - 2] == TEXT('.'))
                && (LegBuf[LegLen - 1] == TEXT('r') || LegBuf[LegLen - 1] == TEXT('R')));
        if (bRight) RightLegBodies.Add(Body); else LeftLegBodies.Add(Body);
    }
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

    // Expressive Euphoria activity envelope: lively arm windmilling & leg bicycling while flying/falling,
    // relaxing smoothly into a natural bent anatomical pose once sliding/resting on the ground.
    const float TimeRelaxFactor = FMath::Lerp(1.0f, 0.58f, FMath::Clamp((State.ActiveTime - 3.5f) / 4.5f, 0.0f, 1.0f));
    const float MotionActivity = FMath::Clamp((CoreSpeed - 40.0f) / 240.0f, 0.0f, 1.0f);
    const float FlailAlpha = State.SmoothedAirborneAlpha * TimeRelaxFactor;
    const float ToneScale = State.SmoothedVitality
        * FMath::Lerp(0.24f, 1.45f, FMath::Max(FlailAlpha, MotionActivity * 0.48f * TimeRelaxFactor));
    const float PhaseBase = State.MotionPhase;

    // Clamp target angles inside each joint's authored limits (with 12% safety margin) so SLERP
    // drives express full natural arm windmilling and knee bends without fighting hard limits.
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
                const float SafeBound = FMath::Max(0.0f, LimitDeg * 0.88f);
                return FMath::Clamp(AngleDeg, -SafeBound, SafeBound);
            }
            return FMath::Clamp(AngleDeg, -72.0f, 72.0f);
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

        // ToString's length excludes '\0'; StringBufferSize also preserves numeric suffixes.
        TCHAR BoneBuf[FName::StringBufferSize];
        const int32 BoneLen = Joint->ConstraintBone1.ToString(BoneBuf);
        const bool bRightSide = FCString::Stristr(BoneBuf, TEXT("right")) != nullptr
            || (BoneLen >= 2 && (BoneBuf[BoneLen - 2] == TEXT('_') || BoneBuf[BoneLen - 2] == TEXT('.'))
                && (BoneBuf[BoneLen - 1] == TEXT('r') || BoneBuf[BoneLen - 1] == TEXT('R')));
        const float SidePhase = bRightSide ? PI : 0.0f;
        const float SideSign = bRightSide ? 1.0f : -1.0f;
        // Organic secondary harmonic prevents robotic metronomic symmetry.
        const float OrganicWave = 0.24f * FMath::Sin(PhaseBase * 0.47f + SidePhase * 0.65f);

        float BaseStiffness = 0.0f;
        float BaseDamping = 2.2f;
        float BaseForceLimit = 80.0f;
        float TargetPitch = 0.0f;
        float TargetYaw = 0.0f;
        float TargetRoll = 0.0f;

        if (FCString::Stristr(BoneBuf, TEXT("head")) != nullptr || FCString::Stristr(BoneBuf, TEXT("neck")) != nullptr)
        {
            // Reactive anti-whiplash chin tuck & natural look-around while tumbling.
            BaseStiffness = 28.0f;
            BaseDamping = 5.0f;
            BaseForceLimit = 360.0f;
            TargetPitch = (-12.0f + 12.0f * FMath::Sin(PhaseBase * 0.68f)) * FlailAlpha;
            TargetYaw = (16.0f * FMath::Cos(PhaseBase * 0.54f)) * FlailAlpha;
        }
        else if (FCString::Stristr(BoneBuf, TEXT("spine")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("chest")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("torso")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("waist")) != nullptr)
        {
            // Expressive torso twist & protective curl while airborne.
            BaseStiffness = 24.0f;
            BaseDamping = 4.6f;
            BaseForceLimit = 460.0f;
            TargetPitch = (-12.0f + 14.0f * FMath::Sin(PhaseBase * 0.62f)) * FlailAlpha;
            TargetYaw = (16.0f * FMath::Sin(PhaseBase * 0.70f)) * FlailAlpha;
        }
        else if (FCString::Stristr(BoneBuf, TEXT("forearm")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("lowerarm")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("elbow")) != nullptr)
        {
            // Lively protective elbow bend/extend during Euphoria arm windmilling.
            BaseStiffness = 22.0f;
            BaseDamping = 3.6f;
            BaseForceLimit = 320.0f;
            TargetPitch = (30.0f + 32.0f * (FMath::Sin(PhaseBase * 1.08f + SidePhase + 0.8f) + OrganicWave)) * FlailAlpha;
        }
        else if (FCString::Stristr(BoneBuf, TEXT("upperarm")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("shoulder")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("clavicle")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("arm")) != nullptr)
        {
            // Expressive out-of-phase Euphoria panic arm windmilling & ground-reaching.
            BaseStiffness = 42.0f;
            BaseDamping = 4.5f;
            BaseForceLimit = 620.0f;
            TargetPitch = (36.0f + 56.0f * (FMath::Sin(PhaseBase + SidePhase) + OrganicWave)) * FlailAlpha;
            TargetRoll = (SideSign * (32.0f + 38.0f * FMath::Cos(PhaseBase * 0.92f + SidePhase))) * FlailAlpha;
            TargetYaw = (SideSign * 30.0f * FMath::Sin(PhaseBase * 0.80f + SidePhase)) * FlailAlpha;
        }
        else if (FCString::Stristr(BoneBuf, TEXT("calf")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("shin")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("lowerleg")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("knee")) != nullptr)
        {
            // Expressive airborne bicycling/step-catch knee flexion + natural relaxed bend at rest.
            BaseStiffness = 32.0f;
            BaseDamping = 4.6f;
            BaseForceLimit = 560.0f;
            const float RestBend = bRightSide ? -32.0f : -20.0f;
            const float AirBend = -54.0f - 36.0f * (FMath::Sin(PhaseBase * 1.08f + SidePhase + 0.6f) + OrganicWave * 0.85f);
            TargetPitch = FMath::Lerp(RestBend, AirBend, FlailAlpha);
        }
        else if (FCString::Stristr(BoneBuf, TEXT("thigh")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("upleg")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("upperleg")) != nullptr
            || FCString::Stristr(BoneBuf, TEXT("leg")) != nullptr)
        {
            // Pure sagittal-plane Euphoria airborne bicycling/kicking (zero Roll/Yaw adduction so legs never cross into an X).
            BaseStiffness = 38.0f;
            BaseDamping = 4.5f;
            BaseForceLimit = 640.0f;
            const float RestHipPitch = bRightSide ? 18.0f : 12.0f;
            const float AirHipPitch = 40.0f + 56.0f * (FMath::Sin(PhaseBase * 1.12f + SidePhase + 1.3f) + OrganicWave * 0.85f);
            TargetPitch = FMath::Lerp(RestHipPitch, AirHipPitch, FlailAlpha);
            TargetRoll = 0.0f;
            TargetYaw = 0.0f;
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
            Joint->SetAngularDriveParams(
                bEnableOrientationDrive ? (BaseStiffness * ToneScale) : 0.0f,
                BaseDamping * 0.45f * ToneScale,
                FMath::Max(35.0f, BaseForceLimit * ToneScale));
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
#undef DYN_ROOT_WEIGHT
