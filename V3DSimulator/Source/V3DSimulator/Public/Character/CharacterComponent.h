// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file CharacterComponent.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Engine/EngineTypes.h"
#include "Character/CharacterFunctionLibrary.h"
#include "Character/SwimmingSurfaceMath.h"
#include "CharacterComponent.generated.h"

// Character state bit flags used by controller input and movement code.
#define STATE_NONE 0
#define STATE_WATER (1 << 0)
#define STATE_JUMPING (1 << 1)
#define STATE_SPRINT (1 << 2)
#define STATE_CROUCH (1 << 3)
#define STATE_FLYING (1 << 4)
#define STATET_FLOATING (1 << 5)

namespace CharacterConstants
{
    static constexpr float MaxRagdollWeight = 3.0f;
    static constexpr float FlyingMaxSpeed = 3000.0f;
    static constexpr float FlyingSprintMaxSpeed = 15000.0f;
}

class ACharacterController;
class UCharacterMovementComponent;
class USpringArmComponent;
class USkeletalMeshComponent;
struct FTraceDatum;
struct FTraceHandle;
struct FHitResult;

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FCharacterRagdollEnvironmentState
{
    GENERATED_BODY()

    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    bool bIsValid = false;

    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    bool bIsOnGround = false;

    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    bool bIsInWater = false;

    /** True when water is detected but the ragdoll should recover through the land path because it is supported by walkable ground. */
    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    bool bTreatWaterAsGround = false;

    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    bool bShouldRecoverInWater = false;

    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    bool bForcedLandRecovery = false;

    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    bool bMovementWasSwimming = false;

    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    bool bMovementWasFalling = false;

    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    bool bMovementWasOnGround = false;

    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    float WaterLevel = 0.0f;

    /** Average of the current ragdoll body/bone probe positions used for release-state decisions. */
    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    FVector RagdollReferenceLocation = FVector::ZeroVector;

    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    FVector RagdollLowestLocation = FVector::ZeroVector;

    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    FVector RagdollHighestLocation = FVector::ZeroVector;

    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    int32 RagdollProbeLocationCount = 0;

    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    float RagdollMaxSubmersionDepth = 0.0f;

    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    float RagdollAverageSubmersionDepth = 0.0f;

    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    int32 RagdollSubmergedProbeCount = 0;

    /** True when core/current ragdoll body probes are meaningfully below the water surface. */
    UPROPERTY(BlueprintReadOnly, Category="Character|Ragdoll")
    bool bRagdollMeaningfullySubmerged = false;
};

UCLASS(ClassGroup = (Custom), meta = (BlueprintSpawnableComponent))
class V3DSIMULATOR_API UCharacterComponent : public UActorComponent
{
    GENERATED_BODY()

public:
    UCharacterComponent();

protected:
    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

public:
    // Called by the controller once per tick to update movement and ragdoll recovery.
    void UpdateComponent(float DeltaTime, const FVector &MoveInput, const int32 CharacterState, const float WaterLevel);

    UFUNCTION(BlueprintCallable)
    void ResetMovementState();

    /** Clears only the transient water-surface clamp without stopping all movement. */
    void ClearSwimmingSurfaceConstraintState();

    /** Suppresses vertical locomotion at the surface, independently of physical forces. */
    bool IsSwimmingSurfaceHeld() const { return bSwimmingSurfaceCorrectionEnabled; }

    /** Swept after physics, using a stable reference derived from the evaluated head. */
    bool GetSwimmingSurfaceCorrection(float DeltaSeconds, float& OutDeltaZ) const;

    /** Clears any cached waterline reference while an initial mesh is still loading. */
    void InvalidateWaterReferenceForPendingMeshLoad();

    /** Preserves the valid waterline reference and surface lock during a character switch. */
    void PreserveWaterReferenceDuringMeshLoad();

    /** Refreshes BONE_HEAD waterline sampling for the currently committed mesh. */
    void RequestWaterReferenceRefreshForCurrentMesh(bool bPreserveExistingDuringSwap = false);

    /** Re-samples BONE_HEAD from the loaded mesh, then stores a stable capsule-local water reference. */
    void RefreshWaterReferenceOffsetFromHead();

    UFUNCTION(BlueprintCallable)
    void SetRagdollWaterState(bool bInWater, bool bForce = false);

    bool FindRagdollWaterLevel(float &OutWaterLevel) const;

