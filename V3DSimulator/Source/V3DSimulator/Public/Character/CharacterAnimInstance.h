// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file CharacterAnimInstance.h
 * Role: Native C++ humanoid animation instance for V3DSimulator characters.
 * Key responsibilities: Evaluates the complete humanoid animation state machine (Idle, Turn-In-Place,
 * Free-Look & Gaze-Locked 4-Way Cardinal Locomotion, Crouch Strafe, Jump/Fall/Land, Fly, Swim/Dive, Ragdoll/GetUp),
 * loads default clips from UV3DSimulatorAssetRegistry, applies per-slot .v3d reserved animation overrides,
 * blends ragdoll recovery snapshots, and runs the critically damped dynamic hair solver.
 */

#pragma once

#include "CoreMinimal.h"
#include "Character/EntityAnimInstance.h"
#include "InputCoreTypes.h"
#include "CharacterAnimInstance.generated.h"

class UAnimSequence;
class UBlendSpace;
class UCharacterMovementComponent;
class UCharacterComponent;
class AWeaponActor;

/** Canonical humanoid animation slots backed by UV3DSimulatorAssetRegistry and overridable by .v3d clips. */
UENUM(BlueprintType)
enum class ECharacterAnimSlot : uint8
{
    Idle = 0,
    TurnLeft,
    TurnRight,

    WalkForward,
    WalkBackward,

    RunForward,
    RunBackward,

    CrouchIdle,
    CrouchWalkForward,
    CrouchWalkBackward,

    Jump,
    Fall,
    Land,

    FlyIdle,
    FlyForward,

    SwimIdle,
    SwimForward,
    SwimFast,
    SwimSurface,
    Dive,

    RagdollFall,
    GetUpBack,
    GetUpFront,

    Punch,

    Count UMETA(Hidden)
};

UCLASS()
class V3DSIMULATOR_API UCharacterAnimInstance : public UEntityAnimInstance
{
    GENERATED_BODY()

public:
    /** Optional sequence/BlendSpace override arrays for custom AnimBP subclasses and automated tests. */
    UPROPERTY(EditDefaultsOnly, Category="Character|Model Animations")
    TArray<TObjectPtr<UAnimSequence>> DefaultModelSequences;
    UPROPERTY(EditDefaultsOnly, Category="Character|Model Animations")
    TArray<TObjectPtr<UBlendSpace>> DefaultModelBlendSpaces;

    /** Returns the canonical dotted V3D reserved animation key (e.g. "walk.forward", "run.backward", "jump", "fall"). */
    static const TCHAR* GetReservedAnimationKey(ECharacterAnimSlot Slot);

    /** Returns the currently active sequence for a humanoid slot (.v3d override if present, else AssetRegistry default). */
    UFUNCTION(BlueprintPure, Category="Character|Model Animations", meta=(BlueprintThreadSafe))
    UAnimSequence* GetActiveSlotSequence(ECharacterAnimSlot Slot) const;

    /** Populates default humanoid slot sequences from UV3DSimulatorAssetRegistry. */
    void InstallDefaultAnimationsFromRegistry();


    /** Read-only lookups used by exposed asset pins during parallel animation updates. */
    UFUNCTION(BlueprintPure, Category="Character|Model Animations", meta=(BlueprintThreadSafe))
    UAnimSequence* ResolveModelAnimation(UAnimSequence* DefaultSequence) const;
    UFUNCTION(BlueprintPure, Category="Character|Model Animations", meta=(BlueprintThreadSafe))
    UBlendSpace* ResolveModelBlendSpace(UBlendSpace* DefaultBlendSpace) const;
    void InstallModelAnimations(const TMap<FName, TObjectPtr<UAnimSequence>>& Clips);

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    FVector Velocity = FVector::ZeroVector;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    float Speed = 0.0f;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    float MoveSpeed = 0.0f;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    float UpSpeed = 0.0f;

