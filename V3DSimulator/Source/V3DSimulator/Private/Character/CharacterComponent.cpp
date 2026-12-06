// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file CharacterComponent.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Character/CharacterComponent.h"
#include "System/GameManagerSubSystem.h"
#include "Gravity/GravityFieldTypes.h"
#include "Character/RagdollRecoveryMath.h"
#include "Character/SwimmingSurfaceMath.h"
#include "Character/CharacterController.h"
#include "Character/CharacterFunctionLibrary.h"
#include "Character/CharacterAnimInstance.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "System/ActorHelper.h"
#include "System/MacroLibrary.h"
#include "Components/CapsuleComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "GameFramework/SpringArmComponent.h"
#include "TimerManager.h"
#include "Engine/World.h"
#include "PhysicsEngine/BodyInstance.h"
#include "World/WaterActor.h"
#include "World/WaterQuerySubsystem.h"
#include "World/WorldEnvironmentSubsystem.h"
#include "CollisionQueryParams.h"
#include "CoreGlobals.h"
#include "Animation/PoseSnapshot.h"
#include "Engine/SkeletalMesh.h"

using FRagdollProbeLocationArray = TArray<FVector, TInlineAllocator<16>>;
using FRagdollSmallProbeLocationArray = TArray<FVector, TInlineAllocator<4>>;

namespace CharacterRagdollTuning
{
    static const FName PoseSnapshotName(TEXT("RagdollPose"));
    static const FVector MeshRecoveryRelativeLocation(0.0f, 0.0f, -90.0f);
    static const FRotator MeshRecoveryRelativeRotation(0.0f, 270.0f, 0.0f);

    constexpr float MaxBlendWeight = 1.0f;
    constexpr float GetUpSpeedThreshold = 350.0f;
    constexpr float WaterGetUpSpeedThreshold = 320.0f;
    constexpr float MinimumActiveTime = 2.0f;
    constexpr float WaterMinimumActiveTime = 1.0f;
    constexpr float LowSpeedConfirmTime = 1.0f;
    constexpr float WaterLowSpeedConfirmTime = 0.375f;
    constexpr float WaterTransformBlendDuration = 1.5f;
    constexpr float SurvivalStuckDelaySeconds = 5.0f;
    constexpr float SurvivalStuckMaxHealthDamageRatioPerSecond = 0.10f;
    constexpr float SurvivalStuckDamageTickInterval = 0.25f;
    constexpr float StuckTeleportInvalidateDistanceSq = 250.0f * 250.0f;
    constexpr float WaterStableYawBlendSpeed = 7.5f;
    constexpr float WaterSwimLockAfterRecovery = 0.35f;
    constexpr float WaterRecoveryCoreDepth = 24.0f;
    constexpr float WaterRecoveryAverageDepth = 10.0f;
    constexpr float TreatWaterAsGroundMaxDepth = 14.0f;
    constexpr float WaterReleaseHysteresisDepth = 6.0f;
    constexpr float InitialRagdollVelocityDeadZone = 1.0f;
    constexpr float PreRagdollVelocityGraceSeconds = 0.20f;
    constexpr float PreRagdollVelocityDropPreserveRatio = 0.75f;
    // Unified global physics speed ceiling (12000 cm/s).
    constexpr float MaxInitialRagdollSpeed = 12000.0f;
    constexpr float MaxInitialRagdollPlanarSpeed = 12000.0f;
    constexpr float MaxInitialRagdollUpSpeed = 8000.0f;
    constexpr float MaxInitialRagdollDownSpeed = 12000.0f;
    // Ragdoll SpringArm camera lag settings (substepped smoothing while ragdoll physics drives the hips).
    constexpr float RagdollThirdPersonCameraLagSpeed = 18.0f;
    constexpr float RagdollThirdPersonCameraMaxLagDistance = 45.0f;
    constexpr float DefaultThirdPersonCameraLagMaxTimeStep = 1.0f / 120.0f;
    constexpr float LandRecoveryGroundClearance = 6.0f;
    constexpr float LandRecoveryGroundProbeDown = 320.0f;
    constexpr int32 WaterReleaseMinCoreProbes = 2;
    // Crisp land ragdoll-to-getup handoff synchronized with the 3.0s get-up window.
    constexpr float LandRecoveryPoseHoldDuration = 0.06f;
    constexpr float LandRecoveryPoseBlendDuration = 0.42f;
    // Automatic freefall-to-ragdoll threshold (cm/s downward along gravity; ~1.38s / ~9.3m drop at 1g).
    constexpr float FallAutoRagdollSpeedThreshold = 1350.0f;
    constexpr float FallAutoRagdollConfirmTime = 0.08f;
}

namespace CharacterMovementTuning
{
    constexpr float BaseAccelerationTimeScale = 5.0f;
    constexpr float FlyingRagdollResistance = 1000000.0f;
    constexpr float GroundWaterRagdollResistance = 1200.0f;
    constexpr float FlyingMaxAcceleration = 15000.0f;
    constexpr float FlyingMaxSpeed = CharacterConstants::FlyingMaxSpeed;
    constexpr float FlyingSprintMaxSpeed = CharacterConstants::FlyingSprintMaxSpeed;
    constexpr float SwimmingLinearResistance = 4.75f;
    constexpr float SwimmingQuadraticResistanceScale = 0.006f;
    constexpr float SwimmingMinBrakingDeceleration = 80.0f;
    constexpr float SwimmingMaxBrakingDeceleration = 9000.0f;
    constexpr float SwimmingMaxAcceleration = 2200.0f;
    constexpr float SwimmingMaxSpeed = 210.0f;
    constexpr float SwimmingSprintMaxSpeed = 420.0f;
    constexpr float SwimmingInputDeadZone = 0.05f;
    constexpr float SwimmingAccelerationTimeScale = 0.58f;
    constexpr float SwimmingBrakeTimeScale = 1.35f;
    constexpr float DryAirborneWalkSpeed = 100.0f;
    constexpr float GroundWalkSpeed = 200.0f;
    constexpr float GroundSprintSpeed = 533.3f;
}

namespace CharacterWaterTuning
{
    // Native waterline constants. Entry uses a stable reference; surface movement
    // follows the evaluated head bone. They are intentionally not exposed as Blueprint
    // knobs, because desynced values can make the character walk while submerged
    // or keep the head trapped under the surface.
    constexpr float ReferenceMinHalfHeightRatio = 0.48f;
    constexpr float ReferenceMaxHalfHeightRatio = 0.98f;
    constexpr float ReferenceTopMarginRadiusRatio = 0.04f;
    constexpr float FallbackHeadOffsetHalfHeightRatio = 0.94f;
    constexpr float SwimSurfaceCaptureDepthRadiusRatio = 0.95f;
    constexpr float SwimExitPaddingRadiusRatio = 0.32f;
    // The evaluated head bone, not the capsule centre, defines the visible surface line.
    // A small positive clearance keeps the face/head above water without lifting the torso.
    constexpr float HeadSurfaceClearanceRadiusRatio = 0.36f;
    constexpr float HeadSurfaceClearanceMinCm = 11.0f;
    constexpr float SurfaceLockDepthRadiusRatio = 1.10f;
    constexpr float GroundedSwimOverrideDepthRadiusRatio = 1.25f;
    constexpr float CapsuleSwimLockSubmergedRatio = 0.50f;
    constexpr float CapsuleSwimLockHysteresisCm = 2.0f;
    constexpr float ShoreExitGroundSurfaceMarginRadiusRatio = 0.65f;
    constexpr float ShoreExitGroundSurfaceMinMarginCm = 24.0f;
    constexpr float SlopeExitSurfaceBypassMarginRadiusRatio = 0.72f;
    constexpr float SlopeExitSurfaceBypassMinMarginCm = 26.0f;
    constexpr float SlopeExitNormalZMin = 0.20f;
    constexpr float SlopeExitNormalZMax = 0.97f;
    constexpr float WalkWaterSlowStartSubmergedRatio = 0.06f;
    constexpr float WalkWaterSlowFullSubmergedRatio = 0.82f;
    constexpr float WalkWaterMinSpeedMultiplier = 0.42f;
}

static FORCEINLINE void StopMovementAndSetMode(UCharacterMovementComponent* Movement, const EMovementMode NewMode)
{
    if (!IsValid(Movement))
    {
        return;
    }

    Movement->StopMovementImmediately();
    if (Movement->MovementMode != NewMode)
    {
        Movement->SetMovementMode(NewMode);
    }
}

static FORCEINLINE void StopMovementAndDisable(UCharacterMovementComponent* Movement)
{
    if (!IsValid(Movement))
    {
        return;
    }

    Movement->StopMovementImmediately();
    Movement->DisableMovement();
}

static FVector CharacterGravityUp(const UCharacterMovementComponent* Movement)
{
    return IsValid(Movement) ? -Movement->GetGravityDirection() : FVector::UpVector;
}

static FRotator GravityUpright(const FRotator& Rotation, const UCharacterMovementComponent* Movement)
{
    return V3DGravityMath::UprightRotation(Rotation.Quaternion(), CharacterGravityUp(Movement)).Rotator();
}

static float ComputeExponentialDampingFactor(const float DampingRate, const float DeltaTime)
{
    return FMath::Exp(-FMath::Max(0.0f, DampingRate) * FMath::Max(0.0f, DeltaTime));
}

static FORCEINLINE float ComputeCapsuleWaterImmersionDepth(
    const FVector& ActorLocation,
    const float CapsuleHalfHeight,
    const float WaterLevel)
{
    // Positive depth means the water surface is above the capsule bottom.  This is
    // more stable than using the capsule origin or a one-frame overlap flag near the surface.
    return WaterLevel - (ActorLocation.Z - FMath::Max(0.0f, CapsuleHalfHeight));
}

static void GetWaterReferenceZBounds(
    const float CapsuleHalfHeight,
    const float CapsuleRadius,
    float& OutMinZ,
    float& OutMaxZ)
{
    const float SafeHalfHeight = FMath::Max(1.0f, CapsuleHalfHeight);
    const float SafeRadius = FMath::Max(1.0f, CapsuleRadius);

    // The stored reference is still BONE_HEAD-driven, but it must stay inside the
    // believable upper capsule band.  Imported rigs can report a head socket/bone
    // above the visual mesh during early pose setup, which would place the waterline
    // target far above the character and make surface correction fight animation.
    OutMinZ = FMath::Max(SafeRadius + 1.0f, SafeHalfHeight * CharacterWaterTuning::ReferenceMinHalfHeightRatio);
    const float MaxByHalfHeight = SafeHalfHeight * CharacterWaterTuning::ReferenceMaxHalfHeightRatio;
    const float MaxByTopMargin = SafeHalfHeight - SafeRadius * CharacterWaterTuning::ReferenceTopMarginRadiusRatio;
    OutMaxZ = FMath::Max(OutMinZ + 1.0f, FMath::Min(MaxByHalfHeight, MaxByTopMargin));
}

static FVector SanitizeWaterReferenceOffset(
    const FVector& CandidateOffset,
    const float CapsuleHalfHeight,
    const float CapsuleRadius,
    const bool bClampLowerBound)
{
    float MinReferenceZ = 0.0f;
    float MaxReferenceZ = 0.0f;
    GetWaterReferenceZBounds(CapsuleHalfHeight, CapsuleRadius, MinReferenceZ, MaxReferenceZ);

    FVector SanitizedOffset = CandidateOffset;
    SanitizedOffset.Z = bClampLowerBound
        ? FMath::Clamp(SanitizedOffset.Z, MinReferenceZ, MaxReferenceZ)
        : FMath::Min(SanitizedOffset.Z, MaxReferenceZ);

    // The surface test only needs a stable vertical head reference.  Clamp lateral
    // drift from animated/imported poses so water queries do not sample far in front
    // of the capsule while the player swims forward.
    const float MaxPlanarOffset = FMath::Max(1.0f, CapsuleRadius * 0.35f);
    SanitizedOffset.X = FMath::Clamp(SanitizedOffset.X, -MaxPlanarOffset, MaxPlanarOffset);
    SanitizedOffset.Y = FMath::Clamp(SanitizedOffset.Y, -MaxPlanarOffset, MaxPlanarOffset);
    return SanitizedOffset;
}

static bool TryGetSkeletalReferenceLocation(
    const USkeletalMeshComponent* SkeletalMesh,
    const FName BoneName,
    FVector& OutLocation)
{
    if (!IsValid(SkeletalMesh) || BoneName == NAME_None)
    {
        return false;
    }

    const int32 BoneIndex = SkeletalMesh->GetBoneIndex(BoneName);
    if (BoneIndex == INDEX_NONE || !SkeletalMesh->GetComponentSpaceTransforms().IsValidIndex(BoneIndex))
    {
        return false;
    }

    FTransform MeshToWorld = SkeletalMesh->GetComponentTransform();
    const USceneComponent* Parent = SkeletalMesh->GetAttachParent();
    if (Parent && SkeletalMesh->GetAttachSocketName() == NAME_None
        && !SkeletalMesh->IsUsingAbsoluteLocation()
        && !SkeletalMesh->IsUsingAbsoluteRotation()
        && !SkeletalMesh->IsUsingAbsoluteScale())
    {
        // Character movement can defer child transform updates inside its movement
        // scope. Use the capsule's current frame, including this physics step.
        MeshToWorld = SkeletalMesh->GetRelativeTransform() * Parent->GetComponentTransform();
    }
    // Read the evaluated bone by index, never a same-named camera/hat socket.
    // This includes the mesh's actual rotation, offset and scale.
    OutLocation = SkeletalMesh->GetBoneTransform(BoneIndex, MeshToWorld).GetLocation();
    return !OutLocation.ContainsNaN();
}

static FVector MakeSwimmingForwardVector(
    const FRotator& ControlRotation,
    const float SurfacePlaneAlpha, const FVector& Up)
{
    const FVector PitchedForward = ControlRotation.Vector();
    const FVector FlatForward = V3DGravityMath::PlanarForward(ControlRotation.Quaternion(), Up);
    const float SafeAlpha = FMath::Clamp(SurfacePlaneAlpha, 0.0f, 1.0f);

    // Blend into flat-yaw motion as the stable head reference approaches the surface.
    // This removes the hard direction swap that made forward+up movement pop at the waterline.
    return FMath::Lerp(PitchedForward, FlatForward, SafeAlpha).GetSafeNormal();
}

static FVector ComputeSwimmingInputDirection(
    const FVector& MoveInput,
    const FRotator& ControlRotation,
    const float SurfacePlaneAlpha, const FVector& Up)
{
    const FVector FlatRight = FVector::CrossProduct(Up, V3DGravityMath::PlanarForward(ControlRotation.Quaternion(), Up));
    const FVector Forward = MakeSwimmingForwardVector(ControlRotation, SurfacePlaneAlpha, Up);
    const FVector DesiredDirection = FlatRight * MoveInput.X + Forward * MoveInput.Y + Up * MoveInput.Z;

    return DesiredDirection.GetSafeNormal();
}

static void ApplySwimmingVelocityDamping(
    UCharacterMovementComponent* Movement,
    const FVector& MoveInput,
    const FRotator& ControlRotation,
    const float DeltaTime,
    const float SubmergedAlpha,
    const float SurfacePlaneAlpha,
    const bool bSurfaceHeld)
{
    if (!IsValid(Movement) || DeltaTime <= SMALL_NUMBER)
    {
        return;
    }

    FVector Velocity = Movement->Velocity;
    if (Velocity.IsNearlyZero())
    {
        return;
    }

    const float SafeSubmergedAlpha = FMath::Clamp(SubmergedAlpha, 0.0f, 1.0f);
    const float InputAmount = FMath::Clamp(MoveInput.Size(), 0.0f, 1.0f);

    // Keep light water drag, but do not overdamp active swimming.  The previous
    // surface fix made this run too aggressively after a ceiling latch, which
    // made normal underwater movement feel stuck.
    const float BaseDampingRate = FMath::Lerp(0.35f, 0.95f, SafeSubmergedAlpha);
    Velocity *= ComputeExponentialDampingFactor(BaseDampingRate, DeltaTime);
    const double PhysicalVelocityZ = Velocity.Z;

    const FVector InputDirection = ComputeSwimmingInputDirection(MoveInput, ControlRotation, SurfacePlaneAlpha, CharacterGravityUp(Movement));
    if (InputAmount > 0.05f && !InputDirection.IsNearlyZero())
    {
        const float AlongSpeed = FVector::DotProduct(Velocity, InputDirection);
        const FVector AlongInputVelocity = InputDirection * FMath::Max(0.0f, AlongSpeed);
        const FVector DriftVelocity = Velocity - AlongInputVelocity;

        // Sideways/backward carry-over should still fade faster than intentional swimming velocity,
        // but not so fast that diagonal underwater movement loses most of its speed.
        const float DriftDampingRate = FMath::Lerp(3.0f, 7.0f, SafeSubmergedAlpha);
        Velocity = AlongInputVelocity + DriftVelocity * ComputeExponentialDampingFactor(DriftDampingRate, DeltaTime);
    }
    else
    {
        // Releasing input should still slow down, while preserving enough water inertia
        // that the swimmer does not feel like they are dragging through glue.
        const float NoInputDampingRate = FMath::Lerp(0.9f, 1.8f, SafeSubmergedAlpha);
        Velocity *= ComputeExponentialDampingFactor(NoInputDampingRate, DeltaTime);
    }

    if (Velocity.SizeSquared() < FMath::Square(8.0f))
    {
        Velocity = FVector::ZeroVector;
    }

    // Surface locomotion is planar. Its directional/no-input braking must not
    // classify external vertical motion as unwanted drift or snap it to zero.
    // Ordinary water drag and movement physics still apply to that motion.
    if (bSurfaceHeld) Velocity.Z = PhysicalVelocityZ;

    Movement->Velocity = Velocity;
}

static FString GetCharacterNormalizedBoneName(const FName BoneName)
{
    FString BoneString = BoneName.ToString().ToLower();
    BoneString.ReplaceInline(TEXT("_"), TEXT(""));
    BoneString.ReplaceInline(TEXT("-"), TEXT(""));
    BoneString.ReplaceInline(TEXT("."), TEXT(""));
    BoneString.ReplaceInline(TEXT(" "), TEXT(""));
    BoneString.ReplaceInline(TEXT(":"), TEXT(""));
    return BoneString;
}

static bool CharacterBoneStringContainsAny(const FString& BoneString, const TCHAR* const* Tokens, const int32 TokenCount)
{
    for (int32 TokenIndex = 0; TokenIndex < TokenCount; ++TokenIndex)
    {
        if (BoneString.Contains(Tokens[TokenIndex]))
        {
            return true;
        }
    }
    return false;
}

static bool IsRagdollCosmeticOrHelperBoneName(const FString& BoneString)
{
    static const TCHAR* IgnoredTokens[] = {
        TEXT("hair"),
        TEXT("cloth"),
        TEXT("skirt"),
        TEXT("cape"),
        TEXT("ponytail"),
        TEXT("accessory"),
        TEXT("jiggle"),
        TEXT("breast"),
        TEXT("twist"),
        TEXT("ik"),
        TEXT("weapon")
    };

    return CharacterBoneStringContainsAny(BoneString, IgnoredTokens, UE_ARRAY_COUNT(IgnoredTokens));
}

static bool IsRagdollLimbBoneName(const FString& BoneString)
{
    static const TCHAR* LimbTokens[] = {
        TEXT("clavicle"),
        TEXT("shoulder"),
        TEXT("upperarm"),
        TEXT("lowerarm"),
        TEXT("forearm"),
        TEXT("arm"),
        TEXT("elbow"),
        TEXT("hand"),
        TEXT("wrist"),
        TEXT("palm"),
        TEXT("finger"),
        TEXT("thumb"),
        TEXT("index"),
        TEXT("middle"),
        TEXT("ring"),
        TEXT("pinky"),
        TEXT("upperleg"),
        TEXT("lowerleg"),
        TEXT("thigh"),
        TEXT("calf"),
        TEXT("shin"),
        TEXT("knee"),
        TEXT("ankle"),
        TEXT("leg"),
        TEXT("foot"),
        TEXT("toe"),
        TEXT("ball")
    };

    return CharacterBoneStringContainsAny(BoneString, LimbTokens, UE_ARRAY_COUNT(LimbTokens));
}

static bool IsRagdollReleaseIgnoredBone(const FName BoneName)
{
    const FString BoneString = GetCharacterNormalizedBoneName(BoneName);
    return IsRagdollCosmeticOrHelperBoneName(BoneString) || IsRagdollLimbBoneName(BoneString);
}

static bool IsRagdollWaterProbeBone(const FName BoneName)
{
    return !IsRagdollCosmeticOrHelperBoneName(GetCharacterNormalizedBoneName(BoneName));
}

static bool IsRagdollPrimaryReleaseBone(const FName BoneName)
{
    const FString BoneString = GetCharacterNormalizedBoneName(BoneName);
    return BoneString == TEXT("root")
        || BoneString.Contains(TEXT("hips"))
        || BoneString.Contains(TEXT("pelvis"));
}

static bool IsRagdollCoreReleaseBone(const FName BoneName)
{
    if (IsRagdollReleaseIgnoredBone(BoneName))
    {
        return false;
    }

    const FString BoneString = GetCharacterNormalizedBoneName(BoneName);
    return IsRagdollPrimaryReleaseBone(BoneName)
        || BoneString.Contains(TEXT("spine"))
        || BoneString.Contains(TEXT("chest"))
        || BoneString.Contains(TEXT("torso"))
        || BoneString.Contains(TEXT("abdomen"))
        || BoneString.Contains(TEXT("neck"))
        || BoneString.Contains(TEXT("head"));
}


static FVector ClampInitialRagdollVelocityForActivation(const FVector& Velocity, const FVector& Up)
{
    if (Velocity.ContainsNaN())
    {
        return FVector::ZeroVector;
    }

    // The ragdoll inherits only the previous character movement velocity.
    // Do not multiply it or reconstruct impact velocity here; extra energy makes
    // the body launch and causes visible stepping on the spring-arm target.
    const FVector Planar = FVector::VectorPlaneProject(Velocity, Up).GetClampedToMaxSize(CharacterRagdollTuning::MaxInitialRagdollPlanarSpeed);
    const double Vertical = FMath::Clamp(FVector::DotProduct(Velocity, Up),
        -static_cast<double>(CharacterRagdollTuning::MaxInitialRagdollDownSpeed),
        static_cast<double>(CharacterRagdollTuning::MaxInitialRagdollUpSpeed));
    const FVector Result = Planar + Up * Vertical;

    return Result.GetClampedToMaxSize(CharacterRagdollTuning::MaxInitialRagdollSpeed);
}

static FORCEINLINE bool IsUsefulInitialRagdollVelocity(const FVector& Candidate)
{
    return !Candidate.ContainsNaN()
        && Candidate.SizeSquared() > FMath::Square(CharacterRagdollTuning::InitialRagdollVelocityDeadZone);
}

static FORCEINLINE void ConsiderInitialRagdollVelocity(FVector& BestVelocity, const FVector& Candidate, const FVector& Up)
{
    if (!IsUsefulInitialRagdollVelocity(Candidate))
    {
        return;
    }

    const FVector SafeCandidate = ClampInitialRagdollVelocityForActivation(Candidate, Up);
    if (SafeCandidate.SizeSquared() > BestVelocity.SizeSquared())
    {
        BestVelocity = SafeCandidate;
    }
}

static FORCEINLINE bool ShouldPreserveCachedPreRagdollVelocity(const FVector& CachedVelocity, const float CachedAge, const FVector& NewVelocity)
{
    if (CachedAge > CharacterRagdollTuning::PreRagdollVelocityGraceSeconds || !IsUsefulInitialRagdollVelocity(CachedVelocity))
    {
        return false;
    }

    // A collision or movement-mode transition can reduce CharacterMovement velocity
    // before SetRagdollActive() runs in the same frame.  Keep the last full-speed
    // gameplay velocity briefly instead of replacing it with that already-damped value.
    const float PreserveRatio = CharacterRagdollTuning::PreRagdollVelocityDropPreserveRatio;
    return NewVelocity.SizeSquared() < CachedVelocity.SizeSquared() * PreserveRatio * PreserveRatio;
}

static bool IsRagdollBodySimulatingForRelease(USkeletalMeshComponent* SkeletalMesh, const FName BoneName)
{
    if (!IsValid(SkeletalMesh) || BoneName == NAME_None)
    {
        return false;
    }

    const FBodyInstance* BodyInstance = SkeletalMesh->GetBodyInstance(BoneName);
    return BodyInstance != nullptr && BodyInstance->IsInstanceSimulatingPhysics();
}

static bool AddRagdollProbeLocation(
    const USkeletalMeshComponent* SkeletalMesh,
    const FName BoneName,
    FRagdollProbeLocationArray& OutLocations,
    const bool bRequireSimulatingBody)
{
    if (!IsValid(SkeletalMesh) || BoneName == NAME_None || SkeletalMesh->GetBoneIndex(BoneName) == INDEX_NONE)
    {
        return false;
    }

    const FBodyInstance* BodyInstance = SkeletalMesh->GetBodyInstance(BoneName);
    if (!BodyInstance || (bRequireSimulatingBody && !BodyInstance->IsInstanceSimulatingPhysics()))
    {
        return false;
    }

    const FVector Location = SkeletalMesh->GetBoneLocation(BoneName);
    if (Location.ContainsNaN())
    {
        return false;
    }

    OutLocations.Add(Location);
    return true;
}