    FVector GetImpactVelocity() const { return ImpactVelocity; }
    /** Returns live character velocity, reading pelvis physics linear velocity while ragdolling. */
    FVector GetEffectiveVelocity() const;
    bool IsRagdollDamage();
    /** True when sustained high-speed downward freefall should naturally transition into active ragdoll. */
    bool ShouldEnterHighSpeedFallRagdoll() const;

    /** Streaming stops/restores velocity artificially; rebase impact history at both boundaries. */
    void SetStreamingMovementSuspended(bool bSuspended);
    bool IsStreamingMovementSuspended() const { return bStreamingMovementSuspended; }

    UFUNCTION(BlueprintCallable)
    void SetRagdollActive(bool bActive);

    /** Notifies ragdoll recovery that the character was teleported, cancelling any stuck timer/damage. */
    UFUNCTION(BlueprintCallable, Category="Character|Ragdoll")
    void NotifyCharacterTeleported();

    UFUNCTION(BlueprintCallable)
    float GetRagdollWeight() const { return RagdollWeight; }

    // Native final-pose blend; land keeps its existing AnimBP get-up sequence after
    // a short continuity bridge. Water blends the whole recovery to the swimming pose.
    float GetRecoveryPoseBlendWeight() const;

    UFUNCTION(BlueprintCallable)
    bool IsRagdollActive() const { return bIsRagdoll; }

    UFUNCTION(BlueprintCallable)
    bool IsGettingUp() const { return bGettingUp; }

    UFUNCTION(BlueprintCallable)
    bool IsRecoveringRagdollInWater() const
    {
        const bool bWaterIntent = bRagdollInWater || bRagdollRecoveryWantsSwimming;
        return bWaterIntent && (bGettingUp || RagdollRecoverySwimLockTime > 0.0f);
    }

    UFUNCTION(BlueprintCallable)
    bool IsRagdollInWater() const { return IsWaterRagdollAnimationState(); }

    UFUNCTION(BlueprintCallable)
    bool IsWaterRagdollAnimationState() const
    {
        const bool bWaterIntent = bRagdollInWater || bRagdollRecoveryWantsSwimming;
        return bWaterIntent && ((bIsRagdoll || bGettingUp || RagdollWeight > 0.0f) || RagdollRecoverySwimLockTime > 0.0f);
    }

    UFUNCTION(BlueprintCallable)
    bool ShouldKeepSwimmingAfterWaterRagdoll() const
    {
        const bool bWaterIntent = bRagdollInWater || bRagdollRecoveryWantsSwimming;
        return bWaterIntent && (RagdollRecoverySwimLockTime > 0.0f || bIsRagdoll || bGettingUp || RagdollWeight > 0.0f);
    }

    UFUNCTION(BlueprintPure, Category="Character|Ragdoll")
    bool IsRagdollTransitionInProgress() const
    {
        return bIsRagdoll || bGettingUp || RagdollWeight > KINDA_SMALL_NUMBER;
    }

    UFUNCTION(BlueprintPure, Category="Character|Ragdoll")
    bool IsLandRagdollRecoveryOverridingWater() const { return bLandRagdollRecoveryOverridesWater; }

    UFUNCTION(BlueprintPure, Category="Character|Ragdoll")
    FCharacterRagdollEnvironmentState GetRagdollEnvironmentState() const { return RagdollEnvironmentState; }

    UFUNCTION(BlueprintPure, Category="Character|Ragdoll")
    bool IsRagdollEnvironmentOnGround() const { return RagdollEnvironmentState.bIsOnGround; }

    UFUNCTION(BlueprintPure, Category="Character|Ragdoll")
    bool IsRagdollEnvironmentInWater() const { return RagdollEnvironmentState.bIsInWater; }

    UFUNCTION(BlueprintPure, Category="Character|Ragdoll")
    bool ShouldTreatRagdollWaterAsGround() const { return RagdollEnvironmentState.bTreatWaterAsGround; }

    UFUNCTION(BlueprintPure, Category="Character|Ragdoll")
    bool ShouldRecoverRagdollInWaterFromEnvironment() const { return RagdollEnvironmentState.bShouldRecoverInWater; }

    /** Clears only the post-recovery swim animation/movement lock. Used when the player explicitly switches to Flying. */
    UFUNCTION(BlueprintCallable)
    void ClearRagdollSwimmingRecoveryLock(bool bKeepCurrentWaterState = true);