    /** Signed actor yaw rate normalized to [-1, 1] at 180 degrees/second. */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    float RotationSpeed = 0.0f;

    /** True when character facing is gaze-locked (first-person, aim mode, or strafe orientation). */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Locomotion")
    bool bIsGazeLocked = false;

    /** Signed planar movement angle in degrees [-180, 180] relative to character forward (0=Fwd, +90=Right, -90=Left). */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Locomotion")
    float MoveDirectionAngle = 0.0f;

    /** Normalized local forward/backward velocity [-1, 1]. */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Locomotion")
    float LocalMoveForward = 0.0f;

    /** Normalized local right/left velocity [-1, 1]. */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Locomotion")
    float LocalMoveRight = 0.0f;

    /** True when rotating in place while grounded and stationary. */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Locomotion")
    bool bIsTurningInPlace = false;

    /** Signed turn-in-place direction (-1 = Left, +1 = Right). */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Locomotion")
    float TurnInPlaceDirection = 0.0f;

    /** Smoothly interpolated [0, 1] blend weight for turn-in-place animations. */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Locomotion")
    float TurnInPlaceWeight = 0.0f;

    /** Signed upper-body banking/lean angle in degrees when curving left (-) or right (+) while moving. */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Locomotion")
    float TurnLeanAngle = 0.0f;

    /** True while the character is actively aiming (camera/weapon aim active). */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Aim")
    bool bIsAiming = false;

    /** True when the equipped weapon requires aiming (rotates full upper body toward aim direction when aiming). */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Aim")
    bool bEquippedWeaponRequiresAim = false;

    /** Signed lower-body (pelvis) yaw rotation (degrees) aligning legs with travel/jump direction while gaze-locked. */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Locomotion")
    float LowerBodyTravelYawDeg = 0.0f;

    /** Smoothly interpolated [0, 1] weight rotating the waist/spine toward the look/aim direction while aiming. */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Aim")
    float WaistAimAlpha = 0.0f;

    /** Smoothly interpolated [0, 1] weight locking the full upper body to the aim direction (backward locomotion or weapon aim). */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Aim")
    float UpperBodyAimAlpha = 0.0f;

    /** Signed yaw offset (degrees) between actor forward and aim viewpoint. */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Aim")
    float AimYawOffsetDeg = 0.0f;

    /** Signed pitch angle (degrees) of the aim viewpoint relative to the gravity plane. */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Aim")
    float AimPitchOffsetDeg = 0.0f;

    /** True strictly during grounded movement (never airborne, flying, swimming, diving, or ragdoll). */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|IK")
    bool bEnableFootIK = false;

    /** Smoothly interpolated [0, 1] Foot IK alpha for AnimBP Control Rig nodes (0 whenever not grounded). */
    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|IK")
    float FootIKAlpha = 0.0f;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    bool bShouldMove = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    bool bIsFlying = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    bool bIsSwimming = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    bool bIsSwimmingSurface = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    bool bIsFalling = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    bool bIsGrounded = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    bool bIsCrouch = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    bool bIsDiving = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    bool bIsRagdoll = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    bool bIsGettingUp = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    bool bIsWaterRagdollRecovery = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Ragdoll")
    bool bRagdollEnvironmentOnGround = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Ragdoll")
    bool bRagdollEnvironmentInWater = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Ragdoll")
    bool bTreatRagdollWaterAsGround = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Ragdoll")
    bool bShouldRecoverRagdollInWater = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Ragdoll")
    float RagdollEnvironmentWaterLevel = 0.0f;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Ragdoll")
    bool bRagdollMeaningfullySubmerged = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Ragdoll")
    float RagdollMaxSubmersionDepth = 0.0f;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Ragdoll")
    float RagdollAverageSubmersionDepth = 0.0f;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    bool bGetUpTrigger = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    float IsLieOnBack = 0.0f;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    FVector CapturedMeshLocation = FVector::ZeroVector;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation")
    FRotator CapturedMeshRotation = FRotator::ZeroRotator;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Weapon")
    bool bHasWeaponIK = false;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Weapon")
    FVector WeaponRightHandIKLocationCS = FVector::ZeroVector;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Weapon")
    FRotator WeaponRightHandIKRotationCS = FRotator::ZeroRotator;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Weapon")
    FVector WeaponLeftHandIKLocationCS = FVector::ZeroVector;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Weapon")
    FRotator WeaponLeftHandIKRotationCS = FRotator::ZeroRotator;