static void GatherRagdollProbeLocations(
    const USkeletalMeshComponent* SkeletalMesh,
    FRagdollProbeLocationArray& OutLocations,
    const bool bPreferSimulatingBodies,
    const bool bCoreOnly)
{
    OutLocations.Reset();
    if (!IsValid(SkeletalMesh))
    {
        return;
    }

    // Probe actual PhysicsAsset bodies instead of a hard-coded humanoid bone list. This keeps
    // ragdoll/water release compatible with imported skeleton naming while ignoring bones that
    // have no physical body at all (fingers, helper chains, most accessories, etc.).
    OutLocations.Reserve(bCoreOnly ? 8 : 16);
    auto GatherPhysicsBodies = [&](const bool bRequireSimulatingBody)
    {
        const int32 BoneCount = SkeletalMesh->GetNumBones();
        for (int32 BoneIndex = 0; BoneIndex < BoneCount; ++BoneIndex)
        {
            const FName BoneName = SkeletalMesh->GetBoneName(BoneIndex);
            if (UCharacterFunctionLibrary::IsSecondaryPhysicsBone(*SkeletalMesh, BoneName)) continue;
            if (bCoreOnly)
            {
                if (!IsRagdollCoreReleaseBone(BoneName))
                {
                    continue;
                }
            }
            else if (!IsRagdollWaterProbeBone(BoneName))
            {
                continue;
            }

            AddRagdollProbeLocation(SkeletalMesh, BoneName, OutLocations, bRequireSimulatingBody);
        }
    };

    if (bPreferSimulatingBodies)
    {
        GatherPhysicsBodies(true);
    }

    if (OutLocations.Num() == 0)
    {
        // Physics can already be disabled during a recovery refresh. BodyInstance still exists,
        // so use its associated current bone pose without requiring active simulation.
        GatherPhysicsBodies(false);
    }

    if (OutLocations.Num() == 0)
    {
        const FVector ComponentLocation = SkeletalMesh->GetComponentLocation();
        if (!ComponentLocation.ContainsNaN())
        {
            OutLocations.Add(ComponentLocation);
        }
    }
}

template <typename AllocatorType>
static bool ProbeRagdollWaterLevelFromLocations(const UObject* WorldContext, const TArray<FVector, AllocatorType>& ProbeLocations, float& InOutWaterLevel)
{
    UWaterQuerySubsystem* WaterQuery = UWaterQuerySubsystem::Get(WorldContext);
    if (!WaterQuery)
    {
        return false;
    }

    bool bFoundWater = false;
    float DetectedLevel = InOutWaterLevel;

    for (const FVector& WorldLocation : ProbeLocations)
    {
        FWaterQueryResult QueryResult;
        if (WaterQuery->QueryWaterAtLocation(
            WorldLocation,
            EWaterQueryMode::Strict,
            EWaterQueryPurpose::Interaction,
            QueryResult))
        {
            DetectedLevel = bFoundWater ? FMath::Max(DetectedLevel, QueryResult.SurfaceZ) : QueryResult.SurfaceZ;
            bFoundWater = true;
        }
    }

    if (bFoundWater)
    {
        InOutWaterLevel = DetectedLevel;
    }
    return bFoundWater;
}

template <typename AllocatorType>
static void UpdateRagdollProbeReferenceState(const TArray<FVector, AllocatorType>& ProbeLocations, FCharacterRagdollEnvironmentState& State)
{
    State.RagdollProbeLocationCount = ProbeLocations.Num();
    if (ProbeLocations.Num() == 0)
    {
        State.RagdollReferenceLocation = FVector::ZeroVector;
        State.RagdollLowestLocation = FVector::ZeroVector;
        State.RagdollHighestLocation = FVector::ZeroVector;
        return;
    }

    FVector Sum = FVector::ZeroVector;
    FVector Lowest = ProbeLocations[0];
    FVector Highest = ProbeLocations[0];
    for (const FVector& Location : ProbeLocations)
    {
        Sum += Location;
        if (Location.Z < Lowest.Z)
        {
            Lowest = Location;
        }
        if (Location.Z > Highest.Z)
        {
            Highest = Location;
        }
    }

    State.RagdollReferenceLocation = Sum / static_cast<float>(ProbeLocations.Num());
    State.RagdollLowestLocation = Lowest;
    State.RagdollHighestLocation = Highest;
}

struct FRagdollSubmersionMetrics
{
    float MaxDepth = 0.0f;
    float AverageDepth = 0.0f;
    int32 SubmergedCount = 0;
};

template <typename AllocatorType>
static FRagdollSubmersionMetrics ComputeRagdollSubmersionMetrics(const TArray<FVector, AllocatorType>& ProbeLocations, const float WaterLevel)
{
    FRagdollSubmersionMetrics Metrics;
    float SumDepth = 0.0f;

    for (const FVector& Location : ProbeLocations)
    {
        const float Depth = WaterLevel - Location.Z;
        if (Depth <= 0.0f)
        {
            continue;
        }

        Metrics.MaxDepth = FMath::Max(Metrics.MaxDepth, Depth);
        SumDepth += Depth;
        ++Metrics.SubmergedCount;
    }

    if (Metrics.SubmergedCount > 0)
    {
        Metrics.AverageDepth = SumDepth / static_cast<float>(Metrics.SubmergedCount);
    }

    return Metrics;
}

static FORCEINLINE float GetRagdollGroundTraceDistance(const float TraceDistance, const float CapsuleRadius)
{
    return FMath::Max(TraceDistance, FMath::Max(45.0f, CapsuleRadius * 0.75f + 24.0f));
}

static FORCEINLINE float GetRaisedGroundTraceStartLift(const float CapsuleRadius)
{
    // Start ground probes above the sampled point instead of exactly at it.
    // This prevents thin platforms from being skipped when the capsule or ragdoll
    // body moves slightly through the floor before the next water/ground update.
    return FMath::Max(24.0f, CapsuleRadius * 0.45f + 8.0f);
}

static FORCEINLINE FVector GetRagdollGroundTraceStart(const FVector& WorldLocation, const float CapsuleRadius, const FVector& Up)
{
    return WorldLocation + Up * GetRaisedGroundTraceStartLift(CapsuleRadius);
}

static FORCEINLINE FVector GetRagdollGroundTraceEnd(const FVector& WorldLocation, const float TraceDistance, const FVector& Up)
{
    return WorldLocation - Up * FMath::Max(1.0f, TraceDistance);
}

static FORCEINLINE bool IsRagdollWalkableGroundHit(const FHitResult& Hit, const UCharacterMovementComponent* Movement)
{
    const float WalkableZ = IsValid(Movement) ? Movement->GetWalkableFloorZ() : 0.55f;
    return Hit.bBlockingHit && FVector::DotProduct(Hit.ImpactNormal, CharacterGravityUp(Movement)) >= FMath::Max(0.35f, WalkableZ - 0.05f);
}

static bool IsIgnoredWaterTraceHit(const FHitResult& Hit)
{
    // Water is a state trigger, not walkable support. Skip it while searching for
    // dry collision that can block water entry or finish ragdoll recovery on land.
    return Cast<AWaterActor>(Hit.GetActor()) != nullptr;
}

static void AddCharacterSelfIgnore(
    FCollisionQueryParams& QueryParams,
    const ACharacterController* Character,
    const USkeletalMeshComponent* MeshComponent)
{
    if (!IsValid(Character))
    {
        return;
    }

    QueryParams.AddIgnoredActor(Character);
    if (const UCapsuleComponent* Capsule = Character->GetCapsuleComponent())
    {
        QueryParams.AddIgnoredComponent(Capsule);
    }
    if (IsValid(MeshComponent))
    {
        QueryParams.AddIgnoredComponent(MeshComponent);
    }
}

static bool TraceWalkableGroundByChannel(
    UWorld* World,
    const FVector& Start,
    const FVector& End,
    const UCharacterMovementComponent* Movement,
    const FCollisionQueryParams& QueryParams,
    FHitResult* OutHitResult = nullptr)
{
    if (!World)
    {
        return false;
    }

    TArray<FHitResult> Hits;
    if (!World->LineTraceMultiByChannel(Hits, Start, End, ECC_Visibility, QueryParams))
    {
        return false;
    }

    for (const FHitResult& Hit : Hits)
    {
        if (IsIgnoredWaterTraceHit(Hit) || !IsRagdollWalkableGroundHit(Hit, Movement))
        {
            continue;
        }

        if (OutHitResult)
        {
            *OutHitResult = Hit;
        }
        return true;
    }

    return false;
}

UCharacterComponent::UCharacterComponent()
{
    PrimaryComponentTick.bCanEverTick = false; // This component is updated explicitly by the controller.
}



void UCharacterComponent::FRagdollPostPhysicsTickFunction::ExecuteTick(
    float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent)
{
    if (UCharacterComponent* Comp = Target.Get())
    {
        if (IsValid(Comp) && !Comp->IsBeingDestroyed())
        {
            Comp->SyncRagdollCameraAnchorPostPhysics(DeltaTime);
        }
    }
}

void UCharacterComponent::SyncRagdollCameraAnchorPostPhysics(const float DeltaTime)
{
    if (!bIsRagdoll || !IsValid(OwnerCharacter) || !IsValid(MeshComp))
    {
        return;
    }

    const FVector TargetLocation = GetRagdollRecoveryActorLocationFromHips(
        UCharacterFunctionLibrary::GetBoneLocation(*MeshComp, BONE_HIPS));
    if (TargetLocation.ContainsNaN())
    {
        return;
    }

    const float SafeDt = FMath::IsFinite(DeltaTime) ? FMath::Clamp(DeltaTime, 0.0f, 0.05f) : 0.0f;
    // Smoothly blend the camera anchor over the first 0.30s of ragdoll entry with no hard cutoff,
    // then lock 1:1 to the post-physics hips so SpringArm (TG_PostUpdateWork) has zero phase stutter.
    FVector NextLocation = TargetLocation;
    if (RagdollActiveTime < 0.30f && SafeDt > 0.0f)
    {
        const FVector InterpLoc = FMath::VInterpTo(OwnerCharacter->GetActorLocation(), TargetLocation, SafeDt, 14.0f);
        const float LockAlpha = FMath::SmoothStep(0.18f, 0.30f, RagdollActiveTime);
        NextLocation = FMath::Lerp(InterpLoc, TargetLocation, LockAlpha);
    }
    OwnerCharacter->SetActorLocation(NextLocation, false, nullptr, ETeleportType::TeleportPhysics);
}

void UCharacterComponent::BeginPlay()
{
    Super::BeginPlay();
    if (UWorld* World = GetWorld(); World && World->PersistentLevel)
    {
        RagdollPostPhysicsTick.Target = this;
        RagdollPostPhysicsTick.bCanEverTick = true;
        RagdollPostPhysicsTick.bStartWithTickEnabled = false;
        RagdollPostPhysicsTick.TickGroup = TG_PostPhysics;
        RagdollPostPhysicsTick.RegisterTickFunction(World->PersistentLevel);
    }

    OwnerCharacter = Cast<ACharacterController>(GetOwner());
    if (IsValid(OwnerCharacter))
    {
        Movement = OwnerCharacter->GetCharacterMovement();
        UCapsuleComponent* Capsule = OwnerCharacter->GetCapsuleComponent();
        if (Capsule)
        {
            HalfHeight = Capsule->GetScaledCapsuleHalfHeight();
            Radius = Capsule->GetScaledCapsuleRadius();
        }
        MeshComp = OwnerCharacter->GetMesh();
        SpringArm = OwnerCharacter->GetSpringArm();
        InitializeCrouchSettings();

        // Do not sample BONE_HEAD directly from Component BeginPlay. The owner schedules a
        // deferred sample for whichever mesh is actually committed; starting a runtime glTF
        // load invalidates that request and load completion schedules a fresh one.
    }
}

void UCharacterComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    if (RagdollPostPhysicsTick.IsTickFunctionRegistered())
    {
        RagdollPostPhysicsTick.UnRegisterTickFunction();
    }
    RagdollPostPhysicsTick.Target.Reset();
    // Weak UObject delegates only prevent access after destruction/GC. EndPlay
    // happens earlier, while the object can still look valid to queued callbacks.
    // Cancel owned timers and invalidate the async trace generation first.
    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(RagdollCheckTimerHandle);
        World->GetTimerManager().ClearTimer(WaterReferenceRefreshTimerHandle);
    }
    ++RagdollReleaseGroundTraceRequestId;
    bRagdollReleaseGroundTraceInFlight = false;
    PendingRagdollReleaseGroundTraceCount = 0;
    bWaterReferenceMeshLoadComplete = false;
    OwnerCharacter = nullptr;
    MeshComp = nullptr;
    Movement = nullptr;
    SpringArm = nullptr;
    Super::EndPlay(EndPlayReason);
}

void UCharacterComponent::InitializeCrouchSettings()
{
    if (!IsValid(OwnerCharacter))
    {
        return;
    }

    UCapsuleComponent* Capsule = OwnerCharacter->GetCapsuleComponent();
    MeshComp = OwnerCharacter->GetMesh();
    Movement = OwnerCharacter->GetCharacterMovement();

    if (Capsule)
    {
        StandingCapsuleHalfHeight = Capsule->GetUnscaledCapsuleHalfHeight();
        StandingCapsuleRadius = Capsule->GetUnscaledCapsuleRadius();
        HalfHeight = Capsule->GetScaledCapsuleHalfHeight();
        Radius = Capsule->GetScaledCapsuleRadius();
    }

    if (IsValid(Movement))
    {
        Movement->GetNavAgentPropertiesRef().bCanCrouch = true;
        Movement->GetNavAgentPropertiesRef().bCanSwim = true;
        const float SafeStandingHalfHeight = FMath::Max(StandingCapsuleRadius + 2.0f, StandingCapsuleHalfHeight);
        const float DefaultCrouchedHalfHeight = FMath::Max(StandingCapsuleRadius + 2.0f, SafeStandingHalfHeight * 0.58f);
        const float CurrentCrouchedHalfHeight = Movement->GetCrouchedHalfHeight();
        if (CurrentCrouchedHalfHeight <= StandingCapsuleRadius
            || CurrentCrouchedHalfHeight >= SafeStandingHalfHeight - 1.0f)
        {
            Movement->SetCrouchedHalfHeight(DefaultCrouchedHalfHeight);
        }
    }
}

void UCharacterComponent::ApplyCrouchState(bool bShouldCrouch)
{
    if (!IsValid(OwnerCharacter) || !IsValid(Movement))
    {
        return;
    }

    // Crouch/UnCrouch queue intent; the movement component commits the capsule,
    // bIsCrouched and mesh offset together after checking available headroom.
    // Never restore a cached transform here: the request may still be pending,
    // or standing up may be blocked. Repeated writes also teleport hair bodies.
    // Always clear intent on release, even if a queued crouch has not run yet.
    if (bShouldCrouch)
    {
        OwnerCharacter->Crouch(false);
    }
    else
    {
        OwnerCharacter->UnCrouch(false);
    }
}

void UCharacterComponent::InvalidateWaterReferenceForPendingMeshLoad()
{
    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(WaterReferenceRefreshTimerHandle);
    }
    WaterReferenceOffsetFromCapsule = FVector::ZeroVector;
    WaterOffset = 0.0f;
    bHasWaterReferenceOffsetFromCapsule = false;
    bWaterReferenceMeshLoadComplete = false;
    bSwimmingSurfaceCeilingLocked = false;
    bSwimmingSurfaceCorrectionEnabled = false;
    SwimmingSurfaceHeadReference.Reset();
}

void UCharacterComponent::PreserveWaterReferenceDuringMeshLoad()
{
    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(WaterReferenceRefreshTimerHandle);
    }
    // Keep the previous valid capsule-relative waterline offset and surface lock intact
    // while the replacement character mesh loads so underwater detection never drops out.
    if (!bHasWaterReferenceOffsetFromCapsule)
    {
        bWaterReferenceMeshLoadComplete = false;
    }
}

void UCharacterComponent::RequestWaterReferenceRefreshForCurrentMesh(const bool bPreserveExistingDuringSwap)
{
    if (!IsValid(OwnerCharacter))
    {
        return;
    }

    MeshComp = OwnerCharacter->GetMesh();
    if (bPreserveExistingDuringSwap && bHasWaterReferenceOffsetFromCapsule)
    {
        // Sample the newly loaded mesh's head reference immediately in-place while keeping
        // the previous valid reference and swimming surface lock alive (zero underwater flicker).
        bWaterReferenceMeshLoadComplete = true;
        const FVector PrevOffset = WaterReferenceOffsetFromCapsule;
        const float PrevWaterOffset = WaterOffset;
        RefreshWaterReferenceOffsetFromHead();
        if (!bHasWaterReferenceOffsetFromCapsule)
        {
            WaterReferenceOffsetFromCapsule = PrevOffset;
            WaterOffset = PrevWaterOffset;
            bHasWaterReferenceOffsetFromCapsule = true;
        }
        return;
    }

    InvalidateWaterReferenceForPendingMeshLoad();
    bWaterReferenceMeshLoadComplete = true;

    UWorld* World = OwnerCharacter->GetWorld();
    if (!World)
    {
        RefreshWaterReferenceOffsetFromHead();
        return;
    }

    // Defer by one game tick so SetSkinnedAssetAndUpdate, physics-asset setup,
    // and the first skeletal transform refresh have all landed before BONE_HEAD
    // is converted into a stable capsule-local water reference.
    const FTimerDelegate RefreshDelegate = FTimerDelegate::CreateUObject(
        this,
        &UCharacterComponent::RefreshWaterReferenceOffsetFromHead);
    WaterReferenceRefreshTimerHandle = World->GetTimerManager().SetTimerForNextTick(RefreshDelegate);
}

void UCharacterComponent::RefreshWaterReferenceOffsetFromHead()
{
    if (!IsValid(OwnerCharacter) || !bWaterReferenceMeshLoadComplete)
    {
        return;
    }

    UCapsuleComponent* Capsule = OwnerCharacter->GetCapsuleComponent();
    MeshComp = OwnerCharacter->GetMesh();
    if (!Capsule)
    {
        return;
    }

    HalfHeight = Capsule->GetScaledCapsuleHalfHeight();
    Radius = Capsule->GetScaledCapsuleRadius();
    WaterReferenceOffsetFromCapsule = FVector::ZeroVector;
    WaterOffset = 0.0f;
    bHasWaterReferenceOffsetFromCapsule = false;

    // This function is reached only after the owner has declared the currently installed
    // mesh stable for sampling. If the mesh is unavailable, leave the reference pending
    // instead of committing a capsule fallback against an incomplete asset swap.
    if (!IsValid(MeshComp) || !IsValid(MeshComp->GetSkinnedAsset()))
    {
        return;
    }

    if (MeshComp->IsRegistered())
    {
        // Make sure the loaded mesh has current component/bone transforms before
        // converting BONE_HEAD into a stable capsule-local offset.
        MeshComp->UpdateComponentToWorld();
        MeshComp->RefreshBoneTransforms();
        MeshComp->HandleExistingParallelEvaluationTask(true, true);
    }

    // BONE_HEAD is the only skeletal surface reference. Do not use the neck as
    // a fallback here, because it makes the surface target sit below the face and
    // causes every waterline clamp to look too low.
    const float MinimumSkeletalReferenceZ = FMath::Max(1.0f, Radius * 0.25f);

    FVector HeadReferenceLocation = FVector::ZeroVector;
    if (TryGetHeadWaterReferenceLocation(HeadReferenceLocation))
    {
        const FVector CandidateOffset = Capsule->GetComponentTransform().InverseTransformPositionNoScale(HeadReferenceLocation);
        if (!CandidateOffset.ContainsNaN() && CandidateOffset.Z >= MinimumSkeletalReferenceZ)
        {
            // Keep the BONE_HEAD source, but clamp impossible capsule-local height.
            // This prevents the cached surface reference from sitting well above
            // the visible character while still preserving valid low head bones.
            WaterReferenceOffsetFromCapsule = SanitizeWaterReferenceOffset(CandidateOffset, HalfHeight, Radius, false);
            WaterOffset = FMath::Max(1.0f, WaterReferenceOffsetFromCapsule.Z);
            bHasWaterReferenceOffsetFromCapsule = true;
        }
    }

    if (!bHasWaterReferenceOffsetFromCapsule)
    {
        // A stable non-humanoid or incomplete rig still gets a deterministic upper-capsule
        // reference. Any later runtime mesh load invalidates this cached value before swapping.
        FVector FallbackOffset(0.0f, 0.0f, FMath::Max(1.0f, HalfHeight * CharacterWaterTuning::FallbackHeadOffsetHalfHeightRatio));
        WaterReferenceOffsetFromCapsule = SanitizeWaterReferenceOffset(FallbackOffset, HalfHeight, Radius, true);
        WaterOffset = FMath::Max(1.0f, WaterReferenceOffsetFromCapsule.Z);
        bHasWaterReferenceOffsetFromCapsule = true;
    }
}