    /**
     * Returns water depth against the cached head/fallback point.
     * The head bone is sampled once after mesh load so animation bobbing cannot flicker Swimming.
     */
    float GetDirectWaterImmersionDepth(float InWaterLevel) const;

    /** Builds the stable cached head/fallback point from the capsule-local offset. */
    bool TryGetStableWaterReferenceLocation(FVector& OutLocation) const;
    bool TryGetWaterReferenceOrCapsuleFallbackLocation(FVector& OutLocation) const;

    /** Computes swim enter, ceiling padding, and surface-correction depths from fixed native ratios and capsule size. */
    void GetCapsuleSwimmingDepths(float& OutEnterDepth, float& OutExitDepth, float& OutSurfaceLockDepth) const;

    /** Uses hysteresis so shallow surface touches do not immediately enter Swimming, but real swimming does not flicker off. */
    bool ShouldUseDirectWaterState(float InWaterLevel, bool bCurrentlySwimming) const;

    /** Returns true when a raised, self-ignored trace finds walkable support close to the capsule. */
    bool IsCharacterSupportedByWalkableGround(float ExtraDownDistance = 24.0f) const;

    /** Refreshes the ragdoll/recovery water flags immediately before animation variables are read. */
    bool RefreshRagdollWaterStateForAnimation();

    UFUNCTION(BlueprintCallable)
    bool IsLieOnBack() const { return bIsLieOnBack; }

    UFUNCTION(BlueprintCallable)
    bool IsFixedRotation() const { return bFixedRotation; }

    UFUNCTION(BlueprintCallable)
    FVector GetCapturedMeshLocation() const { return CapturedMeshLocation; }

    UFUNCTION(BlueprintCallable)
    FRotator GetCapturedMeshRotation() const { return CapturedMeshRotation; }

    UFUNCTION(BlueprintCallable)
    bool CheckRagdollStay();

private:
    UPROPERTY()
    TObjectPtr<ACharacterController> OwnerCharacter;

    UPROPERTY()
    TObjectPtr<USkeletalMeshComponent> MeshComp;

    UPROPERTY()
    TObjectPtr<USpringArmComponent> SpringArm;

    UPROPERTY()
    TObjectPtr<UCharacterMovementComponent> Movement;

    bool bStreamingMovementSuspended = false;
    FVector ImpactVelocity = FVector::ZeroVector;
    FVector PrevRagdollVelocity = FVector::ZeroVector;
    bool bHasPrevRagdollVelocity = false;
    float RagdollImpactDamageCooldown = 0.0f;
    FVector CurrentSpeed = FVector::ZeroVector;
    FVector PrevVelocity = FVector::ZeroVector;
    FVector LastPreRagdollVelocity = FVector::ZeroVector;
    float LastPreRagdollVelocityAge = TNumericLimits<float>::Max();
    double LastRagdollSafetyWarningTime = -1.0;


    /** Stable entry reference; surface swimming uses the evaluated head bone instead. */
    FVector WaterReferenceOffsetFromCapsule = FVector::ZeroVector;

    /** True after WaterReferenceOffsetFromCapsule has been initialized from loaded-mesh head/capsule fallback data. */
    bool bHasWaterReferenceOffsetFromCapsule = false;

    /** True only after the final mesh-load completion path authorizes waterline sampling. */
    bool bWaterReferenceMeshLoadComplete = false;

    /** Latched near the evaluated head's surface target; explicit diving releases it. */
    bool bSwimmingSurfaceCeilingLocked = false;

    bool bSwimmingSurfaceCorrectionEnabled = false;

    SwimmingSurfaceMath::FHeadReference SwimmingSurfaceHeadReference;

    float SwimStrokeAudioTimer = 0.0f;

    // Swimming surface thresholds are fixed native constants in CharacterComponent.cpp.
    // They are intentionally not UPROPERTY values because they are gameplay invariants
    // derived from capsule size, not per-character tuning knobs.

    // Ragdoll/water recovery tuning is fixed in CharacterComponent.cpp as native constants.
    // These values are gameplay invariants, not per-character Blueprint knobs.

    float RagdollResistance = 1000.0f;
    float WaterOffset = 0.0f;
    float HalfHeight = 0.0f;
    float Radius = 0.0f;
    float StandingCapsuleHalfHeight = 0.0f;
    float StandingCapsuleRadius = 0.0f;