    UPROPERTY(BlueprintReadOnly, Category = "Character|Animation|Weapon")
    FVector WeaponMuzzleLocationWS = FVector::ZeroVector;

    FTransform WeaponHoldTransformLocal = FTransform::Identity;
    FTransform WeaponLeftHandIKLocal = FTransform::Identity;
    bool bWeaponHasLeftHandIK = false;
    bool bWeaponRecentlyFired = false;
    float WeaponTriggerPullTarget = 0.0f;

    /** Call from an AnimBP or native notify event at foot contact. Uses project surface/default sound assignments. */
    UFUNCTION(BlueprintCallable, Category="Character|Animation|Footsteps")
    void PlayFootstep(EControllerHand FootSide);

    /** Named skeleton notifies: FootstepLeft and FootstepRight. */
    UFUNCTION() void AnimNotify_FootstepLeft();
    UFUNCTION() void AnimNotify_FootstepRight();

    /** Immediately mirrors native character/ragdoll state into animation graph variables. */
    void RefreshCharacterAnimationState(float DeltaSeconds = 0.0f);

    /** Triggers the upper-body-only bare-handed punch animation overlay. */
    UFUNCTION(BlueprintCallable, Category="Character|Animation|Combat")
    bool TriggerPunch();

    /** Returns the monotonic punch trigger counter consumed by the anim proxy. */
    uint32 GetPunchTriggerSerial() const { return PunchTriggerSerial; }
    float GetYawAngularVelocity() const { return YawAngularVelocity; }

private:
    static constexpr int32 AnimSlotCount = static_cast<int32>(ECharacterAnimSlot::Count);

    /** Default humanoid sequences resolved from UV3DSimulatorAssetRegistry::DefaultCharacterAnimations. */
    UPROPERTY(Transient)
    TArray<TObjectPtr<UAnimSequence>> DefaultSlotSequences;

    /** Active runtime humanoid sequences (AssetRegistry defaults with per-slot .v3d overrides applied). */
    UPROPERTY(Transient)
    TArray<TObjectPtr<UAnimSequence>> ActiveSlotSequences;


    UPROPERTY(Transient)
    TMap<TObjectPtr<UAnimSequence>, TObjectPtr<UAnimSequence>> ModelSequenceOverrides;
    UPROPERTY(Transient)
    TMap<TObjectPtr<UBlendSpace>, TObjectPtr<UBlendSpace>> ModelBlendSpaceOverrides;

    virtual FAnimInstanceProxy* CreateAnimInstanceProxy() override;
    virtual void DestroyAnimInstanceProxy(FAnimInstanceProxy* InProxy) override;
    virtual void NativeUpdateAnimation(float DeltaSeconds) override;
    virtual void NativeInitializeAnimation() override;

    void EnsureSlotArraysInitialized();
    void RefreshCachedReferences();
    void ResetRuntimeAnimationState();
    void RefreshWeaponIKState();

    UPROPERTY()
    TObjectPtr<UCharacterMovementComponent> Movement;

    UPROPERTY()
    TObjectPtr<UCharacterComponent> Component;

    FVector PreviousActorForward = FVector::ForwardVector;
    FVector PreviousGravityUp = FVector::UpVector;
    bool bHasPreviousActorFrame = false;
    float YawAngularVelocity = 0.0f;
    uint32 PunchTriggerSerial = 0;
};