void UCharacterComponent::UpdateComponent(float DeltaTime, const FVector &MoveInput, const int32 CharacterState, const float WaterLevel)
{
    bSwimmingSurfaceCorrectionEnabled = false;
    if (!IsValid(OwnerCharacter) || !IsValid(Movement) || !IsValid(MeshComp)
        || !FMath::IsFinite(DeltaTime) || DeltaTime <= 0.0f)
        return;

    if (bStreamingMovementSuspended)
    {
        // Keep the gate's disabled movement state and discard artificial speed changes.
        SetStreamingMovementSuspended(true);
        return;
    }

    const FVector CurrentVelocity = OwnerCharacter->GetVelocity();
    const FRotator ControlRot = OwnerCharacter->GetControlRotation();
    const bool bInWaterState = UCharacterFunctionLibrary::IsStateActive(CharacterState, STATE_WATER);

    if (RagdollRecoverySwimLockTime > 0.0f)
    {
        RagdollRecoverySwimLockTime = FMath::Max(0.0f, RagdollRecoverySwimLockTime - DeltaTime);
    }
    else if (!IsRagdollLikeState())
    {
        bRagdollRecoveryWantsSwimming = false;
    }

    if (RagdollImpactDamageCooldown > 0.0f)
    {
        RagdollImpactDamageCooldown = FMath::Max(0.0f, RagdollImpactDamageCooldown - DeltaTime);
    }

    const bool bRagdollLikeState = IsRagdollLikeState();
    if (!bRagdollLikeState)
    {
        bHasPrevRagdollVelocity = false;
        UpdateRagdollVelocityHistory(DeltaTime, CurrentVelocity);
        ImpactVelocity = CalculateImpactVelocity(CurrentVelocity);
        if (!bStreamingMovementSuspended && !bInvincible && ImpactVelocity.Size() > RagdollResistance)
        {
            ApplySurvivalImpactDamageIfNeeded(ImpactVelocity.Size());
        }
    }
    else
    {
        // Active ragdoll uses the actor as a location-only camera/control anchor.
        // Measure live physics velocity from the ragdoll skeleton for HUD readouts and survival impact damage,
        // while keeping PrevVelocity isolated from non-ragdoll velocity inheritance.
        PrevVelocity = CurrentVelocity;
        const FVector RagdollVelocity = GetEffectiveVelocity();
        if (bIsRagdoll && !bGettingUp)
        {
            if (bHasPrevRagdollVelocity)
            {
                ImpactVelocity = RagdollVelocity - PrevRagdollVelocity;
                if (!bStreamingMovementSuspended && !bInvincible && ImpactVelocity.Size() > RagdollResistance)
                {
                    ApplySurvivalImpactDamageIfNeeded(ImpactVelocity.Size());
                }
            }
            else
            {
                ImpactVelocity = FVector::ZeroVector;
            }
            PrevRagdollVelocity = RagdollVelocity;
            bHasPrevRagdollVelocity = true;
        }
        else
        {
            PrevRagdollVelocity = RagdollVelocity;
            bHasPrevRagdollVelocity = false;
            ImpactVelocity = FVector::ZeroVector;
        }
    }

    float EffectiveWaterLevel = WaterLevel;
    const bool bRagdollBodyDetectedInWater = bRagdollLikeState && RefreshRagdollWaterDetection(&EffectiveWaterLevel);
    const bool bOwnerInsideStrictWaterColumn = AWaterActor::FindWaterLevelAtLocationStrict(this, OwnerCharacter->GetActorLocation(), EffectiveWaterLevel)
        || AWaterActor::FindWaterLevelAtLocationStrict(this, OwnerCharacter->GetBottomLocation(), EffectiveWaterLevel);
    const bool bDirectWaterStateAccepted = bRagdollLikeState
        || (bInWaterState
            && bOwnerInsideStrictWaterColumn
            && ShouldUseDirectWaterState(EffectiveWaterLevel, Movement->MovementMode == MOVE_Swimming));
    const bool bEffectiveInWaterState = bRagdollLikeState ? bRagdollBodyDetectedInWater : (bInWaterState && bDirectWaterStateAccepted);
    bool bSwimRecoveryLocked = RagdollRecoverySwimLockTime > 0.0f && (bRagdollInWater || bRagdollRecoveryWantsSwimming);

    if (bSwimRecoveryLocked && !bEffectiveInWaterState)
    {
        RagdollRecoverySwimLockTime = 0.0f;
        bSwimRecoveryLocked = false;
    }

    // The short post-recovery swim lock is only an animation bridge. It must not
    // keep normal player control in the heavy ragdoll/swim recovery branch, because
    // that made movement feel sluggish and could immediately cancel an explicit Fly input.
    const bool bActiveRagdollOrRecoverySwimLock = bSwimRecoveryLocked && bRagdollLikeState;

    if (bRagdollLikeState)
    {
        bSwimmingSurfaceCeilingLocked = false;
        SwimmingSurfaceHeadReference.Reset();
        if (bEffectiveInWaterState || bActiveRagdollOrRecoverySwimLock)
        {
            bRagdollInWater = true;
            if (!bIsRagdoll && (bGettingUp || RagdollWeight > 0.0f))
            {
                bRagdollRecoveryWantsSwimming = true;
            }

            StopMovementAndSetMode(Movement, MOVE_Swimming);
        }
        else
        {
            // Current frame probes say the ragdoll/recovery is dry. Clear the sticky water flags
            // before the animation instance reads them so a character that came out of water does
            // not stay in the swimming state during land get-up.
            ClearRagdollWaterIntent();
            if (Movement->MovementMode == MOVE_Swimming)
            {
                StopMovementAndDisable(Movement);
            }
        }

        // Ragdoll/get-up owns actor, capsule and mesh transforms until recovery finishes.
        // Do not fall through to normal movement/crouch code, which can overwrite the mesh
        // relative transform and make the AnimBP appear to snap out of the saved pose.
        UpdateRagdoll(DeltaTime, OwnerCharacter, MeshComp);
        UpdateDynamicCameraLag(DeltaTime);
        return;
    }

    bRagdollInWater = bEffectiveInWaterState;
    if (!bRagdollInWater)
    {
        ClearRagdollWaterIntent();
    }

    // 1. Cache ground and base movement states once for this frame.
    FHitResult HitResult;
    const bool bIsOnGround = Movement->IsMovingOnGround();
    const bool bIsContactGround = TraceCharacterWalkableGroundFromAbove(HitResult);
    const bool bIsGrounded = bIsOnGround || bIsContactGround;
    const bool bIsFalling = Movement->IsFalling();
    const bool bIsCrouch = UCharacterFunctionLibrary::IsStateActive(CharacterState, STATE_CROUCH);
    const FVector GroundNormal = bIsContactGround ? HitResult.ImpactNormal : CharacterGravityUp(Movement.Get());

    const ACharacterController* CharCtrl = Cast<ACharacterController>(OwnerCharacter);
    const bool bGazeLocked = IsValid(CharCtrl) && CharCtrl->IsGazeLocked();
    Movement->bUseControllerDesiredRotation = false;
    if (bGazeLocked)
    {
        // In Aim / First-Person gaze-locked mode, keep facing the aim/view direction while
        // strafing left, right, backward, or forward (works under arbitrary gravity fields too).
        Movement->bOrientRotationToMovement = false;
        const FVector GravUp = CharacterGravityUp(Movement.Get());
        const FQuat TargetQuat = V3DGravityMath::UprightRotation(ControlRot.Quaternion(), GravUp);
        if (!TargetQuat.ContainsNaN())
        {
            const FQuat CurrentQuat = OwnerCharacter->GetActorQuat();
            const float SafeDt = FMath::Clamp(DeltaTime, 0.0f, 0.1f);
            const FQuat SmoothQuat = (SafeDt > KINDA_SMALL_NUMBER)
                ? FMath::QInterpTo(CurrentQuat, TargetQuat, SafeDt, 16.0f)
                : TargetQuat;
            if (!SmoothQuat.ContainsNaN())
            {
                OwnerCharacter->SetActorRotation(SmoothQuat);
            }
        }
    }
    else
    {
        // Free-look movement: rotate character toward the actual movement direction.
        Movement->bOrientRotationToMovement = (MoveInput.X != 0.0f || MoveInput.Y != 0.0f) && !bIsFalling;
    }

    const float BaseTime = DeltaTime * CharacterMovementTuning::BaseAccelerationTimeScale;

    // 2. Flying mode.
    if (Movement->IsFlying())
    {
        ApplyCrouchState(false);
        bSwimmingSurfaceCeilingLocked = false;
        bSwimmingSurfaceCorrectionEnabled = false;
        SwimmingSurfaceHeadReference.Reset();

        HighSpeedFallElapsed = 0.0f;
        bHighSpeedFallRagdollPending = false;
        RagdollResistance = CharacterMovementTuning::FlyingRagdollResistance;
        CurrentSpeed.X = CalculateAcceleration(CurrentSpeed.X, MoveInput.X, BaseTime);
        CurrentSpeed.Y = CalculateAcceleration(CurrentSpeed.Y, MoveInput.Y, BaseTime);
        CurrentSpeed.Z = CalculateAcceleration(CurrentSpeed.Z, MoveInput.Z, BaseTime);

        Movement->MaxAcceleration = CharacterMovementTuning::FlyingMaxAcceleration;
        Movement->MaxFlySpeed = UCharacterFunctionLibrary::IsStateActive(CharacterState, STATE_SPRINT)
            ? CharacterMovementTuning::FlyingSprintMaxSpeed
            : CharacterMovementTuning::FlyingMaxSpeed;

        ApplyMoveRightForward(OwnerCharacter, ControlRot, CurrentSpeed);
        OwnerCharacter->AddMovementInput(CharacterGravityUp(Movement.Get()), CurrentSpeed.Z);
    }
    // 3. Swimming and ground movement modes.
    else
    {
        RagdollResistance = CharacterMovementTuning::GroundWaterRagdollResistance;
        const float DirectWaterReferenceDepth = GetDirectWaterImmersionDepth(EffectiveWaterLevel);
        const float SurfaceLimitDepth = GetSwimmingSurfaceImmersionDepth(EffectiveWaterLevel);
        const float CapsuleImmersionDepth = GetDirectWaterCapsuleImmersionDepth(EffectiveWaterLevel);
        float SwimSurfaceCaptureDepth = 0.0f;
        float SwimExitDepth = 0.0f;
        float SwimSurfaceLockDepth = 0.0f;
        GetCapsuleSwimmingDepths(SwimSurfaceCaptureDepth, SwimExitDepth, SwimSurfaceLockDepth);
        (void)SwimSurfaceCaptureDepth;
        (void)SwimExitDepth;

        const bool bUnderSurface = DirectWaterReferenceDepth > 0.0f;
        const bool bIsJumping = UCharacterFunctionLibrary::IsStateActive(CharacterState, STATE_JUMPING);
        const bool bNotLandBehaviour = !(bIsGrounded || bIsJumping || bIsFalling);
        const bool bAlreadySwimming = Movement->MovementMode == MOVE_Swimming;
        const bool bCapsuleAtLeastHalfSubmerged = IsCapsuleAtLeastHalfSubmerged(EffectiveWaterLevel);
        const float HeadSurfaceClearance = GetStableHeadEmergenceHeight();
        const float SurfaceCeilingDepth = -HeadSurfaceClearance;
        const float SwimEntryReferenceDepth = GetSwimEntryReferenceDepth();
        const float ExistingSwimCorrectionDepth = -(SwimSurfaceLockDepth + HeadSurfaceClearance);
        const float RequiredSwimDepth = bAlreadySwimming ? ExistingSwimCorrectionDepth : SwimEntryReferenceDepth;
        const float StateReferenceDepth = bAlreadySwimming ? SurfaceLimitDepth : DirectWaterReferenceDepth;
        const bool bReferenceReachedSwimLine = DirectWaterReferenceDepth >= SwimEntryReferenceDepth;
        const bool bDeepEnoughToSwim = StateReferenceDepth >= RequiredSwimDepth
            || (bAlreadySwimming && bCapsuleAtLeastHalfSubmerged);
        const bool bGroundSupportShouldStayDry = bIsGrounded
            && IsGroundSupportBlockingDirectWater(EffectiveWaterLevel, DirectWaterReferenceDepth, bAlreadySwimming);
        const float SlopeExitSurfaceBypassMargin = FMath::Max(
            CharacterWaterTuning::SlopeExitSurfaceBypassMinMarginCm,
            Radius * CharacterWaterTuning::SlopeExitSurfaceBypassMarginRadiusRatio);
        const bool bGroundedOnShoreExitSlope = bAlreadySwimming
            && bIsContactGround
            && GroundNormal.Z >= CharacterWaterTuning::SlopeExitNormalZMin
            && GroundNormal.Z <= CharacterWaterTuning::SlopeExitNormalZMax
            && HitResult.ImpactPoint.Z >= EffectiveWaterLevel - SlopeExitSurfaceBypassMargin;
        const bool bCanEnterFromGroundAtVisibleHeadLine = bReferenceReachedSwimLine && bCapsuleAtLeastHalfSubmerged;
        const bool bCheckSwimming = bEffectiveInWaterState
            && !bGroundSupportShouldStayDry
            && bDeepEnoughToSwim
            && (bAlreadySwimming || bUnderSurface || bNotLandBehaviour || bCanEnterFromGroundAtVisibleHeadLine);
        const bool bIsSprint = UCharacterFunctionLibrary::IsStateActive(CharacterState, STATE_SPRINT);

        if (bCheckSwimming)
        {
            HighSpeedFallElapsed = 0.0f;
            bHighSpeedFallRagdollPending = false;
            if (Movement->MovementMode != MOVE_Swimming)
            {
                Movement->SetMovementMode(MOVE_Swimming);
            }

            const float VelocitySize = Movement->Velocity.Size();
            // Ordinary water resistance applies to both locomotion and external
            // forces. Surface input filtering does not impose a physical ceiling.
            const float LinearResistance = CharacterMovementTuning::SwimmingLinearResistance;
            const float QuadraticResistance = CharacterMovementTuning::SwimmingQuadraticResistanceScale * VelocitySize * VelocitySize;
            const float Braking = FMath::Clamp(
                LinearResistance * VelocitySize + QuadraticResistance + FMath::Sqrt(FMath::Max(0.0f, QuadraticResistance)),
                CharacterMovementTuning::SwimmingMinBrakingDeceleration,
                CharacterMovementTuning::SwimmingMaxBrakingDeceleration);

            Movement->BrakingDecelerationSwimming = Braking;
            Movement->MaxAcceleration = CharacterMovementTuning::SwimmingMaxAcceleration;
            Movement->MaxSwimSpeed = bIsSprint
                ? CharacterMovementTuning::SwimmingSprintMaxSpeed
                : CharacterMovementTuning::SwimmingMaxSpeed;

            FVector SwimMoveInput = MoveInput;
            // Only explicit dive input (Ctrl / negative Z) may release the surface lock and sink.
            // Fast swimming (Sprint) or looking downward at the surface stays locked on the surface.
            const bool bWantsDownAtSurface = (SwimMoveInput.Z < -CharacterMovementTuning::SwimmingInputDeadZone);
            // Freestyle locks strictly at the highest head-above-waterline height (-HeadSurfaceClearance);
            // any position below that remains in underwater swimming mode.
            const float SurfaceTargetDepth = -HeadSurfaceClearance;
            const float EffectiveSurfaceDepth = DirectWaterReferenceDepth;
            const bool bLatchedAtSurfaceCeiling = SwimmingSurfaceMath::UpdateLock(
                EffectiveSurfaceDepth, SurfaceTargetDepth, bWantsDownAtSurface,
                bSwimmingSurfaceCeilingLocked);
            if (bGroundedOnShoreExitSlope)
            {
                // While the swimmer is actually climbing a walkable shoreline slope,
                // do not treat the water surface as a ceiling. The character should
                // be allowed to keep moving up and hand off to walking naturally.
                bSwimmingSurfaceCeilingLocked = false;
                bSwimmingSurfaceCorrectionEnabled = false;
            }
            bSwimmingSurfaceCorrectionEnabled = !bGroundedOnShoreExitSlope
                && !bWantsDownAtSurface
                && bLatchedAtSurfaceCeiling;
            if (bSwimmingSurfaceCorrectionEnabled)
            {
                // Filter from capture onward, not only after the head crosses an
                // exact animated height. Never discard a physical upward velocity.
                SwimMoveInput.Z = SwimmingSurfaceMath::FilterVerticalInput(SwimMoveInput.Z, true);
                CurrentSpeed.Z = 0.0f;
                const float PlanarSwimSpeed = CurrentVelocity.Size2D();
                const float LiveHeadOffset = static_cast<float>(static_cast<double>(EffectiveWaterLevel)
                    - SurfaceLimitDepth - OwnerCharacter->GetActorLocation().Z);
                const float StandingHeadOffset = bHasWaterReferenceOffsetFromCapsule
                    ? WaterReferenceOffsetFromCapsule.Z
                    : FMath::Max(1.0f, HalfHeight * CharacterWaterTuning::FallbackHeadOffsetHalfHeightRatio);
                const float MinIdleHeadOffset = FMath::Max(-HalfHeight * 0.25f, StandingHeadOffset - 45.0f);
                const float MaxIdleHeadOffset = StandingHeadOffset + 4.0f;
                if (!SwimmingSurfaceHeadReference.bInitialized)
                {
                    const float SeedOffset = (PlanarSwimSpeed < 45.0f)
                        ? FMath::Clamp(LiveHeadOffset, MinIdleHeadOffset, MaxIdleHeadOffset)
                        : StandingHeadOffset;
                    SwimmingSurfaceHeadReference.Update(SeedOffset, DeltaTime);
                }
                else if (PlanarSwimSpeed < 45.0f && LiveHeadOffset >= MinIdleHeadOffset)
                {
                    // Update the waterline reference only while upright/idle at the surface.
                    // Freestyle swimming stays anchored to this idle waterline instead of rising higher.
                    SwimmingSurfaceHeadReference.Update(
                        FMath::Clamp(LiveHeadOffset, MinIdleHeadOffset, MaxIdleHeadOffset), DeltaTime);
                }
            }
            else
            {
                SwimmingSurfaceHeadReference.Reset();
                // Diving must not first finish easing out the previous ascent input.
                if (bWantsDownAtSurface) CurrentSpeed.Z = FMath::Min(CurrentSpeed.Z, 0.0f);
            }

            const float SwimAccelTime = BaseTime * CharacterMovementTuning::SwimmingAccelerationTimeScale;
            const float SwimBrakeTime = BaseTime * CharacterMovementTuning::SwimmingBrakeTimeScale;
            CurrentSpeed.X = CalculateAcceleration(CurrentSpeed.X, SwimMoveInput.X, FMath::IsNearlyZero(SwimMoveInput.X, CharacterMovementTuning::SwimmingInputDeadZone) ? SwimBrakeTime : SwimAccelTime);
            CurrentSpeed.Y = CalculateAcceleration(CurrentSpeed.Y, SwimMoveInput.Y, FMath::IsNearlyZero(SwimMoveInput.Y, CharacterMovementTuning::SwimmingInputDeadZone) ? SwimBrakeTime : SwimAccelTime);
            CurrentSpeed.Z = CalculateAcceleration(CurrentSpeed.Z, SwimMoveInput.Z, FMath::IsNearlyZero(SwimMoveInput.Z, CharacterMovementTuning::SwimmingInputDeadZone) ? SwimBrakeTime : SwimAccelTime);

            const float CharacterHeight = FMath::Max(1.0f, HalfHeight * 2.0f);
            const float CharacterSubmergedAlpha = FMath::Clamp(CapsuleImmersionDepth / CharacterHeight, 0.0f, 1.0f);
            // Flatten forward movement to the water plane ONLY when at the surface (freestyle)
            // or non-sprint horizontal swimming; underwater sprint follows look pitch freely.
            const float ForwardSurfacePlaneAlpha = (bSwimmingSurfaceCorrectionEnabled || !bIsSprint) ? 1.0f : 0.0f;
            ApplySwimmingVelocityDamping(Movement, SwimMoveInput, ControlRot, DeltaTime, CharacterSubmergedAlpha, ForwardSurfacePlaneAlpha, bSwimmingSurfaceCorrectionEnabled);

            const FVector SwimUp = CharacterGravityUp(Movement.Get());
            FVector SwimForward = MakeSwimmingForwardVector(ControlRot, ForwardSurfacePlaneAlpha, SwimUp);
            FVector SwimRight = FVector::CrossProduct(SwimUp, V3DGravityMath::PlanarForward(ControlRot.Quaternion(), SwimUp));
            if (bSwimmingSurfaceCorrectionEnabled)
            {
                // Water is a world-Z plane, including inside custom gravity fields.
                SwimForward = SwimForward.GetSafeNormal2D();
                SwimRight = SwimRight.GetSafeNormal2D();
            }
            else if (bIsSprint && bIsContactGround && GroundNormal.Z >= 0.60f
                && CurrentSpeed.Y > 0.05f && FVector::DotProduct(SwimForward, GroundNormal) < -0.05f)
            {
                // When fast-swimming underwater along look pitch into a flat floor, project the
                // forward vector onto the floor plane so the swimmer glides smoothly forward.
                FVector Projected = FVector::VectorPlaneProject(SwimForward, GroundNormal).GetSafeNormal();
                if (Projected.IsNearlyZero())
                {
                    Projected = V3DGravityMath::PlanarForward(ControlRot.Quaternion(), GroundNormal);
                }
                if (!Projected.IsNearlyZero())
                {
                    SwimForward = Projected;
                }
            }
            OwnerCharacter->AddMovementInput(SwimRight, CurrentSpeed.X);
            OwnerCharacter->AddMovementInput(SwimForward, CurrentSpeed.Y);

            if (!bSwimmingSurfaceCorrectionEnabled)
            {
                OwnerCharacter->AddMovementInput(CharacterGravityUp(Movement.Get()), CurrentSpeed.Z);
            }

            // Periodic swimming stroke audio (surface freestyle splash vs. muffled underwater stroke).
            if (UWorld* SwimAudioWorld = OwnerCharacter->GetWorld(); IsValid(SwimAudioWorld))
            {
                if (UWorldEnvironmentSubsystem* EnvAudio = SwimAudioWorld->GetSubsystem<UWorldEnvironmentSubsystem>())
                {
                    const float SwimSpeedNow = Movement->Velocity.Size();
                    const float MaxRefSpeed = FMath::Max(1.0f, Movement->MaxSwimSpeed);
                    const float SpeedAlpha = FMath::Clamp(SwimSpeedNow / MaxRefSpeed, 0.0f, 1.0f);
                    SwimStrokeAudioTimer -= DeltaTime;
                    if (SwimSpeedNow > 35.0f)
                    {
                        if (SwimStrokeAudioTimer <= 0.0f)
                        {
                            FVector StrokeLoc = OwnerCharacter->GetActorLocation();
                            if (bSwimmingSurfaceCorrectionEnabled)
                            {
                                StrokeLoc.Z = EffectiveWaterLevel;
                            }
                            EnvAudio->PlaySwimStroke(StrokeLoc, bSwimmingSurfaceCorrectionEnabled, SpeedAlpha, OwnerCharacter);
                            SwimStrokeAudioTimer = FMath::Lerp(0.62f, 0.36f, SpeedAlpha);
                        }
                    }
                    else if (bSwimmingSurfaceCorrectionEnabled)
                    {
                        if (SwimStrokeAudioTimer <= 0.0f)
                        {
                            FVector TreadLoc = OwnerCharacter->GetActorLocation();
                            TreadLoc.Z = EffectiveWaterLevel;
                            EnvAudio->PlaySwimStroke(TreadLoc, true, 0.12f, OwnerCharacter);
                            SwimStrokeAudioTimer = 1.35f;
                        }
                    }
                    else
                    {
                        SwimStrokeAudioTimer = FMath::Min(SwimStrokeAudioTimer, 0.25f);
                    }
                }
            }
        }
        else
        {
            bSwimmingSurfaceCeilingLocked = false;
            bSwimmingSurfaceCorrectionEnabled = false;
            SwimmingSurfaceHeadReference.Reset();
            SwimStrokeAudioTimer = 0.0f;

            if (Movement->MovementMode == MOVE_Swimming)
            {
                // Leaving the water surface should keep horizontal momentum and choose the
                // physically correct dry mode instead of forcing a slow walking state in mid-air.
                Movement->SetMovementMode(bIsGrounded ? MOVE_Walking : MOVE_Falling);
            }

            CurrentSpeed.X = CalculateAcceleration(CurrentSpeed.X, MoveInput.X, BaseTime);
            CurrentSpeed.Y = CalculateAcceleration(CurrentSpeed.Y, MoveInput.Y, BaseTime);
            CurrentSpeed.Z = 0.0f;

            if (!bIsGrounded)
            {
                Movement->MaxWalkSpeed = CharacterMovementTuning::DryAirborneWalkSpeed;
                if (!bIsJumping)
                {
                    CurrentSpeed.X = 0.0f;
                    CurrentSpeed.Y = 0.0f;
                }
                const float DownwardFallSpeed = bIsFalling
                    ? static_cast<float>(-FVector::DotProduct(CurrentVelocity, CharacterGravityUp(Movement.Get())))
                    : 0.0f;
                if (DownwardFallSpeed >= CharacterRagdollTuning::FallAutoRagdollSpeedThreshold)
                {
                    HighSpeedFallElapsed += DeltaTime;
                    bHighSpeedFallRagdollPending = (HighSpeedFallElapsed >= CharacterRagdollTuning::FallAutoRagdollConfirmTime);
                }
                else
                {
                    HighSpeedFallElapsed = FMath::Max(0.0f, HighSpeedFallElapsed - DeltaTime * 3.0f);
                    bHighSpeedFallRagdollPending = false;
                }
            }
            else
            {
                HighSpeedFallElapsed = 0.0f;
                bHighSpeedFallRagdollPending = false;
                float TargetMaxSpeed = bIsSprint
                    ? CharacterMovementTuning::GroundSprintSpeed
                    : CharacterMovementTuning::GroundWalkSpeed;
                TargetMaxSpeed *= GetGroundedWaterWalkSpeedMultiplier(EffectiveWaterLevel);
                Movement->MaxWalkSpeed = ClampGroundSpeed(TargetMaxSpeed, FVector::DotProduct(GroundNormal, CharacterGravityUp(Movement.Get())), Movement->GetWalkableFloorZ());
            }
            ApplyMoveRightForward(OwnerCharacter, ControlRot, CurrentSpeed);
        }

        ApplyCrouchState(bIsCrouch && bIsOnGround && !bCheckSwimming);
    }

    UpdateRagdoll(DeltaTime, OwnerCharacter, MeshComp);
    UpdateDynamicCameraLag(DeltaTime);
}

void UCharacterComponent::ResetMovementState()
{
    ImpactVelocity = FVector::ZeroVector;
    CurrentSpeed = FVector::ZeroVector;
    PrevVelocity = FVector::ZeroVector;
    LastPreRagdollVelocity = FVector::ZeroVector;
    LastPreRagdollVelocityAge = TNumericLimits<float>::Max();
    HighSpeedFallElapsed = 0.0f;
    bHighSpeedFallRagdollPending = false;
    bSwimmingSurfaceCeilingLocked = false;
    bSwimmingSurfaceCorrectionEnabled = false;
    SwimmingSurfaceHeadReference.Reset();

    ApplyCrouchState(false);

    if (IsValid(Movement))
    {
        Movement->ConsumeInputVector();
        Movement->StopMovementImmediately();
    }
}

void UCharacterComponent::ClearSwimmingSurfaceConstraintState()
{
    // Flying and other explicit mode changes must not inherit a previous waterline latch.
    bSwimmingSurfaceCeilingLocked = false;
    bSwimmingSurfaceCorrectionEnabled = false;
    SwimmingSurfaceHeadReference.Reset();
    CurrentSpeed.Z = 0.0f;
}

void UCharacterComponent::ClearRagdollWaterIntent(bool bClearSwimLock)
{
    bRagdollInWater = false;
    bRagdollRecoveryWantsSwimming = false;
    if (bClearSwimLock)
    {
        RagdollRecoverySwimLockTime = 0.0f;
    }
}

void UCharacterComponent::SetMovementModeAfterRagdollRecovery(UCharacterMovementComponent* CharacterMovement, const FCharacterRagdollEnvironmentState& RecoveryEnvironmentState) const
{
    if (!IsValid(CharacterMovement))
    {
        return;
    }

    const bool bUseGroundFallback = !RecoveryEnvironmentState.bIsValid
        || RecoveryEnvironmentState.bIsOnGround
        || RecoveryEnvironmentState.bForcedLandRecovery
        || RecoveryEnvironmentState.bTreatWaterAsGround;
    const bool bHasWalkableGround = bUseGroundFallback
        || CharacterMovement->IsMovingOnGround()
        || IsRagdollTouchingWalkableGround(65.0f, false);

    CharacterMovement->SetMovementMode(bHasWalkableGround ? MOVE_Walking : MOVE_Falling);
}