    struct FRagdollPostPhysicsTickFunction : public FTickFunction
    {
        TWeakObjectPtr<UCharacterComponent> Target;
        virtual void ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent) override;
        virtual FString DiagnosticMessage() override { return TEXT("UCharacterComponent::FRagdollPostPhysicsTickFunction"); }
    };
    FRagdollPostPhysicsTickFunction RagdollPostPhysicsTick;
    void SyncRagdollCameraAnchorPostPhysics(float DeltaTime);

    float RagdollWeight = 0.0f;
    float RagdollActiveTime = 0.0f;
    float RagdollCameraExitLagRemaining = 0.0f;
    FEuphoriaRagdollState EuphoriaRagdollState;
    float RagdollLowSpeedTime = 0.0f;
    float HighSpeedFallElapsed = 0.0f;
    bool bHighSpeedFallRagdollPending = false;
    float GetUpActiveTime = 0.0f;
    float RagdollRecoverySwimLockTime = 0.0f;
    float WaterRagdollRecoveryElapsed = 0.0f;
    FRotator RagdollPrePhysicsActorRotation = FRotator::ZeroRotator;
    bool bSavedRagdollCapsuleCollisionState = false;
    bool bSavedRagdollCapsuleGenerateOverlapEvents = true;
    ECollisionEnabled::Type SavedRagdollCapsuleCollisionEnabled = ECollisionEnabled::QueryAndPhysics;


    bool bInvincible = false;
    bool bIsRagdoll = false;
    bool bGettingUp = false;
    bool bCheckingRagdollStay = false;
    bool bIsLieOnBack = false;
    bool bFixedRotation = false;
    bool bRagdollInWater = false;
    bool bRagdollRecoveryWantsSwimming = false;
    bool bForceLandRagdollRecoveryOnce = false;
    bool bLandRagdollRecoveryOverridesWater = false;
    bool bHasRagdollPrePhysicsActorRotation = false;
    uint64 RagdollEnvironmentStateFrame = 0;
    uint32 RagdollReleaseGroundTraceRequestId = 0;
    int32 PendingRagdollReleaseGroundTraceCount = 0;
    bool bRagdollReleaseGroundTraceInFlight = false;
    bool bRagdollReleaseGroundTraceHitWalkable = false;
    bool bUseAsyncRagdollReleaseGroundResult = false;
    bool bAsyncRagdollReleaseGroundResult = false;
    bool bRagdollStuckDetected = false;
    float RagdollStuckElapsedSeconds = 0.0f;
    float RagdollStuckDamageAccumulator = 0.0f;
    FVector LastTrackedRagdollStuckLocation = FVector::ZeroVector;
    bool bHasLastTrackedRagdollStuckLocation = false;

    UPROPERTY(Transient)
    FCharacterRagdollEnvironmentState RagdollEnvironmentState;

    FTimerHandle RagdollCheckTimerHandle;
    /** Cancellable deferred sample; an older mesh must not sample a replacement's pose. */
    FTimerHandle WaterReferenceRefreshTimerHandle;

    FVector CapturedMeshLocation;
    FRotator CapturedMeshRotation;
    FRotator ActorTargetRotation;

    void InitializeCrouchSettings();
    void ApplyCrouchState(bool bShouldCrouch);
    void ProcessRagdollCheck();
    void ClearRagdollWaterIntent(bool bClearSwimLock = true);
    void SetMovementModeAfterRagdollRecovery(UCharacterMovementComponent* CharacterMovement, const FCharacterRagdollEnvironmentState& RecoveryEnvironmentState) const;
    void ResetRagdollRecoveryState(bool bKeepWaterIntent);
    bool TryGetHeadWaterReferenceLocation(FVector& OutLocation) const;
    float GetSwimmingSurfaceImmersionDepth(float InWaterLevel) const;
    float GetDirectWaterCapsuleImmersionDepth(float InWaterLevel) const;
    float GetStableHeadEmergenceHeight() const;
    float GetSwimEntryReferenceDepth() const;
    bool IsCapsuleAtLeastHalfSubmerged(float InWaterLevel) const;
    float GetGroundedWaterSwimOverrideDepth() const;
    float GetGroundedWaterWalkSpeedMultiplier(float InWaterLevel) const;
    bool TraceCharacterWalkableGroundFromAbove(FHitResult& OutHit, float ExtraDownDistance = 0.0f) const;
    bool IsGroundSupportBlockingDirectWater(float InWaterLevel, float DirectImmersionDepth, bool bCurrentlySwimming) const;
    bool IsRagdollLikeState() const { return bIsRagdoll || bGettingUp || RagdollWeight > 0.0f; }
    bool RefreshRagdollWaterDetection(float* OutDetectedWaterLevel = nullptr);
    FCharacterRagdollEnvironmentState UpdateRagdollEnvironmentStateForRelease(float InitialWaterLevel = 0.0f, bool bUseGroundOverride = false, bool bGroundOverride = false);
    bool ApplyRagdollReleaseEnvironmentStateToOwner(ACharacterController *InOwner, FCharacterRagdollEnvironmentState &ReleaseEnvironmentState);
    bool IsRagdollTouchingWalkableGround(float TraceDistance = 42.0f, bool bCoreOnly = false) const;
    void RequestAsyncRagdollReleaseGroundTrace();
    void OnAsyncRagdollReleaseGroundTraceCompleted(const FTraceHandle& TraceHandle, FTraceDatum& TraceDatum);
    void FinishAsyncRagdollReleaseGroundTrace(bool bWalkableGround);
    FVector GetRagdollRecoveryActorLocationFromHips(const FVector& HipsLocation) const;
    FVector GetWaterRagdollRecoveryActorLocation(const FVector& HipsLocation, const FRotator& RecoveryRotation) const;
    FVector ResolveRagdollRecoveryGroundPenetration(const FVector& DesiredActorLocation, bool* OutFits = nullptr) const;
    bool ShouldUseRagdollWaterRecoveryForState(const FCharacterRagdollEnvironmentState& State) const;
    void UpdateRagdollVelocityHistory(float DeltaTime, const FVector& CurrentVelocity);
    FVector CapturePreRagdollVelocity(ACharacterController *InOwner, UCharacterMovementComponent *CharacterMovement) const;
    FVector GetInitialRagdollActivationVelocity(ACharacterController *InOwner, UCharacterMovementComponent *CharacterMovement, USkeletalMeshComponent *SkeletalMesh) const;
    void ApplyInitialRagdollVelocity(USkeletalMeshComponent *SkeletalMesh, const FVector &InitialVelocity) const;
    void UpdateDynamicCameraLag(float DeltaTime);
    void BeginRagdollCapsuleCollisionIsolation();
    void RestoreRagdollCapsuleCollision();
    void ActiveRagdoll(ACharacterController *InOwner, USkeletalMeshComponent *SkeletalMesh);
    void DeactiveRagdoll(ACharacterController *InOwner, USkeletalMeshComponent *SkeletalMesh, const FCharacterRagdollEnvironmentState &ReleaseEnvironmentState);
    void FinalizeRagdollRecovery(ACharacterController *InOwner, USkeletalMeshComponent *SkeletalMesh);
    void StartRagdollStayChecking();

    void SetSkeletalMeshLocationAndRotation(USkeletalMeshComponent *SkeletalMesh, const FVector &Location, const FRotator &Rotation);

    FORCEINLINE float CalculateAcceleration(const float A, const float B, const float T);
    FORCEINLINE float ClampGroundSpeed(const float Speed, const float Normal, const float Min);
    void ApplyMoveRightForward(ACharacterController *InOwner, const FRotator &ControlRotation, const FVector &Speed);
    bool CheckIfLieOnBack(const USkeletalMeshComponent *SkeletalMesh);
    /** Resolves a full get-up frame on the current gravity plane. */
    FRotator GetMeshForwardRotation(bool Back, const USkeletalMeshComponent* SkeletalMesh, const FRotator& Fallback);
    float GetRagdollReleaseSpeedSquared(USkeletalMeshComponent *SkeletalMesh) const;
    void UpdateRagdoll(const float DeltaTime, ACharacterController *InOwner, USkeletalMeshComponent *SkeletalMesh);
    FORCEINLINE FVector CalculateImpactVelocity(const FVector &CurrentVelocity);
    void ApplySurvivalImpactDamageIfNeeded(float ImpactSpeed);
    void ResetRagdollStuckState();
    bool HandleRagdollStuckReleaseFailure(const FVector& ReferenceLocation);
    bool FindNearestEmptySpaceForRagdollRecovery(const FVector& OriginLocation, FVector& OutClearLocation) const;
    bool TryTeleportStuckCreativeRagdollAndStandUp(const FVector& ReferenceLocation);
    void TickStuckRagdollRecovery(float DeltaTime, ACharacterController* InOwner, USkeletalMeshComponent* SkeletalMesh);
};