void UCharacterComponent::ResetRagdollRecoveryState(bool bKeepWaterIntent)
{
    if (IsValid(OwnerCharacter))
    {
        if (UWorld* OwnerWorld = OwnerCharacter->GetWorld(); IsValid(OwnerWorld))
        {
            OwnerWorld->GetTimerManager().ClearTimer(RagdollCheckTimerHandle);
        }
    }

    bGettingUp = false;
    bCheckingRagdollStay = false;
    RagdollWeight = 0.0f;
    RagdollActiveTime = 0.0f;
    EuphoriaRagdollState.Reset();
    RagdollLowSpeedTime = 0.0f;
    HighSpeedFallElapsed = 0.0f;
    bHighSpeedFallRagdollPending = false;
    GetUpActiveTime = 0.0f;
    RagdollRecoverySwimLockTime = 0.0f;
    WaterRagdollRecoveryElapsed = 0.0f;
    bRagdollReleaseGroundTraceInFlight = false;
    bRagdollReleaseGroundTraceHitWalkable = false;
    bUseAsyncRagdollReleaseGroundResult = false;
    bAsyncRagdollReleaseGroundResult = false;
    PendingRagdollReleaseGroundTraceCount = 0;
    ++RagdollReleaseGroundTraceRequestId;
    bForceLandRagdollRecoveryOnce = false;
    bLandRagdollRecoveryOverridesWater = false;
    RagdollEnvironmentState = FCharacterRagdollEnvironmentState();
    RagdollEnvironmentStateFrame = 0;
    ResetRagdollStuckState();

    RagdollPrePhysicsActorRotation = FRotator::ZeroRotator;
    bHasRagdollPrePhysicsActorRotation = false;


    if (!bKeepWaterIntent)
    {
        ClearRagdollWaterIntent(false);
    }
}

void UCharacterComponent::ClearRagdollSwimmingRecoveryLock(bool bKeepCurrentWaterState)
{
    // Do not interrupt an active ragdoll or the actual water recovery blend.  This is only for the
    // short post-recovery animation lock that was preventing explicit player controls, especially Flying.
    if (bIsRagdoll || bGettingUp || RagdollWeight > KINDA_SMALL_NUMBER)
    {
        return;
    }

    RagdollRecoverySwimLockTime = 0.0f;
    bRagdollRecoveryWantsSwimming = false;
    WaterRagdollRecoveryElapsed = 0.0f;

    if (!bKeepCurrentWaterState)
    {
        bRagdollInWater = false;
    }
}

bool UCharacterComponent::TryGetHeadWaterReferenceLocation(FVector& OutLocation) const
{
    return TryGetSkeletalReferenceLocation(MeshComp.Get(), FName(BONE_HEAD), OutLocation);
}

float UCharacterComponent::GetSwimmingSurfaceImmersionDepth(const float InWaterLevel) const
{
    FVector HeadLocation;
    if (bWaterReferenceMeshLoadComplete && !IsRagdollLikeState()
        && TryGetHeadWaterReferenceLocation(HeadLocation))
    {
        // No upper-capsule clamp: a swimming animation can legitimately put the head
        // below the standing reference or even below the capsule centre.
        return static_cast<float>(static_cast<double>(InWaterLevel) - HeadLocation.Z);
    }
    return GetDirectWaterImmersionDepth(InWaterLevel);
}

bool UCharacterComponent::GetSwimmingSurfaceCorrection(const float DeltaSeconds, float& OutDeltaZ) const
{
    OutDeltaZ = 0.0f;
    if (bStreamingMovementSuspended || IsRagdollLikeState()
        || !IsValid(OwnerCharacter) || !IsValid(Movement) || !Movement->IsSwimming()) return false;

    // Recheck after horizontal movement so leaving a local pool or entering an
    // exclusion volume cannot keep applying the previous water surface's correction.
    float WaterLevel = 0.0f;
    if (!AWaterActor::FindWaterLevelAtLocationStrict(this, OwnerCharacter->GetActorLocation(), WaterLevel)
        && !AWaterActor::FindWaterLevelAtLocationStrict(this, OwnerCharacter->GetBottomLocation(), WaterLevel)) return false;

    const float CapsuleHalfHeight = HalfHeight > KINDA_SMALL_NUMBER
        ? HalfHeight
        : (OwnerCharacter->GetCapsuleComponent() ? OwnerCharacter->GetCapsuleComponent()->GetScaledCapsuleHalfHeight() : 88.0f);
    const float StandingHeadOffset = bHasWaterReferenceOffsetFromCapsule
        ? WaterReferenceOffsetFromCapsule.Z
        : FMath::Max(1.0f, CapsuleHalfHeight * CharacterWaterTuning::FallbackHeadOffsetHalfHeightRatio);
    const float MinIdleHeadOffset = FMath::Max(-CapsuleHalfHeight * 0.25f, StandingHeadOffset - 45.0f);
    const float MaxIdleHeadOffset = StandingHeadOffset + 4.0f;
    const float RawHeadOffset = SwimmingSurfaceHeadReference.bInitialized
        ? SwimmingSurfaceHeadReference.Offset
        : StandingHeadOffset;
    const float AnchorHeadOffset = FMath::Clamp(RawHeadOffset, MinIdleHeadOffset, MaxIdleHeadOffset);
    const float ActorZ = static_cast<float>(OwnerCharacter->GetActorLocation().Z);
    const float HeadEmergence = GetStableHeadEmergenceHeight();
    const float PlanarSwimSpeed = OwnerCharacter->GetVelocity().Size2D();
    // Lower horizontal freestyle waterline so the swimmer rides naturally in the water surface
    // while upright idle treading keeps the head cleanly above the waterline.
    const float FreestyleSinkCm = FMath::Lerp(0.0f, 11.0f, FMath::SmoothStep(35.0f, 160.0f, PlanarSwimSpeed));
    const float EffectiveClearance = HeadEmergence - FreestyleSinkCm;
    const float TargetSurfaceCapsuleZ = WaterLevel + EffectiveClearance - AnchorHeadOffset;

    // Always clamp if above the water surface (prevent rising above water);
    // hold against sinking ONLY when locked at the surface (zero near-surface buoyancy underwater).
    OutDeltaZ = SwimmingSurfaceMath::CorrectionDeltaZ(
        ActorZ, TargetSurfaceCapsuleZ, bSwimmingSurfaceCorrectionEnabled, DeltaSeconds);
    return !FMath::IsNearlyZero(OutDeltaZ);
}

float UCharacterComponent::GetDirectWaterCapsuleImmersionDepth(float InWaterLevel) const
{
    if (!IsValid(OwnerCharacter))
    {
        return -1.0e30f;
    }

    const float CapsuleHalfHeight = HalfHeight > KINDA_SMALL_NUMBER
        ? HalfHeight
        : (OwnerCharacter->GetCapsuleComponent() ? OwnerCharacter->GetCapsuleComponent()->GetScaledCapsuleHalfHeight() : 0.0f);
    return ComputeCapsuleWaterImmersionDepth(OwnerCharacter->GetActorLocation(), CapsuleHalfHeight, InWaterLevel);
}

float UCharacterComponent::GetStableHeadEmergenceHeight() const
{
    const UCapsuleComponent* Capsule = IsValid(OwnerCharacter) ? OwnerCharacter->GetCapsuleComponent() : nullptr;
    const float CapsuleRadius = Radius > KINDA_SMALL_NUMBER
        ? Radius
        : (Capsule ? Capsule->GetScaledCapsuleRadius() : 0.0f);
    const float RadiusReference = CapsuleRadius > KINDA_SMALL_NUMBER
        ? CapsuleRadius
        : FMath::Max(1.0f, HalfHeight * 0.5f);

    // Keep the actual head pivot above the plane. Do not cap clearance by the
    // cached standing head offset: low swimming head poses still need to surface.
    return FMath::Max(
        CharacterWaterTuning::HeadSurfaceClearanceMinCm,
        RadiusReference * CharacterWaterTuning::HeadSurfaceClearanceRadiusRatio);
}

float UCharacterComponent::GetSwimEntryReferenceDepth() const
{
    // Entry happens when the stable head reference reaches the same visible-head
    // waterline used by the swimming surface ceiling. Positive depth is no longer
    // required, because that would mean the head reference is already underwater.
    return -GetStableHeadEmergenceHeight();
}

bool UCharacterComponent::IsCapsuleAtLeastHalfSubmerged(float InWaterLevel) const
{
    if (!IsValid(OwnerCharacter))
    {
        return false;
    }

    const UCapsuleComponent* Capsule = OwnerCharacter->GetCapsuleComponent();
    const float CapsuleHalfHeight = HalfHeight > KINDA_SMALL_NUMBER
        ? HalfHeight
        : (Capsule ? Capsule->GetScaledCapsuleHalfHeight() : 0.0f);
    if (CapsuleHalfHeight <= KINDA_SMALL_NUMBER)
    {
        return false;
    }

    const float CapsuleHeight = FMath::Max(1.0f, CapsuleHalfHeight * 2.0f);
    const float RequiredImmersionDepth = CapsuleHeight * CharacterWaterTuning::CapsuleSwimLockSubmergedRatio;
    const float StableRequiredDepth = FMath::Max(1.0f, RequiredImmersionDepth - CharacterWaterTuning::CapsuleSwimLockHysteresisCm);
    return GetDirectWaterCapsuleImmersionDepth(InWaterLevel) >= StableRequiredDepth;
}

float UCharacterComponent::GetGroundedWaterSwimOverrideDepth() const
{
    const UCapsuleComponent* Capsule = IsValid(OwnerCharacter) ? OwnerCharacter->GetCapsuleComponent() : nullptr;
    const float CapsuleRadius = Radius > KINDA_SMALL_NUMBER
        ? Radius
        : (Capsule ? Capsule->GetScaledCapsuleRadius() : 0.0f);
    const float RadiusReference = CapsuleRadius > KINDA_SMALL_NUMBER
        ? CapsuleRadius
        : FMath::Max(1.0f, HalfHeight * 0.5f);

    float EnterDepth = 0.0f;
    float ExitDepth = 0.0f;
    float SurfaceLockDepth = 0.0f;
    GetCapsuleSwimmingDepths(EnterDepth, ExitDepth, SurfaceLockDepth);
    (void)ExitDepth;
    (void)SurfaceLockDepth;

    // Ground support wins for shallow water, so a shoreline or thin floor cannot trap
    // the character in Swimming. The half-capsule submerged rule bypasses this gate;
    // below that, require a strong direct-reference signal before ground can be ignored.
    return FMath::Max(EnterDepth, RadiusReference * CharacterWaterTuning::GroundedSwimOverrideDepthRadiusRatio);
}

float UCharacterComponent::GetGroundedWaterWalkSpeedMultiplier(float InWaterLevel) const
{
    if (!IsValid(OwnerCharacter))
    {
        return 1.0f;
    }

    const UCapsuleComponent* Capsule = OwnerCharacter->GetCapsuleComponent();
    if (!Capsule)
    {
        return 1.0f;
    }

    float WalkWaterLevel = InWaterLevel;
    const FVector ActorLocation = OwnerCharacter->GetActorLocation();
    const float CapsuleHalfHeight = HalfHeight > KINDA_SMALL_NUMBER
        ? HalfHeight
        : Capsule->GetScaledCapsuleHalfHeight();
    const FVector BottomLocation(ActorLocation.X, ActorLocation.Y, ActorLocation.Z - CapsuleHalfHeight);

    // Grounded wading can happen while STATE_WATER is intentionally rejected, so
    // query the water actor directly instead of relying on the state bit alone.
    const bool bHasWaterLevel = AWaterActor::FindWaterLevelAtLocationStrict(this, ActorLocation, WalkWaterLevel)
        || AWaterActor::FindWaterLevelAtLocationStrict(this, BottomLocation, WalkWaterLevel);
    if (!bHasWaterLevel)
    {
        return 1.0f;
    }

    FVector ReferenceLocation = FVector::ZeroVector;
    if (!TryGetWaterReferenceOrCapsuleFallbackLocation(ReferenceLocation))
    {
        ReferenceLocation = ActorLocation + FVector::UpVector * FMath::Max(1.0f, WaterOffset);
    }

    const float ReferenceHeightFromBottom = FMath::Max(1.0f, ReferenceLocation.Z - BottomLocation.Z);
    const float SubmergedRatio = FMath::Clamp((WalkWaterLevel - BottomLocation.Z) / ReferenceHeightFromBottom, 0.0f, 1.0f);
    const float StartRatio = CharacterWaterTuning::WalkWaterSlowStartSubmergedRatio;
    const float FullRatio = FMath::Max(StartRatio + KINDA_SMALL_NUMBER, CharacterWaterTuning::WalkWaterSlowFullSubmergedRatio);
    const float LinearAlpha = FMath::Clamp((SubmergedRatio - StartRatio) / (FullRatio - StartRatio), 0.0f, 1.0f);
    const float SmoothAlpha = LinearAlpha * LinearAlpha * (3.0f - 2.0f * LinearAlpha);

    // Scale only the dry/wading walk speed. Full Swimming still uses the swim
    // movement branch, while shallow shoreline contact remains close to normal speed.
    return FMath::Lerp(1.0f, CharacterWaterTuning::WalkWaterMinSpeedMultiplier, SmoothAlpha);
}

bool UCharacterComponent::TraceCharacterWalkableGroundFromAbove(FHitResult& OutHit, float ExtraDownDistance) const
{
    OutHit = FHitResult();

    if (!IsValid(OwnerCharacter))
    {
        return false;
    }

    UWorld* World = OwnerCharacter->GetWorld();
    const UCapsuleComponent* Capsule = OwnerCharacter->GetCapsuleComponent();
    if (!World || !Capsule)
    {
        return false;
    }

    const float CapsuleHalfHeight = HalfHeight > KINDA_SMALL_NUMBER
        ? HalfHeight
        : Capsule->GetScaledCapsuleHalfHeight();
    const float CapsuleRadius = Radius > KINDA_SMALL_NUMBER
        ? Radius
        : Capsule->GetScaledCapsuleRadius();

    const FVector ActorLocation = OwnerCharacter->GetActorLocation();
    const float StartLift = GetRaisedGroundTraceStartLift(CapsuleRadius);
    const float DefaultBelowCapsuleReach = FMath::Max(10.0f, CapsuleRadius * 0.30f);
    const float DownReach = CapsuleHalfHeight + DefaultBelowCapsuleReach + FMath::Max(0.0f, ExtraDownDistance);
    const FVector Start = ActorLocation + CharacterGravityUp(Movement.Get()) * StartLift;
    const FVector End = ActorLocation - CharacterGravityUp(Movement.Get()) * DownReach;

    FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(CharacterGroundCheck), true, OwnerCharacter);
    AddCharacterSelfIgnore(QueryParams, OwnerCharacter.Get(), MeshComp.Get());
    QueryParams.bTraceComplex = true;

    return TraceWalkableGroundByChannel(World, Start, End, Movement.Get(), QueryParams, &OutHit);
}

bool UCharacterComponent::IsCharacterSupportedByWalkableGround(float ExtraDownDistance) const
{
    FHitResult GroundHit;
    return TraceCharacterWalkableGroundFromAbove(GroundHit, ExtraDownDistance);
}

bool UCharacterComponent::IsGroundSupportBlockingDirectWater(float InWaterLevel, float DirectImmersionDepth, bool bCurrentlySwimming) const
{
    FHitResult GroundHit;
    const float ExtraReach = FMath::Max(18.0f, Radius * 0.45f);
    if (!TraceCharacterWalkableGroundFromAbove(GroundHit, ExtraReach))
    {
        return false;
    }

    const float SurfaceBlockMargin = FMath::Max(
        CharacterWaterTuning::ShoreExitGroundSurfaceMinMarginCm,
        Radius * CharacterWaterTuning::ShoreExitGroundSurfaceMarginRadiusRatio);
    const bool bWalkableGroundNearSurface = GroundHit.ImpactPoint.Z >= InWaterLevel - SurfaceBlockMargin;
    const bool bCapsuleAtLeastHalfSubmerged = IsCapsuleAtLeastHalfSubmerged(InWaterLevel);

    if (bWalkableGroundNearSurface)
    {
        // A walkable hit that is close to the water surface is shoreline support,
        // not a deep underwater floor. Let it win immediately so a swimming
        // character can step/walk out even if the capsule is still around half
        // submerged for a few frames. Deep floor contact is handled by the branch
        // below and still keeps MOVE_Swimming.
        return true;
    }

    if (bCapsuleAtLeastHalfSubmerged)
    {
        // Deep contact wins over ground contact. Once at least half of the capsule is
        // underwater and the walkable hit is not near the surface, stay Swimming.
        return false;
    }

    // If there is walkable support below shallow water, prefer walking/wading until
    // the stable head reference reaches the visible-head swim line.
    return DirectImmersionDepth < GetGroundedWaterSwimOverrideDepth();
}

bool UCharacterComponent::TryGetStableWaterReferenceLocation(FVector& OutLocation) const
{
    const UCapsuleComponent* Capsule = IsValid(OwnerCharacter) ? OwnerCharacter->GetCapsuleComponent() : nullptr;
    if (!Capsule || !bHasWaterReferenceOffsetFromCapsule)
    {
        return false;
    }

    OutLocation = Capsule->GetComponentTransform().TransformPositionNoScale(WaterReferenceOffsetFromCapsule);
    return !OutLocation.ContainsNaN();
}

bool UCharacterComponent::TryGetWaterReferenceOrCapsuleFallbackLocation(FVector& OutLocation) const
{
    if (TryGetStableWaterReferenceLocation(OutLocation))
    {
        return true;
    }

    const UCapsuleComponent* Capsule = IsValid(OwnerCharacter) ? OwnerCharacter->GetCapsuleComponent() : nullptr;
    if (!Capsule)
    {
        return false;
    }

    const float CapsuleHalfHeight = HalfHeight > KINDA_SMALL_NUMBER
        ? HalfHeight
        : Capsule->GetScaledCapsuleHalfHeight();
    const float CapsuleRadius = Radius > KINDA_SMALL_NUMBER
        ? Radius
        : Capsule->GetScaledCapsuleRadius();

    // Early ticks may need a water height before the async mesh has finished.
    // This fallback is deliberately temporary and never writes to member state.
    const FVector FallbackOffset = SanitizeWaterReferenceOffset(
        FVector(0.0f, 0.0f, FMath::Max(1.0f, CapsuleHalfHeight * CharacterWaterTuning::FallbackHeadOffsetHalfHeightRatio)),
        CapsuleHalfHeight,
        CapsuleRadius,
        true);

    OutLocation = Capsule->GetComponentTransform().TransformPositionNoScale(FallbackOffset);
    return !OutLocation.ContainsNaN();
}

float UCharacterComponent::GetDirectWaterImmersionDepth(float InWaterLevel) const
{
    if (!IsValid(OwnerCharacter))
    {
        return -1.0e30f;
    }

    FVector ReferenceLocation = FVector::ZeroVector;
    if (TryGetWaterReferenceOrCapsuleFallbackLocation(ReferenceLocation))
    {
        // Positive depth means the stable head/fallback point is below the water surface.
        // The live head bone is intentionally not sampled here, because animation bobbing
        // should not toggle Swimming from frame to frame.
        return InWaterLevel - ReferenceLocation.Z;
    }

    return InWaterLevel - (OwnerCharacter->GetActorLocation().Z + FMath::Max(1.0f, WaterOffset));
}

void UCharacterComponent::GetCapsuleSwimmingDepths(float& OutEnterDepth, float& OutExitDepth, float& OutSurfaceLockDepth) const
{
    const UCapsuleComponent* Capsule = IsValid(OwnerCharacter) ? OwnerCharacter->GetCapsuleComponent() : nullptr;
    const float CapsuleHalfHeight = HalfHeight > KINDA_SMALL_NUMBER
        ? HalfHeight
        : (Capsule ? Capsule->GetScaledCapsuleHalfHeight() : 0.0f);
    const float CapsuleRadius = Radius > KINDA_SMALL_NUMBER
        ? Radius
        : (Capsule ? Capsule->GetScaledCapsuleRadius() : 0.0f);

    // The water actor keeps its original loose surface tolerance. These depths drive
    // the near-surface latch/correction band only. Actual water entry uses the stable
    // visible-head reference line from GetSwimEntryReferenceDepth().
    const float RadiusReference = CapsuleRadius > KINDA_SMALL_NUMBER
        ? CapsuleRadius
        : FMath::Max(1.0f, CapsuleHalfHeight * 0.5f);
    const float MaxCapsuleDepth = FMath::Max(RadiusReference + 1.0f, CapsuleHalfHeight * 2.0f);

    OutEnterDepth = FMath::Clamp(
        RadiusReference * CharacterWaterTuning::SwimSurfaceCaptureDepthRadiusRatio,
        1.0f,
        MaxCapsuleDepth);

    OutExitDepth = FMath::Clamp(
        RadiusReference * CharacterWaterTuning::SwimExitPaddingRadiusRatio,
        0.0f,
        OutEnterDepth);

    // The surface-lock depth is a near-surface control band measured from the
    // stable head reference. It gives existing swimmers enough hysteresis for
    // the ceiling correction to pull them back instead of popping out.
    OutSurfaceLockDepth = FMath::Min(
        MaxCapsuleDepth,
        FMath::Max(OutEnterDepth + 1.0f, RadiusReference * CharacterWaterTuning::SurfaceLockDepthRadiusRatio));
}

bool UCharacterComponent::ShouldUseDirectWaterState(float InWaterLevel, bool bCurrentlySwimming) const
{
    if (!bHasWaterReferenceOffsetFromCapsule)
    {
        // Normal water entry depends on the post-load BONE_HEAD/capsule reference.
        // Until that reference exists, keep overlap-only water hits from pushing the
        // character into Swimming with an early temporary fallback height.
        return false;
    }

    float SurfaceCaptureDepth = 0.0f;
    float SurfaceCeilingDepth = 0.0f;
    float SurfaceLockDepth = 0.0f;
    GetCapsuleSwimmingDepths(SurfaceCaptureDepth, SurfaceCeilingDepth, SurfaceLockDepth);
    (void)SurfaceCaptureDepth;
    (void)SurfaceCeilingDepth; // The movement constraint, not the water-state gate, owns the visible ceiling.

    const float SwimEntryReferenceDepth = GetSwimEntryReferenceDepth();
    const float ExistingSwimCorrectionDepth = -(SurfaceLockDepth + GetStableHeadEmergenceHeight());
    const float RequiredDepth = bCurrentlySwimming ? ExistingSwimCorrectionDepth : SwimEntryReferenceDepth;
    // Once swimming, a lower swimming head pose must not be mistaken for leaving water
    // just because the cached standing head would already be above the exit band.
    const float DirectImmersionDepth = bCurrentlySwimming
        ? GetSwimmingSurfaceImmersionDepth(InWaterLevel) : GetDirectWaterImmersionDepth(InWaterLevel);
    const bool bCapsuleAtLeastHalfSubmerged = IsCapsuleAtLeastHalfSubmerged(InWaterLevel);

    if (IsGroundSupportBlockingDirectWater(InWaterLevel, DirectImmersionDepth, bCurrentlySwimming))
    {
        return false;
    }

    // Entry waits for the visible-head reference line: roughly the point where a
    // person would swim with only the head above water. Existing swimmers also stay
    // in Swimming whenever at least half the capsule is still submerged, even if a
    // walkable floor is touching the capsule.
    return DirectImmersionDepth >= RequiredDepth
        || (bCurrentlySwimming && bCapsuleAtLeastHalfSubmerged);
}

bool UCharacterComponent::RefreshRagdollWaterDetection(float* OutDetectedWaterLevel)
{
    if (!IsValid(MeshComp) || !IsRagdollLikeState())
    {
        return false;
    }

    float DetectedWaterLevel = OutDetectedWaterLevel ? *OutDetectedWaterLevel : 0.0f;
    FCharacterRagdollEnvironmentState CurrentEnvironmentState = UpdateRagdollEnvironmentStateForRelease(DetectedWaterLevel);
    DetectedWaterLevel = CurrentEnvironmentState.WaterLevel;

    if (!ShouldUseRagdollWaterRecoveryForState(CurrentEnvironmentState))
    {
        ClearRagdollWaterIntent();
        if (OutDetectedWaterLevel)
        {
            *OutDetectedWaterLevel = DetectedWaterLevel;
        }
        return false;
    }

    bRagdollInWater = true;
    if (!bIsRagdoll && (bGettingUp || RagdollWeight > 0.0f))
    {
        bRagdollRecoveryWantsSwimming = true;
    }

    if (OutDetectedWaterLevel)
    {
        *OutDetectedWaterLevel = DetectedWaterLevel;
    }

    if (IsValid(Movement))
    {
        StopMovementAndSetMode(Movement, MOVE_Swimming);
    }

    return true;
}

FCharacterRagdollEnvironmentState UCharacterComponent::UpdateRagdollEnvironmentStateForRelease(float InitialWaterLevel, bool bUseGroundOverride, bool bGroundOverride)
{
    if (bStreamingMovementSuspended && RagdollEnvironmentState.bIsValid) return RagdollEnvironmentState;

    const uint64 CurrentFrame = GFrameCounter;

    // Multiple systems ask for the same ragdoll release state in the same frame
    // (controller tick, component update, animation update). Reuse the first full probe so
    // the final release decision cannot flip just because it was sampled twice.
    if (!bUseGroundOverride
        && bIsRagdoll
        && !bForceLandRagdollRecoveryOnce
        && !bLandRagdollRecoveryOverridesWater
        && RagdollEnvironmentStateFrame == CurrentFrame
        && RagdollEnvironmentState.bIsValid)
    {
        return RagdollEnvironmentState;
    }

    FCharacterRagdollEnvironmentState State;
    State.WaterLevel = InitialWaterLevel;

    auto StoreAndReturn = [this, CurrentFrame](const FCharacterRagdollEnvironmentState& NewState)
    {
        RagdollEnvironmentState = NewState;
        RagdollEnvironmentStateFrame = CurrentFrame;
        return NewState;
    };

    if (!IsValid(OwnerCharacter) || !IsValid(MeshComp))
    {
        return StoreAndReturn(State);
    }

    State.bIsValid = true;
    State.bMovementWasSwimming = IsValid(Movement) && Movement->IsSwimming();
    State.bMovementWasFalling = IsValid(Movement) && Movement->IsFalling();
    State.bMovementWasOnGround = IsValid(Movement) && Movement->IsMovingOnGround();

    float OwnerDirectWaterLevel = State.WaterLevel;
    const bool bOwnerInsideWaterColumn = AWaterActor::FindWaterLevelAtLocationStrict(this, OwnerCharacter->GetActorLocation(), OwnerDirectWaterLevel)
        || AWaterActor::FindWaterLevelAtLocationStrict(this, OwnerCharacter->GetBottomLocation(), OwnerDirectWaterLevel);
    const bool bOwnerHasVerifiedWaterState = bOwnerInsideWaterColumn && ShouldUseDirectWaterState(OwnerDirectWaterLevel, State.bMovementWasSwimming);

    const bool bUsingStoredLandFallback = bLandRagdollRecoveryOverridesWater
        && !bIsRagdoll
        && RagdollEnvironmentState.bIsValid
        && (RagdollEnvironmentState.bForcedLandRecovery || RagdollEnvironmentState.bTreatWaterAsGround || !RagdollEnvironmentState.bIsInWater);
    if (bUsingStoredLandFallback)
    {
        State = RagdollEnvironmentState;
        State.bMovementWasSwimming = IsValid(Movement) && Movement->IsSwimming();
        State.bMovementWasFalling = IsValid(Movement) && Movement->IsFalling();
        State.bMovementWasOnGround = IsValid(Movement) && Movement->IsMovingOnGround();
        State.bIsOnGround = true;
        State.bForcedLandRecovery = true;
        State.bRagdollMeaningfullySubmerged = false;
        State.bShouldRecoverInWater = false;
        return StoreAndReturn(State);
    }

    // Once underwater recovery has committed and physics has been disabled, keep the release
    // snapshot. The attached mesh is blending back to animation, so re-probing it can read a
    // temporary pose and incorrectly flip to land or swimming for one frame.
    if (!bIsRagdoll
        && bGettingUp
        && RagdollEnvironmentState.bIsValid
        && (bRagdollInWater || bRagdollRecoveryWantsSwimming)
        && RagdollEnvironmentState.bShouldRecoverInWater
        && !RagdollEnvironmentState.bForcedLandRecovery)
    {
        State = RagdollEnvironmentState;
        State.bMovementWasSwimming = IsValid(Movement) && Movement->IsSwimming();
        State.bMovementWasFalling = IsValid(Movement) && Movement->IsFalling();
        State.bMovementWasOnGround = IsValid(Movement) && Movement->IsMovingOnGround();
        State.bIsInWater = true;
        State.bTreatWaterAsGround = false;
        State.bForcedLandRecovery = false;
        State.bRagdollMeaningfullySubmerged = true;
        State.bShouldRecoverInWater = true;
        return StoreAndReturn(State);
    }

    FRagdollProbeLocationArray RagdollProbeLocations;
    GatherRagdollProbeLocations(MeshComp, RagdollProbeLocations, true, false);
    UpdateRagdollProbeReferenceState(RagdollProbeLocations, State);

    FRagdollProbeLocationArray CoreRagdollProbeLocations;
    GatherRagdollProbeLocations(MeshComp, CoreRagdollProbeLocations, true, true);

    // Both sets come from actual PhysicsAsset bodies; the core list is only a stricter filtered subset.
    State.bIsInWater = ProbeRagdollWaterLevelFromLocations(this, RagdollProbeLocations, State.WaterLevel);

    if (!State.bIsInWater && State.RagdollProbeLocationCount > 0)
    {
        // Use the ragdoll pose, not the stale capsule, to emulate the normal character water check.
        FRagdollSmallProbeLocationArray RagdollCharacterProbeLocations;
        const FVector HipsLocation = UCharacterFunctionLibrary::GetBoneLocation(*MeshComp, BONE_HIPS);
        const FVector RagdollActorLocation = GetRagdollRecoveryActorLocationFromHips(HipsLocation);
        RagdollCharacterProbeLocations.Add(RagdollActorLocation);
        RagdollCharacterProbeLocations.Add(RagdollActorLocation - CharacterGravityUp(Movement.Get()) * FMath::Max(1.0f, HalfHeight));
        RagdollCharacterProbeLocations.Add(State.RagdollReferenceLocation);
        State.bIsInWater = ProbeRagdollWaterLevelFromLocations(this, RagdollCharacterProbeLocations, State.WaterLevel);
    }

    const FRagdollSubmersionMetrics AllSubmersion = State.bIsInWater
        ? ComputeRagdollSubmersionMetrics(RagdollProbeLocations, State.WaterLevel)
        : FRagdollSubmersionMetrics();
    const FRagdollSubmersionMetrics CoreSubmersion = State.bIsInWater
        ? ComputeRagdollSubmersionMetrics(CoreRagdollProbeLocations, State.WaterLevel)
        : FRagdollSubmersionMetrics();

    State.RagdollMaxSubmersionDepth = FMath::Max(AllSubmersion.MaxDepth, CoreSubmersion.MaxDepth);
    State.RagdollAverageSubmersionDepth = CoreSubmersion.SubmergedCount > 0 ? CoreSubmersion.AverageDepth : AllSubmersion.AverageDepth;
    State.RagdollSubmergedProbeCount = AllSubmersion.SubmergedCount;

    const float CoreDepthThreshold = FMath::Max(0.0f, CharacterRagdollTuning::WaterRecoveryCoreDepth);
    const float AverageDepthThreshold = FMath::Max(0.0f, CharacterRagdollTuning::WaterRecoveryAverageDepth);
    const float ReleaseHysteresisDepth = FMath::Max(0.0f, CharacterRagdollTuning::WaterReleaseHysteresisDepth);
    const int32 MinStableCoreProbeCount = FMath::Max(1, CharacterRagdollTuning::WaterReleaseMinCoreProbes);

    const bool bCoreMeaningfullySubmerged = CoreSubmersion.SubmergedCount > 0
        && (CoreSubmersion.MaxDepth >= CoreDepthThreshold
            || CoreSubmersion.AverageDepth >= AverageDepthThreshold + ReleaseHysteresisDepth
            || (CoreSubmersion.SubmergedCount >= MinStableCoreProbeCount && CoreSubmersion.AverageDepth >= FMath::Max(ReleaseHysteresisDepth, AverageDepthThreshold)));
    const int32 MinStableBodyProbeCount = FMath::Max(3, MinStableCoreProbeCount + 1);
    const bool bBodyMeaningfullySubmerged = AllSubmersion.SubmergedCount >= MinStableBodyProbeCount
        && (AllSubmersion.MaxDepth >= CoreDepthThreshold
            || AllSubmersion.AverageDepth >= AverageDepthThreshold + ReleaseHysteresisDepth);
    const bool bReferenceEvidenceAllowed = CoreSubmersion.SubmergedCount > 0 || AllSubmersion.SubmergedCount >= MinStableBodyProbeCount;
    const bool bReferenceBelowSurface = bReferenceEvidenceAllowed
        && State.RagdollProbeLocationCount > 0
        && State.RagdollReferenceLocation.Z < State.WaterLevel - (CoreDepthThreshold + ReleaseHysteresisDepth);

    State.bRagdollMeaningfullySubmerged = State.bIsInWater && (bCoreMeaningfullySubmerged || bBodyMeaningfullySubmerged || bReferenceBelowSurface);
    // The final deactivation path can pass an async ground result captured immediately
    // before disabling physics. Other refresh paths keep using the synchronous probe.
    State.bIsOnGround = bUseGroundOverride ? bGroundOverride : IsRagdollTouchingWalkableGround();

    // Dry releases may only use land recovery when the async/sync ground probe found
    // walkable support. A dry-but-airborne ragdoll must stay active instead of starting
    // a get-up blend in mid-air.
    if (!State.bIsInWater)
    {
        State.bTreatWaterAsGround = false;
        State.bForcedLandRecovery = State.bIsOnGround;
        State.bRagdollMeaningfullySubmerged = false;
        State.bShouldRecoverInWater = false;
        return StoreAndReturn(State);
    }

    const bool bCommittedToWaterRecovery = !bForceLandRagdollRecoveryOnce
        && !bLandRagdollRecoveryOverridesWater
        && !bIsRagdoll
        && bOwnerHasVerifiedWaterState
        && (bRagdollRecoveryWantsSwimming || (bRagdollInWater && RagdollWeight > 0.0f) || RagdollRecoverySwimLockTime > 0.0f);

    if (State.bIsOnGround && !State.bRagdollMeaningfullySubmerged && !bOwnerHasVerifiedWaterState && !bCommittedToWaterRecovery)
    {
        // A dry, ground-supported ragdoll recovers as land, while a ragdoll whose physics bodies
        // are meaningfully submerged on an underwater floor always stays in water recovery.
        State.bTreatWaterAsGround = true;
        State.bForcedLandRecovery = true;
        State.bRagdollMeaningfullySubmerged = false;
        State.bShouldRecoverInWater = false;
        return StoreAndReturn(State);
    }

    const bool bStableWaterRecoveryEvidence = State.bRagdollMeaningfullySubmerged || bCommittedToWaterRecovery;
    const bool bShallowEnoughForLandRecovery = !State.bRagdollMeaningfullySubmerged
        && State.RagdollMaxSubmersionDepth <= FMath::Max(0.0f, CharacterRagdollTuning::TreatWaterAsGroundMaxDepth);
    const bool bUnstableWaterContact = State.bIsInWater && !bStableWaterRecoveryEvidence;

    // This is the anti-flicker rule: a one-frame water contact is treated as land unless the
    // core ragdoll body is clearly submerged. No-ground + one wet foot is not enough anymore.
    State.bTreatWaterAsGround = State.bIsInWater
        && !bCommittedToWaterRecovery
        && (bUnstableWaterContact || (State.bIsOnGround && bShallowEnoughForLandRecovery));
    State.bForcedLandRecovery = bForceLandRagdollRecoveryOnce || State.bTreatWaterAsGround;
    State.bShouldRecoverInWater = State.bIsInWater
        && !State.bForcedLandRecovery
        && bStableWaterRecoveryEvidence;

    return StoreAndReturn(State);
}

bool UCharacterComponent::FindRagdollWaterLevel(float &OutWaterLevel) const
{
    if (!IsValid(MeshComp) || !IsRagdollLikeState())
    {
        return false;
    }

    if (bLandRagdollRecoveryOverridesWater && !bIsRagdoll)
    {
        return false;
    }

    // Animation code asks this every frame. Use the already-filtered release snapshot instead
    // of running another raw water probe that could see a single noisy limb contact.
    if (RagdollEnvironmentState.bIsValid && ShouldUseRagdollWaterRecoveryForState(RagdollEnvironmentState))
    {
        OutWaterLevel = RagdollEnvironmentState.WaterLevel;
        return true;
    }

    return false;
}

FVector UCharacterComponent::GetRagdollRecoveryActorLocationFromHips(const FVector& HipsLocation) const
{
    const float ActorZOffsetFromHips = HalfHeight - Radius * 0.33333f;
    return HipsLocation + CharacterGravityUp(Movement.Get()) * ActorZOffsetFromHips;
}

FVector UCharacterComponent::GetWaterRagdollRecoveryActorLocation(
    const FVector& HipsLocation, const FRotator& RecoveryRotation) const
{
    // Anchor the upright/swimming pelvis at the released body's position, at its current
    // depth. The previous surface-height target pulled submerged characters out of place.
    if (!IsValid(OwnerCharacter) || !IsValid(MeshComp) || !MeshComp->GetSkeletalMeshAsset())
        return HipsLocation;
    const FReferenceSkeleton& Ref = MeshComp->GetSkeletalMeshAsset()->GetRefSkeleton();
    int32 Bone = Ref.FindBoneIndex(FName(BONE_HIPS));
    if (Bone == INDEX_NONE) return HipsLocation;
    FTransform HipsCS = Ref.GetRefBonePose()[Bone];
    while ((Bone = Ref.GetParentIndex(Bone)) != INDEX_NONE)
        HipsCS = HipsCS * Ref.GetRefBonePose()[Bone];
    const FVector AttachedMeshScale = MeshComp->GetComponentTransform()
        .GetRelativeTransform(OwnerCharacter->GetActorTransform()).GetScale3D();
    const FTransform MeshRelative(CharacterRagdollTuning::MeshRecoveryRelativeRotation,
        CharacterRagdollTuning::MeshRecoveryRelativeLocation, AttachedMeshScale);
    const FVector HipsInActor = MeshRelative.TransformPosition(HipsCS.GetLocation());
    const FTransform ActorFrame(RecoveryRotation, FVector::ZeroVector, OwnerCharacter->GetActorScale3D());
    return HipsLocation - ActorFrame.TransformVector(HipsInActor);
}

FVector UCharacterComponent::ResolveRagdollRecoveryGroundPenetration(
    const FVector& DesiredActorLocation, bool* OutFits) const
{
    if (OutFits) *OutFits = false;
    if (!IsValid(OwnerCharacter)) return DesiredActorLocation;
    UWorld* World = OwnerCharacter->GetWorld();
    const UCapsuleComponent* Capsule = OwnerCharacter->GetCapsuleComponent();
    if (!World || !Capsule || DesiredActorLocation.ContainsNaN()) return DesiredActorLocation;

    const FVector Up = CharacterGravityUp(Movement.Get());
    const float R = FMath::Max(1.0f, Capsule->GetScaledCapsuleRadius());
    const float H = FMath::Max(R, Capsule->GetScaledCapsuleHalfHeight());
    const float Clearance = CharacterRagdollTuning::LandRecoveryGroundClearance;
    const FQuat Rotation = FQuat::FindBetweenNormals(FVector::UpVector, Up);
    const FCollisionShape Shape = FCollisionShape::MakeCapsule(R, H);
    FCollisionQueryParams Query(SCENE_QUERY_STAT(CharacterRagdollRecoveryGroundLift), false, OwnerCharacter);
    AddCharacterSelfIgnore(Query, OwnerCharacter.Get(), MeshComp.Get());
    const FCollisionResponseParams Responses(Capsule->GetCollisionResponseToChannels());
    const ECollisionChannel Channel = Capsule->GetCollisionObjectType();
    FVector Candidate = DesiredActorLocation;

    // Never lift an already-clear capsule toward another floor/bridge above it.
    // This also keeps the end-of-recovery validation from producing a second position jump.
    if (!World->OverlapBlockingTestByChannel(Candidate, Rotation, Channel, Shape, Query, Responses))
    {
        if (OutFits) *OutFits = true;
        return Candidate;
    }

    // Solve the whole capsule against the floor plane, including the uphill hemisphere.
    FHitResult Floor;
    if (TraceWalkableGroundByChannel(World,
        Candidate,
        Candidate - Up * (H + CharacterRagdollTuning::LandRecoveryGroundProbeDown),
        Movement.Get(), Query, &Floor))
    {
        Candidate += Up * RagdollRecoveryMath::CapsulePlaneLift(
            Candidate, Floor.ImpactPoint, Floor.ImpactNormal, Up, H, R, Clearance);
    }

    // Check the actual capsule on slopes/ridges, then permit only a small local lift.
    // Do not search upward through a ceiling for an unrelated floor above the character.
    const FVector GroundedBase = Candidate;
    const int32 MaxLocalSteps = FMath::Clamp(FMath::CeilToInt(R / 4.0f), 1, 32);
    for (int32 Attempt = 0; Attempt <= MaxLocalSteps; ++Attempt)
    {
        if (!World->OverlapBlockingTestByChannel(Candidate, Rotation, Channel, Shape, Query, Responses))
        {
            if (OutFits) *OutFits = true;
            return Candidate;
        }
        Candidate += Up * 4.0f;
    }

    // If a walkable floor is present and nearby standing room exists (e.g. ragdoll settled
    // against a wall, curb, or prop edge rather than wedged under a tight ceiling), gently
    // nudge horizontally onto an unobstructed grounded standing spot.
    if (Floor.bBlockingHit)
    {
        FVector TangentA = FVector::CrossProduct(Up, FVector::ForwardVector);
        if (TangentA.SizeSquared() < KINDA_SMALL_NUMBER)
        {
            TangentA = FVector::CrossProduct(Up, FVector::RightVector);
        }
        TangentA.Normalize();
        const FVector TangentB = FVector::CrossProduct(Up, TangentA).GetSafeNormal();

        static constexpr float NudgeRadii[] = { 16.0f, 32.0f, 52.0f, 76.0f };
        constexpr int32 NudgeDirections = 8;
        const FVector WallTraceOrigin = Floor.ImpactPoint + Up * FMath::Min(H * 0.5f, 45.0f);

        for (const float RadiusCm : NudgeRadii)
        {
            for (int32 DirIdx = 0; DirIdx < NudgeDirections; ++DirIdx)
            {
                const float Angle = (2.0f * PI * static_cast<float>(DirIdx)) / static_cast<float>(NudgeDirections);
                const FVector Offset = (TangentA * FMath::Cos(Angle) + TangentB * FMath::Sin(Angle)) * RadiusCm;
                const FVector NudgeProbe = GroundedBase + Offset;

                // Ensure the nudge does not cross through a solid wall into another room.
                FHitResult WallHit;
                if (World->LineTraceSingleByChannel(WallHit, WallTraceOrigin, WallTraceOrigin + Offset, Channel, Query, Responses))
                {
                    continue;
                }

                FHitResult NudgeFloor;
                if (!TraceWalkableGroundByChannel(
                    World,
                    NudgeProbe + Up * 45.0f,
                    NudgeProbe - Up * (H + 90.0f),
                    Movement.Get(),
                    Query,
                    &NudgeFloor))
                {
                    continue;
                }

                const FVector StandCandidate = NudgeFloor.ImpactPoint + Up * (H + Clearance);
                if (!World->OverlapBlockingTestByChannel(StandCandidate, Rotation, Channel, Shape, Query, Responses))
                {
                    if (OutFits) *OutFits = true;
                    return StandCandidate;
                }
            }
        }
    }

    // Truly wedged under a low ceiling / enclosed volume with no nearby standing space.
    return DesiredActorLocation;
}

bool UCharacterComponent::ShouldUseRagdollWaterRecoveryForState(const FCharacterRagdollEnvironmentState& State) const
{
    if (!State.bIsValid || !State.bIsInWater || State.bTreatWaterAsGround || State.bForcedLandRecovery)
    {
        return false;
    }

    // The final recovery path must be conservative. A single submerged non-core probe is treated
    // as noise, because that was the source of intermittent land -> swimming flips at deactivation.
    return State.bShouldRecoverInWater && State.bRagdollMeaningfullySubmerged;
}

bool UCharacterComponent::ApplyRagdollReleaseEnvironmentStateToOwner(ACharacterController *InOwner, FCharacterRagdollEnvironmentState &ReleaseEnvironmentState)
{
    if (!IsValid(InOwner))
    {
        ReleaseEnvironmentState.bShouldRecoverInWater = false;
        RagdollEnvironmentState = ReleaseEnvironmentState;
        return false;
    }

    if (!ReleaseEnvironmentState.bIsValid)
    {
        ReleaseEnvironmentState = UpdateRagdollEnvironmentStateForRelease(ReleaseEnvironmentState.WaterLevel);
    }

    auto ForceLandRecovery = [&]() -> bool
    {
        ReleaseEnvironmentState.bIsOnGround = true;
        ReleaseEnvironmentState.bForcedLandRecovery = true;
        ReleaseEnvironmentState.bTreatWaterAsGround = false;
        ReleaseEnvironmentState.bRagdollMeaningfullySubmerged = false;
        ReleaseEnvironmentState.bShouldRecoverInWater = false;
        bLandRagdollRecoveryOverridesWater = true;
        ClearRagdollWaterIntent();
        InOwner->RefreshWaterStateForRagdollRecovery(false, ReleaseEnvironmentState.WaterLevel);
        StopMovementAndDisable(Movement);
        RagdollEnvironmentState = ReleaseEnvironmentState;
        return false;
    };

    // Force the owner/controller state from the release snapshot while physics bodies are still live.
    // Never let a previous capsule overlap or stale MOVE_Swimming decide the blend path.
    const bool bForcedLandRecovery = bForceLandRagdollRecoveryOnce
        || ReleaseEnvironmentState.bForcedLandRecovery
        || ReleaseEnvironmentState.bTreatWaterAsGround;
    if (bForcedLandRecovery || !ShouldUseRagdollWaterRecoveryForState(ReleaseEnvironmentState))
    {
        return ForceLandRecovery();
    }

    if (!InOwner->RefreshWaterStateForRagdollRecovery(true, ReleaseEnvironmentState.WaterLevel))
    {
        return ForceLandRecovery();
    }

    ReleaseEnvironmentState.bShouldRecoverInWater = true;
    ReleaseEnvironmentState.bRagdollMeaningfullySubmerged = true;
    bForceLandRagdollRecoveryOnce = false;
    bLandRagdollRecoveryOverridesWater = false;
    bRagdollInWater = true;
    bRagdollRecoveryWantsSwimming = false;
    RagdollRecoverySwimLockTime = 0.0f;

    StopMovementAndSetMode(Movement, MOVE_Swimming);

    RagdollEnvironmentState = ReleaseEnvironmentState;
    return true;
}

bool UCharacterComponent::RefreshRagdollWaterStateForAnimation()
{
    if (bStreamingMovementSuspended) return bRagdollInWater || bRagdollRecoveryWantsSwimming;
    if (!IsValid(OwnerCharacter) || !IsValid(MeshComp))
    {
        return false;
    }

    const bool bNeedsRefresh = IsRagdollLikeState() || ShouldKeepSwimmingAfterWaterRagdoll();
    if (!bNeedsRefresh)
    {
        return false;
    }

    if (bLandRagdollRecoveryOverridesWater && IsRagdollLikeState())
    {
        if (RagdollEnvironmentState.bIsValid)
        {
            RagdollEnvironmentState.bIsOnGround = true;
            RagdollEnvironmentState.bForcedLandRecovery = true;
            RagdollEnvironmentState.bShouldRecoverInWater = false;
        }
        SetRagdollWaterState(false, true);
        return false;
    }

    float DetectedWaterLevel = 0.0f;
    const FCharacterRagdollEnvironmentState CurrentEnvironmentState = UpdateRagdollEnvironmentStateForRelease(DetectedWaterLevel);
    DetectedWaterLevel = CurrentEnvironmentState.WaterLevel;

    bool bActuallyInWater = false;
    if (IsRagdollLikeState())
    {
        bActuallyInWater = ShouldUseRagdollWaterRecoveryForState(CurrentEnvironmentState);
    }
    else
    {
        const bool bActorInsideWaterColumn = AWaterActor::FindWaterLevelAtLocationStrict(this, OwnerCharacter->GetActorLocation(), DetectedWaterLevel)
            || AWaterActor::FindWaterLevelAtLocationStrict(this, OwnerCharacter->GetBottomLocation(), DetectedWaterLevel);
        bActuallyInWater = bActorInsideWaterColumn && ShouldUseDirectWaterState(DetectedWaterLevel, IsValid(Movement) && Movement->MovementMode == MOVE_Swimming);
    }

    if (bActuallyInWater)
    {
        bRagdollInWater = true;
        if (!bIsRagdoll && (bGettingUp || RagdollWeight > 0.0f || RagdollRecoverySwimLockTime > 0.0f))
        {
            bRagdollRecoveryWantsSwimming = true;
        }

        // During the actual ragdoll/get-up blend, movement and animation must agree on Swimming.
        // After recovery, the short swim lock is animation-only and must not fight player input.
        if (IsValid(Movement) && IsRagdollLikeState())
        {
            StopMovementAndSetMode(Movement, MOVE_Swimming);
        }
        return true;
    }

    SetRagdollWaterState(false, true);
    return false;
}

void UCharacterComponent::SetRagdollWaterState(bool bInWater, bool bForce)
{
    if (bInWater)
    {
        bRagdollInWater = true;
        if (bIsRagdoll || bGettingUp || RagdollWeight > 0.0f)
        {
            if (!bIsRagdoll)
            {
                bRagdollRecoveryWantsSwimming = true;
            }

            StopMovementAndSetMode(Movement, MOVE_Swimming);
        }
        return;
    }

    // Overlap end can fire while detached ragdoll bodies are still submerged.  Keep the
    // water state only if a fresh physics/body probe still finds water; forced clears are
    // used right before recovery animation updates so stale Swimming cannot leak onto land.
    float CurrentWaterLevel = 0.0f;
    if (!bForce && IsRagdollLikeState() && FindRagdollWaterLevel(CurrentWaterLevel))
    {
        bRagdollInWater = true;
        return;
    }

    ClearRagdollWaterIntent();

    if (IsValid(Movement) && Movement->MovementMode == MOVE_Swimming)
    {
        Movement->StopMovementImmediately();
        if (bIsRagdoll || bGettingUp || RagdollWeight > 0.0f)
        {
            Movement->DisableMovement();
        }
        else
        {
            Movement->SetMovementMode(MOVE_Walking);
        }
    }
}



bool UCharacterComponent::IsRagdollTouchingWalkableGround(float TraceDistance, bool bCoreOnly) const
{
    if (!IsValid(OwnerCharacter) || !IsValid(MeshComp))
    {
        return false;
    }

    UWorld* World = OwnerCharacter->GetWorld();
    if (!World)
    {
        return false;
    }

    FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(CharacterRagdollGroundCheck), false, OwnerCharacter);
    AddCharacterSelfIgnore(QueryParams, OwnerCharacter.Get(), MeshComp.Get());

    FRagdollProbeLocationArray RagdollGroundProbeLocations;
    GatherRagdollProbeLocations(MeshComp, RagdollGroundProbeLocations, true, bCoreOnly);
    const float BoneTraceDistance = GetRagdollGroundTraceDistance(TraceDistance, Radius);

    for (const FVector& RagdollLocation : RagdollGroundProbeLocations)
    {
        const FVector TraceStart = GetRagdollGroundTraceStart(RagdollLocation, Radius, CharacterGravityUp(Movement.Get()));
        const FVector TraceEnd = GetRagdollGroundTraceEnd(RagdollLocation, BoneTraceDistance, CharacterGravityUp(Movement.Get()));
        if (TraceWalkableGroundByChannel(World, TraceStart, TraceEnd, Movement.Get(), QueryParams))
        {
            return true;
        }
    }

    return false;
}

void UCharacterComponent::RequestAsyncRagdollReleaseGroundTrace()
{
    if (bStreamingMovementSuspended || bRagdollReleaseGroundTraceInFlight || !IsValid(OwnerCharacter) || !IsValid(MeshComp))
    {
        return;
    }

    UWorld* World = OwnerCharacter->GetWorld();
    if (!World)
    {
        FinishAsyncRagdollReleaseGroundTrace(false);
        return;
    }

    MeshComp->UpdateComponentToWorld();

    FRagdollProbeLocationArray RagdollGroundProbeLocations;
    GatherRagdollProbeLocations(MeshComp, RagdollGroundProbeLocations, true, false);
    if (RagdollGroundProbeLocations.Num() == 0)
    {
        FinishAsyncRagdollReleaseGroundTrace(false);
        return;
    }

    // Deactivation is now gated by an async raycast batch sampled while ragdoll bodies
    // are still simulating. This avoids doing a blocking trace on the exact frame where
    // physics is disabled and also prevents a later capsule/water refresh from deciding
    // the final land-vs-water path.
    const uint32 RequestId = ++RagdollReleaseGroundTraceRequestId;
    bRagdollReleaseGroundTraceInFlight = true;
    bRagdollReleaseGroundTraceHitWalkable = false;
    bUseAsyncRagdollReleaseGroundResult = false;
    bAsyncRagdollReleaseGroundResult = false;
    PendingRagdollReleaseGroundTraceCount = RagdollGroundProbeLocations.Num();

    FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(CharacterRagdollAsyncGroundCheck), false, OwnerCharacter);
    AddCharacterSelfIgnore(QueryParams, OwnerCharacter.Get(), MeshComp.Get());

    const float BoneTraceDistance = GetRagdollGroundTraceDistance(65.0f, Radius);
    for (const FVector& RagdollLocation : RagdollGroundProbeLocations)
    {
        FTraceDelegate TraceDelegate;
        TraceDelegate.BindUObject(this, &UCharacterComponent::OnAsyncRagdollReleaseGroundTraceCompleted);

        const FTraceHandle Handle = World->AsyncLineTraceByChannel(
            EAsyncTraceType::Multi,
            GetRagdollGroundTraceStart(RagdollLocation, Radius, CharacterGravityUp(Movement.Get())),
            GetRagdollGroundTraceEnd(RagdollLocation, BoneTraceDistance, CharacterGravityUp(Movement.Get())),
            ECC_Visibility,
            QueryParams,
            FCollisionResponseParams::DefaultResponseParam,
            &TraceDelegate,
            RequestId);
        // A request rejected during scene teardown has no completion delegate.
        // Do not leave release permanently waiting for a callback that cannot run.
        if (!Handle.IsValid()) --PendingRagdollReleaseGroundTraceCount;
    }
    if (PendingRagdollReleaseGroundTraceCount == 0)
        FinishAsyncRagdollReleaseGroundTrace(false);
}

void UCharacterComponent::OnAsyncRagdollReleaseGroundTraceCompleted(const FTraceHandle& TraceHandle, FTraceDatum& TraceDatum)
{
    (void)TraceHandle;

    if (!bRagdollReleaseGroundTraceInFlight || TraceDatum.UserData != RagdollReleaseGroundTraceRequestId)
    {
        return;
    }

    for (const FHitResult& Hit : TraceDatum.OutHits)
    {
        if (!IsIgnoredWaterTraceHit(Hit) && IsRagdollWalkableGroundHit(Hit, Movement))
        {
            bRagdollReleaseGroundTraceHitWalkable = true;
            break;
        }
    }

    --PendingRagdollReleaseGroundTraceCount;
    if (bRagdollReleaseGroundTraceHitWalkable || PendingRagdollReleaseGroundTraceCount <= 0)
    {
        FinishAsyncRagdollReleaseGroundTrace(bRagdollReleaseGroundTraceHitWalkable);
    }
}

void UCharacterComponent::FinishAsyncRagdollReleaseGroundTrace(bool bWalkableGround)
{
    bRagdollReleaseGroundTraceInFlight = false;
    bRagdollReleaseGroundTraceHitWalkable = false;
    PendingRagdollReleaseGroundTraceCount = 0;

    if (bStreamingMovementSuspended || !bIsRagdoll || !IsValid(OwnerCharacter) || !IsValid(MeshComp))
    {
        return;
    }

    // Store the async result for the immediately following SetRagdollActive(false) call.
    // The result is consumed once so later animation/water refreshes cannot reuse stale ground data.
    bUseAsyncRagdollReleaseGroundResult = true;
    bAsyncRagdollReleaseGroundResult = bWalkableGround;
    SetRagdollActive(false);
}


inline float UCharacterComponent::CalculateAcceleration(const float A, const float B, const float T)
{
    return (A > B) ? FMath::Max(A - T, B) : FMath::Min(A + T, B);
}

void UCharacterComponent::ApplyMoveRightForward(ACharacterController *InOwner, const FRotator &ControlRotation, const FVector &Speed)
{
    if (!InOwner)
        return;
    const FVector Up = CharacterGravityUp(InOwner->GetCharacterMovement());
    const FVector Forward = V3DGravityMath::PlanarForward(ControlRotation.Quaternion(), Up);
    InOwner->AddMovementInput(FVector::CrossProduct(Up, Forward), Speed.X);
    InOwner->AddMovementInput(Forward, Speed.Y);
}

inline float UCharacterComponent::ClampGroundSpeed(const float MaxSpeed, const float NormalZ, const float WalkableZ)
{
    if (NormalZ >= 1.0f)
        return MaxSpeed;
    return FMath::Clamp(MaxSpeed * NormalZ * NormalZ, MaxSpeed * WalkableZ * WalkableZ, MaxSpeed);
}

FVector UCharacterComponent::GetEffectiveVelocity() const
{
    if (IsRagdollLikeState() && IsValid(MeshComp))
    {
        FVector PhysVel = MeshComp->GetPhysicsLinearVelocity(FName(BONE_HIPS));
        if (!PhysVel.ContainsNaN() && PhysVel.SizeSquared() > KINDA_SMALL_NUMBER)
        {
            return PhysVel;
        }
        PhysVel = MeshComp->GetPhysicsLinearVelocity(NAME_None);
        if (!PhysVel.ContainsNaN() && PhysVel.SizeSquared() > KINDA_SMALL_NUMBER)
        {
            return PhysVel;
        }
        const FVector CompVel = MeshComp->GetComponentVelocity();
        if (!CompVel.ContainsNaN())
        {
            return CompVel;
        }
    }
    return IsValid(OwnerCharacter) ? OwnerCharacter->GetVelocity() : FVector::ZeroVector;
}

void UCharacterComponent::ApplySurvivalImpactDamageIfNeeded(const float ImpactSpeed)
{
    if (!IsValid(OwnerCharacter) || RagdollImpactDamageCooldown > 0.0f
        || !FMath::IsFinite(ImpactSpeed) || ImpactSpeed <= RagdollResistance)
    {
        return;
    }

    UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(OwnerCharacter);
    if (!IsValid(Manager) || Manager->GetPlayMode() != EPlayMode::RealLife)
    {
        return;
    }

    // Scale damage proportionally to impact speed above RagdollResistance (cm/s).
    // Example: RagdollResistance=1000 cm/s (10 m/s); 1500 cm/s -> 20 HP, 2500 cm/s -> 60 HP, 3500 cm/s -> 100 HP.
    const float ExcessSpeed = ImpactSpeed - RagdollResistance;
    const float Damage = FMath::Max(1.0f, ExcessSpeed * 0.04f);
    if (Manager->ApplyPlayerImpactDamage(OwnerCharacter, Damage))
    {
        RagdollImpactDamageCooldown = 0.25f;
    }
}

inline FVector UCharacterComponent::CalculateImpactVelocity(const FVector &CurrentVelocity)
{
    FVector Result = (CurrentVelocity - PrevVelocity);
    PrevVelocity = CurrentVelocity;
    return Result;
}

void UCharacterComponent::UpdateRagdollVelocityHistory(float DeltaTime, const FVector& CurrentVelocity)
{
    const float SafeDeltaTime = FMath::Max(0.0f, DeltaTime);

    if (IsRagdollLikeState())
    {
        return;
    }

    FVector BestVelocity = FVector::ZeroVector;
    ConsiderInitialRagdollVelocity(BestVelocity, CurrentVelocity, CharacterGravityUp(Movement.Get()));
    if (IsValid(Movement))
    {
        ConsiderInitialRagdollVelocity(BestVelocity, Movement->Velocity, CharacterGravityUp(Movement.Get()));
        ConsiderInitialRagdollVelocity(BestVelocity, Movement->GetLastUpdateVelocity(), CharacterGravityUp(Movement.Get()));
    }

    if (ShouldPreserveCachedPreRagdollVelocity(LastPreRagdollVelocity, LastPreRagdollVelocityAge, BestVelocity))
    {
        LastPreRagdollVelocityAge += SafeDeltaTime;
        if (LastPreRagdollVelocityAge > CharacterRagdollTuning::PreRagdollVelocityGraceSeconds)
        {
            LastPreRagdollVelocity = FVector::ZeroVector;
        }
        return;
    }

    if (IsUsefulInitialRagdollVelocity(BestVelocity))
    {
        LastPreRagdollVelocity = ClampInitialRagdollVelocityForActivation(BestVelocity, CharacterGravityUp(Movement.Get()));
        LastPreRagdollVelocityAge = 0.0f;
        return;
    }

    LastPreRagdollVelocityAge += SafeDeltaTime;
    if (LastPreRagdollVelocityAge > CharacterRagdollTuning::PreRagdollVelocityGraceSeconds)
    {
        LastPreRagdollVelocity = FVector::ZeroVector;
    }
}

void UCharacterComponent::SetStreamingMovementSuspended(bool bSuspended)
{
    if (bStreamingMovementSuspended != bSuspended && IsValid(OwnerCharacter) && IsValid(OwnerCharacter->GetWorld()))
    {
        FTimerManager& Timers = OwnerCharacter->GetWorld()->GetTimerManager();
        if (bSuspended)
        {
            Timers.PauseTimer(RagdollCheckTimerHandle);
            if (bRagdollReleaseGroundTraceInFlight)
            {
                ++RagdollReleaseGroundTraceRequestId;
                bRagdollReleaseGroundTraceInFlight = false;
                PendingRagdollReleaseGroundTraceCount = 0;
                bCheckingRagdollStay = false;
            }
            bUseAsyncRagdollReleaseGroundResult = false;
        }
        else
        {
            Timers.UnPauseTimer(RagdollCheckTimerHandle);
            if (bIsRagdoll && !bCheckingRagdollStay) StartRagdollStayChecking();
        }
    }
    bStreamingMovementSuspended = bSuspended;
    if (bSuspended) ClearSwimmingSurfaceConstraintState();
    PrevVelocity = IsValid(OwnerCharacter) ? OwnerCharacter->GetVelocity() : FVector::ZeroVector;
    ImpactVelocity = FVector::ZeroVector;
    // The cached pre-impact velocity must not retain the artificial stop/resume transition.
    LastPreRagdollVelocity = FVector::ZeroVector;
    LastPreRagdollVelocityAge = TNumericLimits<float>::Max();
    HighSpeedFallElapsed = 0.0f;
    bHighSpeedFallRagdollPending = false;
}

bool UCharacterComponent::IsRagdollDamage()
{
    if (bStreamingMovementSuspended || bInvincible || ImpactVelocity.Size() <= RagdollResistance)
    {
        return false;
    }

    if (IsValid(OwnerCharacter))
    {
        if (const UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(OwnerCharacter);
            IsValid(Manager) && Manager->GetPlayMode() == EPlayMode::Creator && !Manager->IsCreativeRagdollEnabled())
        {
            return false;
        }
    }
    return true;
}

bool UCharacterComponent::ShouldEnterHighSpeedFallRagdoll() const
{
    if (!bHighSpeedFallRagdollPending || bStreamingMovementSuspended || bIsRagdoll || bGettingUp)
    {
        return false;
    }

    if (IsValid(OwnerCharacter))
    {
        if (const UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(OwnerCharacter);
            IsValid(Manager) && Manager->GetPlayMode() == EPlayMode::Creator && !Manager->IsCreativeRagdollEnabled())
        {
            return false;
        }
    }
    return true;
}

FVector UCharacterComponent::CapturePreRagdollVelocity(ACharacterController *InOwner, UCharacterMovementComponent *CharacterMovement) const
{
    FVector BestVelocity = FVector::ZeroVector;

    // Pick the strongest valid gameplay velocity instead of the first non-zero one.
    // During the impact frame CharacterMovement can already be partially damped, while
    // LastPreRagdollVelocity still contains the real velocity from the previous game tick.
    if (CharacterMovement)
    {
        ConsiderInitialRagdollVelocity(BestVelocity, CharacterMovement->Velocity, CharacterGravityUp(Movement.Get()));
        ConsiderInitialRagdollVelocity(BestVelocity, CharacterMovement->GetLastUpdateVelocity(), CharacterGravityUp(Movement.Get()));
    }

    if (InOwner)
    {
        ConsiderInitialRagdollVelocity(BestVelocity, InOwner->GetVelocity(), CharacterGravityUp(Movement.Get()));
    }

    if (LastPreRagdollVelocityAge <= CharacterRagdollTuning::PreRagdollVelocityGraceSeconds)
    {
        ConsiderInitialRagdollVelocity(BestVelocity, LastPreRagdollVelocity, CharacterGravityUp(Movement.Get()));
    }

    // PrevVelocity is the last value used by impact detection. It is a fallback only,
    // but considering the largest valid candidate prevents a low same-frame value from
    // making the ragdoll appear to stop at activation.
    ConsiderInitialRagdollVelocity(BestVelocity, PrevVelocity, CharacterGravityUp(Movement.Get()));

    return ClampInitialRagdollVelocityForActivation(BestVelocity, CharacterGravityUp(Movement.Get()));
}

FVector UCharacterComponent::GetInitialRagdollActivationVelocity(ACharacterController *InOwner, UCharacterMovementComponent *CharacterMovement, USkeletalMeshComponent *SkeletalMesh) const
{
    (void)SkeletalMesh;
    return CapturePreRagdollVelocity(InOwner, CharacterMovement);
}

void UCharacterComponent::ApplyInitialRagdollVelocity(USkeletalMeshComponent *SkeletalMesh, const FVector &InitialVelocity) const
{
    if (!IsValid(SkeletalMesh))
    {
        return;
    }

    const FVector SafeInitialVelocity = ClampInitialRagdollVelocityForActivation(InitialVelocity, CharacterGravityUp(Movement.Get()));
    // Animation-driven bodies can retain very large relative velocities when a hidden
    // mesh refreshes. A common delta only fixes the mean and preserves that energy.
    // Start EVERY body with the captured gameplay velocity, including a stationary
    // activation. Subsequent contacts/constraints generate the physical tumble.
    SkeletalMesh->SetAllPhysicsLinearVelocity(SafeInitialVelocity, false);
    // Start with zero artificial angular velocity on frame 0 so ragdoll entry never rotational-snaps;
    // organic tumble builds smoothly through contacts and Euphoria reflexes as physics blends in.
    SkeletalMesh->SetAllPhysicsAngularVelocityInRadians(FVector::ZeroVector, false);
    SkeletalMesh->WakeAllRigidBodies();
}

void UCharacterComponent::UpdateDynamicCameraLag(const float DeltaTime)
{
    if (!IsValid(OwnerCharacter) || !IsValid(SpringArm))
    {
        return;
    }

    if (RagdollPostPhysicsTick.IsTickFunctionRegistered())
    {
        RagdollPostPhysicsTick.SetTickFunctionEnable(bIsRagdoll);
    }

    // Tick SpringArm in TG_PostUpdateWork so it always reads the TG_PostPhysics ragdoll anchor on frame N.
    if (SpringArm->PrimaryComponentTick.TickGroup != TG_PostUpdateWork)
    {
        SpringArm->PrimaryComponentTick.TickGroup = TG_PostUpdateWork;
    }

    const float SafeDt = FMath::IsFinite(DeltaTime) ? FMath::Clamp(DeltaTime, 0.0f, 0.1f) : 0.0f;
    const bool bFirstPerson = OwnerCharacter->IsFirstPersonMode();

    // Keep rotation lag disabled so fast camera spins never hit RInterpTo's +/-180 deg shortest-path reversal.
    SpringArm->bEnableCameraRotationLag = false;
    SpringArm->bUseCameraLagSubstepping = true;
    SpringArm->CameraLagMaxTimeStep = 1.0f / 120.0f;
    SpringArm->bDoCollisionTest = !bFirstPerson;

    if (bFirstPerson)
    {
        RagdollCameraExitLagRemaining = 0.0f;
        SpringArm->bEnableCameraLag = false;
        SpringArm->CameraLagMaxDistance = 0.0f;
        return;
    }

    if (bIsRagdoll)
    {
        RagdollCameraExitLagRemaining = 0.35f;
        if (!SpringArm->bEnableCameraLag)
        {
            SpringArm->CameraLagSpeed = 12.0f;
        }
        SpringArm->bEnableCameraLag = true;
        SpringArm->CameraLagSpeed = (SafeDt > 0.0f)
            ? FMath::FInterpTo(SpringArm->CameraLagSpeed, 12.0f, SafeDt, 6.0f)
            : 12.0f;
        SpringArm->CameraLagMaxDistance = CharacterRagdollTuning::RagdollThirdPersonCameraMaxLagDistance;
        return;
    }

    if (RagdollCameraExitLagRemaining > 0.0f && SafeDt > 0.0f)
    {
        // Ramp positional lag speed smoothly up before turning off so exiting ragdoll never snaps the camera.
        RagdollCameraExitLagRemaining = FMath::Max(0.0f, RagdollCameraExitLagRemaining - SafeDt);
        SpringArm->bEnableCameraLag = true;
        SpringArm->CameraLagSpeed = FMath::FInterpTo(SpringArm->CameraLagSpeed, 45.0f, SafeDt, 10.0f);
        SpringArm->CameraLagMaxDistance = CharacterRagdollTuning::RagdollThirdPersonCameraMaxLagDistance;
        return;
    }

    SpringArm->bEnableCameraLag = false;
    SpringArm->CameraLagMaxDistance = 0.0f;
}

void UCharacterComponent::BeginRagdollCapsuleCollisionIsolation()
{
    if (!IsValid(OwnerCharacter))
    {
        return;
    }

    UCapsuleComponent* Capsule = OwnerCharacter->GetCapsuleComponent();
    if (!IsValid(Capsule))
    {
        return;
    }

    if (!bSavedRagdollCapsuleCollisionState)
    {
        SavedRagdollCapsuleCollisionEnabled = Capsule->GetCollisionEnabled();
        bSavedRagdollCapsuleGenerateOverlapEvents = Capsule->GetGenerateOverlapEvents();
        bSavedRagdollCapsuleCollisionState = true;
    }

    // During active ragdoll the skeletal mesh is the authoritative physics body.
    // Leaving the character capsule colliding while it is moved as a camera anchor can
    // push the ragdoll bodies, causing over-speed, hitching, and spring-arm collision pops.
    Capsule->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    Capsule->SetGenerateOverlapEvents(false);
}

void UCharacterComponent::RestoreRagdollCapsuleCollision()
{
    if (!bSavedRagdollCapsuleCollisionState)
    {
        return;
    }

    if (IsValid(OwnerCharacter))
    {
        if (UCapsuleComponent* Capsule = OwnerCharacter->GetCapsuleComponent())
        {
            Capsule->SetCollisionEnabled(SavedRagdollCapsuleCollisionEnabled);
            Capsule->SetGenerateOverlapEvents(bSavedRagdollCapsuleGenerateOverlapEvents);
        }
    }

    bSavedRagdollCapsuleCollisionState = false;
}

void UCharacterComponent::ActiveRagdoll(ACharacterController *InOwner, USkeletalMeshComponent *SkeletalMesh)
{
    if (!IsValid(InOwner) || !IsValid(SkeletalMesh))
        return;

    // This is a state transition, not a per-frame synchronization point. Drain
    // animation before changing the graph's state and the ownership of its bones.
    SkeletalMesh->HandleExistingParallelEvaluationTask(true, true);
    if (!IsValid(InOwner) || !IsValid(SkeletalMesh)) return;
    UCharacterMovementComponent* CharacterMovement = InOwner->GetCharacterMovement();
    const FVector InitialRagdollVelocity = GetInitialRagdollActivationVelocity(InOwner, CharacterMovement, SkeletalMesh);
    LastPreRagdollVelocity = InitialRagdollVelocity;
    LastPreRagdollVelocityAge = 0.0f;
    const bool bKeepWaterIntent = bRagdollInWater || bRagdollRecoveryWantsSwimming;
    const FRotator ActorRotationBeforeRagdoll = GravityUpright(InOwner->GetActorRotation(), Movement.Get());

    // If a new ragdoll starts during a land/water recovery blend, discard that recovery state.
    // The new ragdoll must start with a fresh physics pose and full ragdoll weight.
    ResetRagdollRecoveryState(bKeepWaterIntent);
    RagdollPrePhysicsActorRotation = ActorRotationBeforeRagdoll;
    bHasRagdollPrePhysicsActorRotation = true;

    bGettingUp = false;
    RagdollActiveTime = 0.0f;
    RagdollWeight = CharacterConstants::MaxRagdollWeight;
    bRagdollRecoveryWantsSwimming = false;
    bRagdollInWater = bKeepWaterIntent;

    // Capture the exact pre-ragdoll animated bone transforms BEFORE updating anim state or waking physics,
    // so every rigid body initializes at 0.0 cm / 0.0 deg offset from the rendered frame.
    SkeletalMesh->RefreshBoneTransforms();

    if (CharacterMovement)
    {
        if (bRagdollInWater)
        {
            StopMovementAndSetMode(CharacterMovement, MOVE_Swimming);
        }
        else
        {
            CharacterMovement->DisableMovement();
        }
    }

    BeginRagdollCapsuleCollisionIsolation();
    FActorHelper::DetachParent(SkeletalMesh, FDetachmentTransformRules::KeepWorldTransform);
    // The mesh participates in world physics only while ragdoll is active. Normal character
    // collision belongs to the capsule; using the Ragdoll profile outside this window lets the
    // skeletal bodies fight the capsule and nearby overlap volumes.
    SkeletalMesh->SetCollisionProfileName(RAGDOLL);
    SkeletalMesh->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
    SkeletalMesh->SetGenerateOverlapEvents(true);
    const float ActivationDownSpeed = static_cast<float>(-FVector::DotProduct(InitialRagdollVelocity, CharacterGravityUp(Movement.Get())));
    const bool bEnteredFromFall = !bRagdollInWater
        && (ActivationDownSpeed > 250.0f || (IsValid(Movement.Get()) && Movement->IsFalling()));
    // Start ALL bodies (including pelvis) at 0.0 physics blend weight synced to the exact animated pose,
    // then ramp pelvis (0.15s) and limbs (0.35s/0.70s) smoothly in UpdateEuphoriaActiveRagdoll.
    UCharacterFunctionLibrary::BlendRagdoll(
        *SkeletalMesh,
        0.0f,
        -1.0f,
        false);
    if (UCharacterAnimInstance* CharacterAnimInst = Cast<UCharacterAnimInstance>(SkeletalMesh->GetAnimInstance()))
    {
        CharacterAnimInst->RefreshCharacterAnimationState(0.0f);
    }
    UCharacterFunctionLibrary::PrepareHairForRagdoll(*SkeletalMesh, InitialRagdollVelocity);
    ApplyInitialRagdollVelocity(SkeletalMesh, InitialRagdollVelocity);
    EuphoriaRagdollState.Reset();
    EuphoriaRagdollState.bInitialized = true;
    EuphoriaRagdollState.bEnteredFromFall = bEnteredFromFall;
    EuphoriaRagdollState.FallEntryBlendAlpha = 0.0f;
    EuphoriaRagdollState.SmoothedAirborneAlpha = 0.0f;
    EuphoriaRagdollState.FallFlailBlendAlpha = 0.0f;
    EuphoriaRagdollState.SmoothedVitality = 1.0f;
    EuphoriaRagdollState.PrevCoreVelocity = InitialRagdollVelocity;
    EuphoriaRagdollState.MotionPhase = static_cast<float>(GetTypeHash(InOwner) & 0xFF) * 0.025f;
    PrevRagdollVelocity = InitialRagdollVelocity;
    bHasPrevRagdollVelocity = true;
    RagdollImpactDamageCooldown = FMath::Max(RagdollImpactDamageCooldown, 0.2f);
}

static void RebaseRecoverySnapshot(UAnimInstance* Anim, USkeletalMeshComponent* Mesh,
    const FTransform& PreviousMeshWorld)
{
    if (!IsValid(Anim) || !IsValid(Mesh)) return;
    check(IsInGameThread());
    const TWeakObjectPtr<USkeletalMesh> OriginalAsset(Mesh->GetSkeletalMeshAsset());
    if (!OriginalAsset.IsValid()) return;
    // A Blueprint snapshot node can read this array on the animation worker. Finish that
    // evaluation before replacing its storage; never race a per-frame root rebase with it.
    Mesh->HandleExistingParallelEvaluationTask(true, true);
    // Completing parallel evaluation can run Blueprint notifies that replace the mesh or its asset.
    const USkeletalMesh* Asset = OriginalAsset.Get();
    if (!Asset || !IsValid(Anim) || !IsValid(Mesh) || Mesh->GetAnimInstance() != Anim
        || Mesh->GetSkeletalMeshAsset() != Asset) return;
    const FPoseSnapshot* Saved = Anim->GetPoseSnapshot(CharacterRagdollTuning::PoseSnapshotName);
    if (!Saved || !Saved->bIsValid) return;
    FPoseSnapshot Rebased = *Saved;
    const FReferenceSkeleton& Ref = Asset->GetRefSkeleton();
    TArray<FTransform> LocalPose = Ref.GetRefBonePose();
    TArray<int32> Parents;
    Parents.Reserve(LocalPose.Num());
    for (int32 Bone = 0; Bone < LocalPose.Num(); ++Bone)
        Parents.Add(Ref.GetParentIndex(Bone));

    const int32 Count = FMath::Min(Rebased.BoneNames.Num(), Rebased.LocalTransforms.Num());
    for (int32 I = 0; I < Count; ++I)
    {
        const int32 BoneIndex = Ref.FindBoneIndex(Rebased.BoneNames[I]);
        if (LocalPose.IsValidIndex(BoneIndex)) LocalPose[BoneIndex] = Rebased.LocalTransforms[I];
    }
    // ABP_Humanoid blends this snapshot in local space, as does the native water
    // blend. Both must receive a canonical root and a pelvis near the release capsule.
    if (!RagdollRecoveryMath::RebasePose(LocalPose, Parents, Ref.GetRefBonePose(),
        Ref.FindBoneIndex(FName(BONE_HIPS)), PreviousMeshWorld, Mesh->GetComponentTransform())) return;
    for (int32 I = 0; I < Count; ++I)
    {
        const int32 BoneIndex = Ref.FindBoneIndex(Rebased.BoneNames[I]);
        if (LocalPose.IsValidIndex(BoneIndex)) Rebased.LocalTransforms[I] = LocalPose[BoneIndex];
    }
    Anim->AddPoseSnapshot(CharacterRagdollTuning::PoseSnapshotName) = MoveTemp(Rebased);
}

void UCharacterComponent::DeactiveRagdoll(ACharacterController *InOwner, USkeletalMeshComponent *SkeletalMesh, const FCharacterRagdollEnvironmentState &InReleaseEnvironmentState)
{
    if (!IsValid(InOwner) || !IsValid(SkeletalMesh))
        return;

    SkeletalMesh->HandleExistingParallelEvaluationTask(true, true);
    if (!IsValid(InOwner) || !IsValid(SkeletalMesh)) return;

    UAnimInstance *AnimInst = SkeletalMesh->GetAnimInstance();
    if (!IsValid(AnimInst))
        return;

    CapturedMeshLocation = UCharacterFunctionLibrary::GetBoneLocation(*SkeletalMesh, BONE_HIPS);
    CapturedMeshRotation = UCharacterFunctionLibrary::GetBoneRotation(*SkeletalMesh, BONE_HIPS);
    bIsLieOnBack = CheckIfLieOnBack(SkeletalMesh);
    const FRotator CurrentActorYaw = GravityUpright(InOwner->GetActorRotation(), Movement.Get());
    const FRotator CurrentPoseRecoveryRotation = GetMeshForwardRotation(bIsLieOnBack, SkeletalMesh, CurrentActorYaw);
    ActorTargetRotation = CurrentPoseRecoveryRotation;

    const FTransform SnapshotMeshWorld = SkeletalMesh->GetComponentTransform();
    AnimInst->SavePoseSnapshot(CharacterRagdollTuning::PoseSnapshotName);

    // This state was captured and applied to the controller while the ragdoll bodies were still
    // simulating. Do not re-probe after bIsRagdoll is already false; that path can read sticky
    // recovery flags and make a dry release look like a swimming release.
    FCharacterRagdollEnvironmentState ReleaseEnvironmentState = InReleaseEnvironmentState.bIsValid
        ? InReleaseEnvironmentState
        : UpdateRagdollEnvironmentStateForRelease(0.0f);

    const bool bForceLandRecovery = bForceLandRagdollRecoveryOnce || ReleaseEnvironmentState.bForcedLandRecovery || ReleaseEnvironmentState.bTreatWaterAsGround;
    if (bForceLandRecovery)
    {
        ReleaseEnvironmentState.bForcedLandRecovery = true;
        ReleaseEnvironmentState.bShouldRecoverInWater = false;
    }
    RagdollEnvironmentState = ReleaseEnvironmentState;

    const bool bAppliedRecoverInWater = ApplyRagdollReleaseEnvironmentStateToOwner(InOwner, ReleaseEnvironmentState);
    const bool bShouldRecoverInWater = !bForceLandRecovery && bAppliedRecoverInWater;
    bLandRagdollRecoveryOverridesWater = bForceLandRecovery;
    bForceLandRagdollRecoveryOnce = false;

    if (bShouldRecoverInWater)
    {
        const FRotator RecoveryRotation = CurrentActorYaw;
        bool bCapsuleFits = false;
        const FVector RecoveryLocation = ResolveRagdollRecoveryGroundPenetration(
            GetWaterRagdollRecoveryActorLocation(CapturedMeshLocation, RecoveryRotation), &bCapsuleFits);
        if (!bCapsuleFits)
        {
            if (HandleRagdollStuckReleaseFailure(CapturedMeshLocation))
            {
                return;
            }
            bIsRagdoll = true;
            bGettingUp = false;
            bCheckingRagdollStay = false;
            StartRagdollStayChecking();
            return;
        }
        ResetRagdollStuckState();
        bGettingUp = true;
        bLandRagdollRecoveryOverridesWater = false;
        bRagdollRecoveryWantsSwimming = true;
        bRagdollInWater = true;
        RagdollWeight = CharacterRagdollTuning::MaxBlendWeight;
        GetUpActiveTime = 0.0f;
        WaterRagdollRecoveryElapsed = 0.0f;

        SkeletalMesh->SetCollisionProfileName(TEXT("CharacterMesh"));
        UCharacterFunctionLibrary::DisableRagdollPhysicsButKeepSecondary(*SkeletalMesh);
        SkeletalMesh->SetGenerateOverlapEvents(false);
        // Establish one capsule frame at the release pelvis, then keep it fixed. The rebased
        // snapshot preserves every visible bone; spring-arm lag smooths the camera anchor.
        InOwner->SetActorLocationAndRotation(RecoveryLocation, RecoveryRotation,
            false, nullptr, ETeleportType::TeleportPhysics);
        if (SkeletalMesh->GetAttachParent() != InOwner->GetCapsuleComponent())
            FActorHelper::AttachParent(SkeletalMesh, InOwner->GetCapsuleComponent(), FAttachmentTransformRules::KeepWorldTransform);
        SetSkeletalMeshLocationAndRotation(SkeletalMesh,
            CharacterRagdollTuning::MeshRecoveryRelativeLocation, CharacterRagdollTuning::MeshRecoveryRelativeRotation);
        SkeletalMesh->UpdateComponentToWorld();
        RebaseRecoverySnapshot(AnimInst, SkeletalMesh, SnapshotMeshWorld);
        // Keep capsule collision isolated through the blend; Finalize restores it once.
        SkeletalMesh->SetVisibility(true, true);

        if (UCharacterMovementComponent* CharacterMovement = InOwner->GetCharacterMovement())
        {
            StopMovementAndSetMode(CharacterMovement, MOVE_Swimming);
        }
    }
    else
    {
        ClearRagdollWaterIntent();
        WaterRagdollRecoveryElapsed = 0.0f;

        const FVector DesiredRecoveryLocation = GetRagdollRecoveryActorLocationFromHips(CapturedMeshLocation);
        bool bCapsuleFits = false;
        const FVector SafeRecoveryLocation = ResolveRagdollRecoveryGroundPenetration(DesiredRecoveryLocation, &bCapsuleFits);
        if (!bCapsuleFits)
        {
            if (HandleRagdollStuckReleaseFailure(CapturedMeshLocation))
            {
                return;
            }
            bIsRagdoll = true;
            bGettingUp = false;
            bCheckingRagdollStay = false;
            StartRagdollStayChecking();
            return;
        }
        ResetRagdollStuckState();
        InOwner->SetActorLocationAndRotation(
            SafeRecoveryLocation,
            CurrentPoseRecoveryRotation,
            false,
            nullptr,
            ETeleportType::TeleportPhysics);

        SkeletalMesh->SetCollisionProfileName(TEXT("CharacterMesh"));
        UCharacterFunctionLibrary::DisableRagdollPhysicsButKeepSecondary(*SkeletalMesh);
        SkeletalMesh->SetGenerateOverlapEvents(false);
        RestoreRagdollCapsuleCollision();
        FActorHelper::AttachParent(SkeletalMesh, InOwner->GetCapsuleComponent(), FAttachmentTransformRules::KeepWorldTransform);
        SetSkeletalMeshLocationAndRotation(SkeletalMesh, CharacterRagdollTuning::MeshRecoveryRelativeLocation, CharacterRagdollTuning::MeshRecoveryRelativeRotation);
        SkeletalMesh->UpdateComponentToWorld();
        RebaseRecoverySnapshot(AnimInst, SkeletalMesh, SnapshotMeshWorld);
        SkeletalMesh->SetVisibility(true, true);

        bGettingUp = true;
        GetUpActiveTime = 0.0f;

        if (UCharacterMovementComponent* CharacterMovement = InOwner->GetCharacterMovement())
        {
            StopMovementAndDisable(CharacterMovement);
        }
    }

    // Push the just-mutated component state into the AnimInstance before the graph evaluates.
    // This avoids a one-frame stale bIsRagdoll/bIsGettingUp/bIsSwimming state when ragdoll
    // deactivation happens from the game-update callback instead of the skeletal mesh tick.
    if (UCharacterAnimInstance* CharacterAnimInst = Cast<UCharacterAnimInstance>(AnimInst))
    {
        CharacterAnimInst->RefreshCharacterAnimationState(0.0f);
    }

    // UpdateAnimation will run NativeUpdateAnimation before the Blueprint graph reads the
    // variables. Calling BlueprintUpdateAnimation first can expose the previous frame's
    // stale bIsSwimming value.
    AnimInst->UpdateAnimation(0.0f, false);
    SkeletalMesh->RefreshBoneTransforms();
    // Commit the first rebased pose before rendering the reattached component.
    SkeletalMesh->HandleExistingParallelEvaluationTask(true, true);
    SkeletalMesh->UpdateComponentToWorld();
}

void UCharacterComponent::FinalizeRagdollRecovery(ACharacterController *InOwner, USkeletalMeshComponent *SkeletalMesh)
{
    if (!InOwner || !SkeletalMesh)
        return;


    FCharacterRagdollEnvironmentState RecoveryEnvironmentState = UpdateRagdollEnvironmentStateForRelease(RagdollEnvironmentState.WaterLevel);
    float ResumeWaterLevel = RecoveryEnvironmentState.WaterLevel;
    const bool bActorStillInsideWaterColumn = AWaterActor::FindWaterLevelAtLocationStrict(this, InOwner->GetActorLocation(), ResumeWaterLevel)
        || AWaterActor::FindWaterLevelAtLocationStrict(this, InOwner->GetBottomLocation(), ResumeWaterLevel);
    const bool bActorStillInWater = bActorStillInsideWaterColumn && ShouldUseDirectWaterState(ResumeWaterLevel, IsValid(Movement) && Movement->MovementMode == MOVE_Swimming);
    const bool bRecoveryPoseInWater = !RecoveryEnvironmentState.bForcedLandRecovery
        && !RecoveryEnvironmentState.bTreatWaterAsGround
        && (RecoveryEnvironmentState.bShouldRecoverInWater || RecoveryEnvironmentState.bRagdollMeaningfullySubmerged || bActorStillInWater);
    const bool bShouldResumeSwimming = InOwner->RefreshWaterStateForRagdollRecovery(bRecoveryPoseInWater, ResumeWaterLevel);

    if (!bShouldResumeSwimming)
    {
        ClearRagdollWaterIntent();
    }

    SkeletalMesh->SetCollisionProfileName(TEXT("CharacterMesh"));
    UCharacterFunctionLibrary::DisableRagdollPhysicsButKeepSecondary(*SkeletalMesh);
    SkeletalMesh->SetGenerateOverlapEvents(false);
    FActorHelper::AttachParent(SkeletalMesh, InOwner->GetCapsuleComponent(), FAttachmentTransformRules::KeepWorldTransform);
    SetSkeletalMeshLocationAndRotation(SkeletalMesh, CharacterRagdollTuning::MeshRecoveryRelativeLocation, CharacterRagdollTuning::MeshRecoveryRelativeRotation);
    SkeletalMesh->SetVisibility(true, true);

    RagdollWeight = 0.0f;
    bGettingUp = false;
    bLandRagdollRecoveryOverridesWater = false;
    GetUpActiveTime = 0.0f;
    RagdollActiveTime = 0.0f;
    EuphoriaRagdollState.Reset();
    RagdollLowSpeedTime = 0.0f;
    WaterRagdollRecoveryElapsed = 0.0f;
    RagdollRecoverySwimLockTime = bShouldResumeSwimming ? FMath::Max(0.0f, CharacterRagdollTuning::WaterSwimLockAfterRecovery) : 0.0f;
    bRagdollRecoveryWantsSwimming = false;
    bRagdollInWater = bShouldResumeSwimming;

    RestoreRagdollCapsuleCollision();

    if (!bShouldResumeSwimming)
    {
        const FVector SafeFinalLocation = ResolveRagdollRecoveryGroundPenetration(InOwner->GetActorLocation());
        if (!SafeFinalLocation.Equals(InOwner->GetActorLocation(), KINDA_SMALL_NUMBER))
        {
            InOwner->SetActorLocation(SafeFinalLocation, false, nullptr, ETeleportType::TeleportPhysics);
        }
    }

    if (UCharacterMovementComponent* CharacterMovement = InOwner->GetCharacterMovement())
    {
        CharacterMovement->StopMovementImmediately();
        CharacterMovement->ConsumeInputVector();
        if (bShouldResumeSwimming)
        {
            CharacterMovement->SetMovementMode(MOVE_Swimming);
        }
        else
        {
            SetMovementModeAfterRagdollRecovery(CharacterMovement, RecoveryEnvironmentState);
        }
    }

    RagdollPrePhysicsActorRotation = FRotator::ZeroRotator;
    bHasRagdollPrePhysicsActorRotation = false;

    ResetMovementState();

    if (UCharacterAnimInstance* CharacterAnimInst = Cast<UCharacterAnimInstance>(SkeletalMesh->GetAnimInstance()))
    {
        CharacterAnimInst->RefreshCharacterAnimationState(0.0f);
    }
    SkeletalMesh->UpdateComponentToWorld();

    InOwner->RestoreControlAfterRagdollRecovery();
}

void UCharacterComponent::SetRagdollActive(bool bActive)
{
    if (!IsValid(OwnerCharacter) || !IsValid(MeshComp) || bStreamingMovementSuspended)
        return;

    if (bActive)
    {
        // Respect the Creative mode ragdoll game rule: when disabled, Creative characters never enter ragdoll.
        if (const UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(OwnerCharacter);
            IsValid(Manager) && Manager->GetPlayMode() == EPlayMode::Creator && !Manager->IsCreativeRagdollEnabled())
        {
            return;
        }

        // Do not reinitialize a live ragdoll or reset its physical momentum.
        if (bIsRagdoll) return;
        // In first person OwnerNoSee does not stop animation evaluation. Finish its
        // outstanding work before changing body ownership, collision or blend state.
        MeshComp->HandleExistingParallelEvaluationTask(true, true);
        FString InvalidReason;
        if (!UCharacterFunctionLibrary::ValidateRagdollActivation(*MeshComp, InvalidReason))
        {
            const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
            if (LastRagdollSafetyWarningTime < 0.0 || Now - LastRagdollSafetyWarningTime >= 1.0)
            {
                UE_LOG(LogTemp, Warning, TEXT("RagdollSafety: activation rejected. Actor=%s Mesh=%s FirstPerson=%d Reason=%s"),
                    *GetNameSafe(OwnerCharacter), *GetNameSafe(MeshComp->GetSkeletalMeshAsset()),
                    OwnerCharacter->IsFirstPersonMode(), *InvalidReason);
                LastRagdollSafetyWarningTime = Now;
            }
            return;
        }
        // Cache the last gameplay velocity before bIsRagdoll changes branch state.
        LastPreRagdollVelocity = CapturePreRagdollVelocity(OwnerCharacter, OwnerCharacter->GetCharacterMovement());
        LastPreRagdollVelocityAge = LastPreRagdollVelocity.IsNearlyZero() ? TNumericLimits<float>::Max() : 0.0f;
        bIsRagdoll = true;
        if (OwnerCharacter->IsLocallyControlled())
        {
            if (UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(OwnerCharacter);
                IsValid(Manager) && Manager->IsPlacementAimActive())
            {
                Manager->SetPlacementAimActive(false);
            }
        }
        float DetectedActivationWaterLevel = 0.0f;
        const bool bActivationPoseInWater = RefreshRagdollWaterDetection(&DetectedActivationWaterLevel);
        if (!bActivationPoseInWater)
        {
            ClearRagdollWaterIntent();
        }
        ActiveRagdoll(OwnerCharacter, MeshComp);
        StartRagdollStayChecking();
    }
    else
    {
        if (!bIsRagdoll)
        {
            // A repeated deactivate request during get-up/recovery should not restart the recovery path.
            return;
        }

        // Capture the final ground state through an async raycast batch before disabling physics.
        // The callback re-enters this branch with a one-shot cached result, so the expensive
        // ground decision is never made from the already-attached capsule or stale movement mode.
        if (!bUseAsyncRagdollReleaseGroundResult)
        {
            RequestAsyncRagdollReleaseGroundTrace();
            return;
        }

        const bool bAsyncGroundResult = bAsyncRagdollReleaseGroundResult;
        bUseAsyncRagdollReleaseGroundResult = false;
        bAsyncRagdollReleaseGroundResult = false;

        // Capture and apply the final release state while physics bodies are still simulating.
        // This is the important ordering: ragdoll-position state probe -> async ground result
        // -> controller state update -> disable physics / start blend-out.
        MeshComp->UpdateComponentToWorld();
        FCharacterRagdollEnvironmentState ReleaseEnvironmentState = UpdateRagdollEnvironmentStateForRelease(0.0f, true, bAsyncGroundResult);
        const bool bHasStableReleaseSupport = ReleaseEnvironmentState.bIsOnGround || ShouldUseRagdollWaterRecoveryForState(ReleaseEnvironmentState);
        if (!bHasStableReleaseSupport)
        {
            const FVector CurrentHipsLocation = UCharacterFunctionLibrary::GetBoneLocation(*MeshComp, BONE_HIPS);
            const FVector StuckRef = CurrentHipsLocation.ContainsNaN() ? OwnerCharacter->GetActorLocation() : CurrentHipsLocation;
            if (HandleRagdollStuckReleaseFailure(StuckRef))
            {
                return;
            }
            // Neither walkable ground nor a stable water-recovery pose was confirmed.
            // Keep physics active and retry the low-speed confirmation instead of
            // starting a land get-up blend from an airborne/noisy release frame.
            bCheckingRagdollStay = false;
            StartRagdollStayChecking();
            return;
        }

        const bool bForceLandRecovery = ReleaseEnvironmentState.bTreatWaterAsGround || ReleaseEnvironmentState.bForcedLandRecovery;
        if (bForceLandRecovery)
        {
            ReleaseEnvironmentState.bForcedLandRecovery = true;
            ReleaseEnvironmentState.bShouldRecoverInWater = false;
            bForceLandRagdollRecoveryOnce = true;
        }

        ApplyRagdollReleaseEnvironmentStateToOwner(OwnerCharacter, ReleaseEnvironmentState);

        bIsRagdoll = false;
        DeactiveRagdoll(OwnerCharacter, MeshComp, ReleaseEnvironmentState);
    }
}

float UCharacterComponent::GetRecoveryPoseBlendWeight() const
{
    if (bIsRagdoll || !bGettingUp) return 0.0f;
    if (bRagdollRecoveryWantsSwimming || bRagdollInWater)
        return FMath::Clamp(RagdollWeight, 0.0f, 1.0f);
    // Hold the captured ragdoll pose briefly, then smoothly blend into the lying GetUp
    // start pose with a C2 quintic curve so there is zero abrupt snapping.
    const float BlendElapsed = FMath::Max(0.0f, GetUpActiveTime - CharacterRagdollTuning::LandRecoveryPoseHoldDuration);
    return 1.0f - RagdollRecoveryMath::RecoveryAlpha(BlendElapsed, CharacterRagdollTuning::LandRecoveryPoseBlendDuration);
}

void UCharacterComponent::UpdateRagdoll(const float DeltaTime, ACharacterController *InOwner, USkeletalMeshComponent *SkeletalMesh)
{
    if (!IsValid(InOwner) || !IsValid(SkeletalMesh))
        return;

    if (bIsRagdoll)
    {
        if (UCharacterMovementComponent* CharacterMovement = InOwner->GetCharacterMovement())
        {
            if (bRagdollInWater || bRagdollRecoveryWantsSwimming)
            {
                StopMovementAndSetMode(CharacterMovement, MOVE_Swimming);
            }
            else
            {
                CharacterMovement->DisableMovement();
            }
        }

        bIsLieOnBack = CheckIfLieOnBack(SkeletalMesh);
        const bool bUseStableWaterYaw = bHasRagdollPrePhysicsActorRotation
            && (bRagdollInWater || bRagdollRecoveryWantsSwimming || RagdollEnvironmentState.bShouldRecoverInWater || RagdollEnvironmentState.bIsInWater);
        if (bUseStableWaterYaw)
        {
            const FRotator CurrentActorYaw = GravityUpright(InOwner->GetActorRotation(), Movement.Get());
            const FRotator DesiredStableYaw = GravityUpright(RagdollPrePhysicsActorRotation, Movement.Get());
            const float YawBlendSpeed = FMath::Max(0.0f, CharacterRagdollTuning::WaterStableYawBlendSpeed);
            ActorTargetRotation = YawBlendSpeed > KINDA_SMALL_NUMBER
                ? FMath::RInterpTo(CurrentActorYaw, DesiredStableYaw, DeltaTime, YawBlendSpeed)
                : DesiredStableYaw;
            ActorTargetRotation = GravityUpright(ActorTargetRotation, Movement.Get());
        }
        else
        {
            ActorTargetRotation = GetMeshForwardRotation(bIsLieOnBack, SkeletalMesh, InOwner->GetActorRotation());
        }
        // Actor location is synced in TG_PostPhysics (SyncRagdollCameraAnchorPostPhysics) right after
        // ragdoll simulation and before SpringArm (TG_PostUpdateWork) to eliminate 1-frame camera stutter.
        if (!RagdollPostPhysicsTick.IsTickFunctionRegistered())
        {
            const FVector Location = GetRagdollRecoveryActorLocationFromHips(UCharacterFunctionLibrary::GetBoneLocation(*SkeletalMesh, BONE_HIPS));
            if (!Location.ContainsNaN())
            {
                InOwner->SetActorLocation(Location, false, nullptr, ETeleportType::TeleportPhysics);
            }
        }
        // Drive Euphoria-style active ragdoll muscle tone & fall-bracing reflexes.
        RagdollActiveTime += FMath::Max(0.0f, DeltaTime);
        const float VitalityAlpha = bRagdollInWater ? 0.55f : 1.0f;
        const FVector GravityUp = IsValid(Movement) ? -Movement->GetGravityDirection() : FVector::UpVector;
        UCharacterFunctionLibrary::UpdateEuphoriaActiveRagdoll(*SkeletalMesh, GravityUp, VitalityAlpha, DeltaTime, &EuphoriaRagdollState);

        TickStuckRagdollRecovery(DeltaTime, InOwner, SkeletalMesh);

    }
    else if (bGettingUp || RagdollWeight > 0.0f)
    {
        if (bRagdollRecoveryWantsSwimming || bRagdollInWater)
        {
            bGettingUp = true;
            GetUpActiveTime += DeltaTime;
            WaterRagdollRecoveryElapsed += DeltaTime;

            const float SafeBlendDuration = FMath::Max(0.1f, CharacterRagdollTuning::WaterTransformBlendDuration);
            const float RawAlpha = FMath::Clamp(WaterRagdollRecoveryElapsed / SafeBlendDuration, 0.0f, 1.0f);
            const float SmoothAlpha = RagdollRecoveryMath::RecoveryAlpha(WaterRagdollRecoveryElapsed, SafeBlendDuration);
            // Pose blend nodes clamp to [0,1]. The land get-up countdown starts at 3 and must
            // never be used as a water pose alpha, or most of the transition remains at 1.
            RagdollWeight = 1.0f - SmoothAlpha;

            // Capsule and mesh frames remain fixed. Only the native final pose is blended;
            // neither surface-following nor repeated component-frame rebasing can move it away.

            if (UCharacterMovementComponent* CharacterMovement = InOwner->GetCharacterMovement())
            {
                StopMovementAndSetMode(CharacterMovement, MOVE_Swimming);
            }

            if (RawAlpha >= 1.0f)
            {
                FinalizeRagdollRecovery(InOwner, SkeletalMesh);
            }
        }
        else
        {
            GetUpActiveTime += DeltaTime;
            RagdollWeight = FMath::Max(0.0f, RagdollWeight - DeltaTime);
            if (UCharacterMovementComponent* CharacterMovement = InOwner->GetCharacterMovement())
            {
                CharacterMovement->DisableMovement();
            }
            if (RagdollWeight == 0.0f)
            {
                bGettingUp = false;
                bLandRagdollRecoveryOverridesWater = false;
                RagdollPrePhysicsActorRotation = FRotator::ZeroRotator;
                bHasRagdollPrePhysicsActorRotation = false;
                RestoreRagdollCapsuleCollision();
                const FVector SafeFinalLocation = ResolveRagdollRecoveryGroundPenetration(InOwner->GetActorLocation());
                if (!SafeFinalLocation.Equals(InOwner->GetActorLocation(), KINDA_SMALL_NUMBER))
                {
                    InOwner->SetActorLocation(SafeFinalLocation, false, nullptr, ETeleportType::TeleportPhysics);
                }
                if (UCharacterMovementComponent* CharacterMovement = InOwner->GetCharacterMovement())
                {
                    SetMovementModeAfterRagdollRecovery(CharacterMovement, RagdollEnvironmentState);
                }
                ResetMovementState();
                if (UCharacterAnimInstance* CharacterAnimInst = Cast<UCharacterAnimInstance>(SkeletalMesh->GetAnimInstance()))
                {
                    CharacterAnimInst->RefreshCharacterAnimationState(0.0f);
                }
                InOwner->RestoreControlAfterRagdollRecovery();
            }
        }
    }
}

float UCharacterComponent::GetRagdollReleaseSpeedSquared(USkeletalMeshComponent *SkeletalMesh) const
{
    if (!IsValid(SkeletalMesh))
    {
        return TNumericLimits<float>::Max();
    }

    float PrimaryMaxSpeedSquared = 0.0f;
    int32 PrimaryBodyCount = 0;
    float CoreSumSpeedSquared = 0.0f;
    int32 CoreBodyCount = 0;

    const int32 BoneCount = SkeletalMesh->GetNumBones();
    for (int32 BoneIndex = 0; BoneIndex < BoneCount; ++BoneIndex)
    {
        const FName BoneName = SkeletalMesh->GetBoneName(BoneIndex);
        if (!IsRagdollBodySimulatingForRelease(SkeletalMesh, BoneName) || !IsRagdollCoreReleaseBone(BoneName))
        {
            continue;
        }

        const FVector BoneVelocity = SkeletalMesh->GetPhysicsLinearVelocity(BoneName);
        const float SpeedSquared = BoneVelocity.SizeSquared();
        if (!FMath::IsFinite(SpeedSquared))
        {
            continue;
        }

        if (IsRagdollPrimaryReleaseBone(BoneName))
        {
            PrimaryMaxSpeedSquared = FMath::Max(PrimaryMaxSpeedSquared, SpeedSquared);
            ++PrimaryBodyCount;
        }

        CoreSumSpeedSquared += SpeedSquared;
        ++CoreBodyCount;
    }

    // Use root/hips/pelvis first. Arms, hands, legs and feet can keep oscillating in water, but they should not block get-up.
    if (PrimaryBodyCount > 0)
    {
        return PrimaryMaxSpeedSquared;
    }

    if (CoreBodyCount > 0)
    {
        return CoreSumSpeedSquared / static_cast<float>(CoreBodyCount);
    }

    return SkeletalMesh->GetComponentVelocity().SizeSquared();
}

bool UCharacterComponent::CheckRagdollStay()
{
    if (!IsValid(MeshComp))
        return false;

    float DetectedWaterLevel = 0.0f;
    const bool bCurrentlyInWater = RefreshRagdollWaterDetection(&DetectedWaterLevel);
    if (!bCurrentlyInWater)
    {
        ClearRagdollWaterIntent(false);
        return GetRagdollReleaseSpeedSquared(MeshComp) < FMath::Square(FMath::Max(1.0f, CharacterRagdollTuning::GetUpSpeedThreshold));
    }

    bRagdollInWater = true;
    bRagdollRecoveryWantsSwimming = !bIsRagdoll && (bGettingUp || RagdollWeight > 0.0f);
    if (IsValid(Movement) && Movement->MovementMode != MOVE_Swimming)
    {
        Movement->StopMovementImmediately();
        Movement->SetMovementMode(MOVE_Swimming);
    }

    return GetRagdollReleaseSpeedSquared(MeshComp) < FMath::Square(FMath::Max(1.0f, CharacterRagdollTuning::WaterGetUpSpeedThreshold));
}

void UCharacterComponent::StartRagdollStayChecking()
{
    if (!IsValid(OwnerCharacter) || bCheckingRagdollStay)
        return;

    const bool bUseWaterTimer = bRagdollInWater || bRagdollRecoveryWantsSwimming;
    const float CheckDelay = bUseWaterTimer
        ? CharacterRagdollTuning::WaterMinimumActiveTime
        : CharacterRagdollTuning::MinimumActiveTime;

    UWorld* OwnerWorld = OwnerCharacter->GetWorld();
    if (!IsValid(OwnerWorld))
    {
        return;
    }
    bCheckingRagdollStay = true;
    OwnerWorld->GetTimerManager().SetTimer(
        RagdollCheckTimerHandle,
        this,
        &UCharacterComponent::ProcessRagdollCheck,
        FMath::Max(0.05f, CheckDelay),
        false);
}

void UCharacterComponent::ProcessRagdollCheck()
{
    if (!IsValid(OwnerCharacter))
    {
        bCheckingRagdollStay = false;
        return;
    }

    if (CheckRagdollStay())
    {
        const FCharacterRagdollEnvironmentState FirstReleaseState = RagdollEnvironmentState;
        // The component can be destroyed while the confirmation delay is pending (for example
        // during world travel), so bind the timer through a weak UObject-aware delegate.
        FTimerDelegate NextCheckDelegate = FTimerDelegate::CreateWeakLambda(
            this,
            [this, FirstReleaseState]()
        {
            if (CheckRagdollStay())
            {
                const bool bFirstWantedWater = ShouldUseRagdollWaterRecoveryForState(FirstReleaseState);
                const bool bSecondWantsWater = ShouldUseRagdollWaterRecoveryForState(RagdollEnvironmentState);
                if (bFirstWantedWater == bSecondWantsWater)
                {
                    bCheckingRagdollStay = false;
                    SetRagdollActive(false);
                    return;
                }
            }

            // If the release mode changed between the two low-speed checks, wait for another
            // confirmation window instead of committing a one-frame swimming/land decision.
            bCheckingRagdollStay = false;
            StartRagdollStayChecking();
        });

        const bool bUseWaterRecoveryThreshold = bRagdollInWater || bRagdollRecoveryWantsSwimming;
        const float ConfirmDelay = FMath::Max(0.05f, bUseWaterRecoveryThreshold ? CharacterRagdollTuning::WaterLowSpeedConfirmTime : CharacterRagdollTuning::LowSpeedConfirmTime);
        if (UWorld* OwnerWorld = OwnerCharacter->GetWorld(); IsValid(OwnerWorld))
        {
            OwnerWorld->GetTimerManager().SetTimer(RagdollCheckTimerHandle, NextCheckDelegate, ConfirmDelay, false);
        }
        else
        {
            bCheckingRagdollStay = false;
        }
    }
    else
    {
        bCheckingRagdollStay = false;
        StartRagdollStayChecking();
    }
}

bool UCharacterComponent::CheckIfLieOnBack(const USkeletalMeshComponent *SkeletalMesh)
{
    if (!SkeletalMesh)
        return false;
    FVector LeftPos = UCharacterFunctionLibrary::GetBoneLocation(*SkeletalMesh, BONE_LEFT_UPPER_LEG);
    FVector RightPos = UCharacterFunctionLibrary::GetBoneLocation(*SkeletalMesh, BONE_RIGHT_UPPER_LEG);
    FVector HipsPos = UCharacterFunctionLibrary::GetBoneLocation(*SkeletalMesh, BONE_HIPS);

    FVector LeftRelative = FVector::VectorPlaneProject(LeftPos - HipsPos, CharacterGravityUp(Movement.Get())).GetSafeNormal();
    FVector RightRelative = FVector::VectorPlaneProject(RightPos - HipsPos, CharacterGravityUp(Movement.Get())).GetSafeNormal();

    return FVector::DotProduct(FVector::CrossProduct(LeftRelative, RightRelative), CharacterGravityUp(Movement.Get())) > 0.0;
}

FRotator UCharacterComponent::GetMeshForwardRotation(
    const bool Back, const USkeletalMeshComponent* SkeletalMesh, const FRotator& Fallback)
{
    const FVector Up = CharacterGravityUp(Movement.Get());
    if (!SkeletalMesh) return GravityUpright(Fallback, Movement.Get());
    const FVector Head = UCharacterFunctionLibrary::GetBoneLocation(*SkeletalMesh, BONE_HEAD);
    const FVector Hips = UCharacterFunctionLibrary::GetBoneLocation(*SkeletalMesh, BONE_HIPS);
    FVector Direction = FVector::VectorPlaneProject(Head - Hips, Up).GetSafeNormal();
    if (Direction.IsNearlyZero())
        Direction = FVector::VectorPlaneProject(UCharacterFunctionLibrary::GetBoneRotation(*SkeletalMesh, BONE_HIPS).Vector(), Up).GetSafeNormal();
    if (Direction.IsNearlyZero() || Direction.ContainsNaN()) return GravityUpright(Fallback, Movement.Get());
    return FRotationMatrix::MakeFromXZ(Back ? -Direction : Direction, Up).Rotator();
}

void UCharacterComponent::SetSkeletalMeshLocationAndRotation(USkeletalMeshComponent *SkeletalMesh, const FVector &Location, const FRotator &Rotation)
{
    if (!SkeletalMesh)
        return;
    SkeletalMesh->SetRelativeLocationAndRotation(Location, Rotation, false, nullptr, ETeleportType::TeleportPhysics);
}

void UCharacterComponent::ResetRagdollStuckState()
{
    bRagdollStuckDetected = false;
    RagdollStuckElapsedSeconds = 0.0f;
    RagdollStuckDamageAccumulator = 0.0f;
    LastTrackedRagdollStuckLocation = FVector::ZeroVector;
    bHasLastTrackedRagdollStuckLocation = false;
}

void UCharacterComponent::NotifyCharacterTeleported()
{
    ResetRagdollStuckState();

    if (!IsValid(OwnerCharacter))
    {
        return;
    }

    // If teleported while ragdolling, move the detached physics mesh to the new actor location
    // so UpdateRagdoll does not pull the actor back into the previous stuck crevice.
    if (bIsRagdoll && IsValid(MeshComp))
    {
        const FVector NewActorLocation = OwnerCharacter->GetActorLocation();
        if (!NewActorLocation.ContainsNaN())
        {
            const FVector TargetMeshLocation = NewActorLocation + CharacterRagdollTuning::MeshRecoveryRelativeLocation;
            MeshComp->SetWorldLocation(TargetMeshLocation, false, nullptr, ETeleportType::TeleportPhysics);
            MeshComp->SetAllPhysicsLinearVelocity(FVector::ZeroVector, false);
            MeshComp->SetAllPhysicsAngularVelocityInRadians(FVector::ZeroVector, false);
        }
    }
}

bool UCharacterComponent::FindNearestEmptySpaceForRagdollRecovery(const FVector& OriginLocation, FVector& OutClearLocation) const
{
    if (!IsValid(OwnerCharacter) || OriginLocation.ContainsNaN())
    {
        return false;
    }

    UWorld* World = OwnerCharacter->GetWorld();
    const UCapsuleComponent* Capsule = OwnerCharacter->GetCapsuleComponent();
    if (!World || !IsValid(Capsule))
    {
        return false;
    }

    const FVector Up = CharacterGravityUp(Movement.Get());
    const FVector SafeUp = Up.IsNearlyZero() ? FVector::UpVector : Up.GetSafeNormal();
    const float R = FMath::Max(1.0f, Capsule->GetScaledCapsuleRadius());
    const float H = FMath::Max(R, Capsule->GetScaledCapsuleHalfHeight());
    const FQuat CapsuleRotation = FQuat::FindBetweenNormals(FVector::UpVector, SafeUp);
    const FCollisionShape CapsuleShape = FCollisionShape::MakeCapsule(R, H);
    FCollisionQueryParams Query(SCENE_QUERY_STAT(CharacterRagdollStuckCreativeTeleport), false, OwnerCharacter);
    AddCharacterSelfIgnore(Query, OwnerCharacter.Get(), MeshComp.Get());
    const FCollisionResponseParams Responses(Capsule->GetCollisionResponseToChannels());
    const ECollisionChannel Channel = Capsule->GetCollisionObjectType();

    FVector TangentA = FVector::CrossProduct(SafeUp, FVector::ForwardVector);
    if (TangentA.SizeSquared() < KINDA_SMALL_NUMBER)
    {
        TangentA = FVector::CrossProduct(SafeUp, FVector::RightVector);
    }
    TangentA.Normalize();
    const FVector TangentB = FVector::CrossProduct(SafeUp, TangentA).GetSafeNormal();

    auto IsCapsuleClear = [&](const FVector& Location) -> bool
    {
        return !Location.ContainsNaN()
            && !World->OverlapBlockingTestByChannel(Location, CapsuleRotation, Channel, CapsuleShape, Query, Responses);
    };

    // 1. Try straight up first (quick escape from under floors/props/low ceilings).
    static constexpr float VerticalOffsets[] = { 60.0f, 120.0f, 180.0f, 260.0f, 360.0f, 500.0f };
    for (float UpOffset : VerticalOffsets)
    {
        const FVector Candidate = OriginLocation + SafeUp * UpOffset;
        if (IsCapsuleClear(Candidate))
        {
            OutClearLocation = Candidate;
            return true;
        }
    }

    // 2. Search expanding horizontal rings at multiple elevations; prefer grounded spots, fall back to clear air.
    static constexpr float RingRadii[] = { 60.0f, 120.0f, 200.0f, 320.0f, 480.0f, 700.0f, 950.0f };
    static constexpr float RingElevations[] = { 0.0f, 80.0f, 180.0f, -60.0f };
    constexpr int32 DirectionsPerRing = 8;
    bool bFoundAirFallback = false;
    FVector BestAirFallback = OriginLocation;

    for (float RadiusCm : RingRadii)
    {
        for (float ElevCm : RingElevations)
        {
            for (int32 DirIndex = 0; DirIndex < DirectionsPerRing; ++DirIndex)
            {
                const float AngleRad = (2.0f * PI * static_cast<float>(DirIndex)) / static_cast<float>(DirectionsPerRing);
                const FVector RadialDir = TangentA * FMath::Cos(AngleRad) + TangentB * FMath::Sin(AngleRad);
                FVector Candidate = OriginLocation + RadialDir * RadiusCm + SafeUp * ElevCm;

                FHitResult FloorHit;
                if (TraceWalkableGroundByChannel(
                    World,
                    Candidate + SafeUp * (H + 40.0f),
                    Candidate - SafeUp * (H + 220.0f),
                    Movement.Get(),
                    Query,
                    &FloorHit))
                {
                    const FVector GroundedCandidate = FloorHit.ImpactPoint + SafeUp * (H + CharacterRagdollTuning::LandRecoveryGroundClearance);
                    if (IsCapsuleClear(GroundedCandidate))
                    {
                        OutClearLocation = GroundedCandidate;
                        return true;
                    }
                }

                if (!bFoundAirFallback && IsCapsuleClear(Candidate))
                {
                    bFoundAirFallback = true;
                    BestAirFallback = Candidate;
                }
            }
        }
    }

    if (bFoundAirFallback)
    {
        OutClearLocation = BestAirFallback;
        return true;
    }

    return false;
}

bool UCharacterComponent::TryTeleportStuckCreativeRagdollAndStandUp(const FVector& ReferenceLocation)
{
    if (!IsValid(OwnerCharacter) || !IsValid(MeshComp))
    {
        return false;
    }

    FVector ClearLocation = FVector::ZeroVector;
    if (!FindNearestEmptySpaceForRagdollRecovery(ReferenceLocation, ClearLocation))
    {
        return false;
    }

    ResetRagdollStuckState();
    if (UWorld* OwnerWorld = OwnerCharacter->GetWorld(); IsValid(OwnerWorld))
    {
        OwnerWorld->GetTimerManager().ClearTimer(RagdollCheckTimerHandle);
    }
    bCheckingRagdollStay = false;
    bIsRagdoll = false;

    const FRotator StandRotation = GravityUpright(OwnerCharacter->GetActorRotation(), Movement.Get());
    FVector ResolvedLocation = ClearLocation;
    float DetectedWaterLevel = 0.0f;
    bool bTeleportedIntoWater = false;

    if (UWorld* World = OwnerCharacter->GetWorld())
    {
        const FVector GravityUp = IsValid(Movement) ? (-Movement->GetGravityDirection()).GetSafeNormal() : FVector::UpVector;
        const float CapsuleHalfH = IsValid(OwnerCharacter->GetCapsuleComponent())
            ? OwnerCharacter->GetCapsuleComponent()->GetScaledCapsuleHalfHeight()
            : 88.0f;

        // First move to ClearLocation to test water overlap/surface cleanly.
        OwnerCharacter->SetActorLocationAndRotation(
            ResolvedLocation, StandRotation, false, nullptr, ETeleportType::TeleportPhysics);
        bTeleportedIntoWater = OwnerCharacter->FindDirectWaterLevel(DetectedWaterLevel)
            && ResolvedLocation.Z <= DetectedWaterLevel + CapsuleHalfH * 0.5f;

        if (!bTeleportedIntoWater)
        {
            // Snap downward to the nearest walkable floor so the character stands cleanly instead of freezing in fall pose.
            FCollisionQueryParams FloorQuery(SCENE_QUERY_STAT(RagdollTeleportFloorSnap), false, OwnerCharacter);
            FHitResult FloorHit;
            const FVector TraceStart = ResolvedLocation + GravityUp * 40.0f;
            const FVector TraceEnd = ResolvedLocation - GravityUp * 2500.0f;
            if (World->LineTraceSingleByChannel(FloorHit, TraceStart, TraceEnd, ECC_Visibility, FloorQuery)
                && FloorHit.bBlockingHit && FVector::DotProduct(FloorHit.ImpactNormal, GravityUp) >= 0.45f)
            {
                const FVector FloorStandLoc = FloorHit.ImpactPoint + GravityUp * (CapsuleHalfH + 2.0f);
                ResolvedLocation = ResolveRagdollRecoveryGroundPenetration(FloorStandLoc);
                OwnerCharacter->SetActorLocationAndRotation(
                    ResolvedLocation, StandRotation, false, nullptr, ETeleportType::TeleportPhysics);
                // Re-check if the snapped floor is actually underwater.
                bTeleportedIntoWater = OwnerCharacter->FindDirectWaterLevel(DetectedWaterLevel)
                    && ResolvedLocation.Z <= DetectedWaterLevel + CapsuleHalfH * 0.35f;
            }
        }
    }
    else
    {
        OwnerCharacter->SetActorLocationAndRotation(
            ResolvedLocation, StandRotation, false, nullptr, ETeleportType::TeleportPhysics);
    }

    bRagdollInWater = bTeleportedIntoWater;
    bRagdollRecoveryWantsSwimming = bTeleportedIntoWater;
    FinalizeRagdollRecovery(OwnerCharacter, MeshComp);

    if (UCharacterMovementComponent* CharMove = OwnerCharacter->GetCharacterMovement())
    {
        CharMove->StopMovementImmediately();
        CharMove->SetMovementMode(bTeleportedIntoWater ? MOVE_Swimming : MOVE_Walking);
    }
    if (UCharacterAnimInstance* AnimInst = Cast<UCharacterAnimInstance>(MeshComp->GetAnimInstance()))
    {
        AnimInst->RefreshCharacterAnimationState(0.0f);
    }
    return true;
}

bool UCharacterComponent::HandleRagdollStuckReleaseFailure(const FVector& ReferenceLocation)
{
    if (!IsValid(OwnerCharacter))
    {
        return false;
    }

    const FVector SafeRef = ReferenceLocation.ContainsNaN() ? OwnerCharacter->GetActorLocation() : ReferenceLocation;
    const UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(OwnerCharacter);
    if (IsValid(Manager) && Manager->GetPlayMode() == EPlayMode::Creator)
    {
        if (TryTeleportStuckCreativeRagdollAndStandUp(SafeRef))
        {
            return true;
        }
    }

    if (!bRagdollStuckDetected)
    {
        bRagdollStuckDetected = true;
        RagdollStuckElapsedSeconds = 0.0f;
        RagdollStuckDamageAccumulator = 0.0f;
        LastTrackedRagdollStuckLocation = SafeRef;
        bHasLastTrackedRagdollStuckLocation = true;
    }
    return false;
}

void UCharacterComponent::TickStuckRagdollRecovery(
    const float DeltaTime,
    ACharacterController* InOwner,
    USkeletalMeshComponent* SkeletalMesh)
{
    if (!bIsRagdoll || !bRagdollStuckDetected || !IsValid(InOwner) || !IsValid(SkeletalMesh)
        || !FMath::IsFinite(DeltaTime) || DeltaTime <= 0.0f)
    {
        return;
    }

    const FVector CurrentHips = UCharacterFunctionLibrary::GetBoneLocation(*SkeletalMesh, BONE_HIPS);
    const FVector CurrentLocation = CurrentHips.ContainsNaN() ? InOwner->GetActorLocation() : CurrentHips;

    // If the character was teleported away (via /tp or any external actor teleport), invalidate the stuck state immediately.
    if (bHasLastTrackedRagdollStuckLocation
        && FVector::DistSquared(CurrentLocation, LastTrackedRagdollStuckLocation) > CharacterRagdollTuning::StuckTeleportInvalidateDistanceSq)
    {
        ResetRagdollStuckState();
        return;
    }
    LastTrackedRagdollStuckLocation = CurrentLocation;
    bHasLastTrackedRagdollStuckLocation = true;

    UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(InOwner);
    if (IsValid(Manager) && Manager->GetPlayMode() == EPlayMode::Creator)
    {
        TryTeleportStuckCreativeRagdollAndStandUp(CurrentLocation);
        return;
    }

    // Survival mode: wait 5 seconds, then unconditionally apply 10% of MaxHealth per second continuous damage until death.
    RagdollStuckElapsedSeconds += DeltaTime;
    if (RagdollStuckElapsedSeconds < CharacterRagdollTuning::SurvivalStuckDelaySeconds)
    {
        return;
    }

    RagdollStuckDamageAccumulator += DeltaTime;
    if (RagdollStuckDamageAccumulator < CharacterRagdollTuning::SurvivalStuckDamageTickInterval)
    {
        return;
    }

    const float AppliedInterval = RagdollStuckDamageAccumulator;
    RagdollStuckDamageAccumulator = 0.0f;
    if (IsValid(Manager))
    {
        const float MaxHealth = FMath::Max(1.0f, Manager->GetActivePlayerMaxHealth());
        const float ContinuousDamage = MaxHealth
            * CharacterRagdollTuning::SurvivalStuckMaxHealthDamageRatioPerSecond
            * AppliedInterval;
        if (FMath::IsFinite(ContinuousDamage) && ContinuousDamage > 0.0f)
        {
            Manager->ApplyPlayerImpactDamage(InOwner, ContinuousDamage);
        }
    }
}

