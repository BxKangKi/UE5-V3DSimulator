// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file CharacterController.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Character.h"
#include "Components/SkeletalMeshComponent.h"
#include "Animation/AnimInstance.h"
#include "InputCoreTypes.h"
#include "Interface/WaterInteract.h"
#include "CharacterController.generated.h"

class UAnimSequence;
class UBlendSpace;

// Forward declarations for the components created earlier.
class UCharacterComponent;
class USpringArmComponent;
class UGameManagerSubSystem;
class UCameraComponent;
class UBuoyancyComponent;
class UPrimitiveComponent;
class UAnimInstance;
class UCharacterLoadAsyncAction;
class UGameUpdateSubSystem;
class USkeletalMesh;
class USkeleton;
class UPhysicsAsset;
class UPhysicalMaterial;
class UMaterialInterface;
class USoundBase;
class UNiagaraSystem;

UCLASS()
class V3DSIMULATOR_API ACharacterController : public ACharacter, public IWaterInteract
{
    GENERATED_BODY()

public:
    ACharacterController(const FObjectInitializer& ObjectInitializer);
    virtual void CalcCamera(float DeltaTime, FMinimalViewInfo& OutResult) override;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Camera|First Person")
    FName FirstPersonHeadSocket = TEXT("head");
    /** Head-local offset in cm; tune for the character's eye position. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Camera|First Person")
    FVector FirstPersonEyeOffset = FVector(0, 0, 8);
    virtual void EnterWater(const float Level) override;
    virtual void ExitWater(const float Level) override;
    UFUNCTION()
    void Activate(bool bValue);
    /** Starts a single on-demand character load. The previous runtime character resources are detached first.
     *  Must be called on the game thread. File parsing and mesh construction continue asynchronously. */
    void Load(const FString &Path);

    /** Cancels the current character request and detaches any generated runtime resources. Game-thread only. */
    void CancelCharacterLoad(bool bRestoreDefaultMesh = true);

    /** Atomically installs a completed runtime character mesh. UObject/component mutation is game-thread only. */
    bool CommitRuntimeCharacterResources(USkeletalMesh* SkeletalMesh, UPhysicsAsset* PhysicsAsset, USkeleton* RuntimeSkeleton,
        const TMap<FName, TObjectPtr<UAnimSequence>>& Animations);
    const TMap<FName, TObjectPtr<UAnimSequence>>& GetModelAnimations() const { return RuntimeModelAnimations; }
    UFUNCTION(BlueprintPure, Category="Character|Animation")
    UAnimSequence* GetModelAnimation(FName ClipName) const;

    // --- Blend Shape / Morph Target (Expression) Interface ---
    void ApplyAuthoredBlendShapes(
        const TMap<FString, float>& InDefaults,
        const TMap<FString, TMap<FString, float>>& InEvents);
    UFUNCTION(BlueprintCallable, Category="Character|BlendShape")
    bool SetBlendShapeWeight(FName MorphName, float Weight, float BlendDuration = 0.0f);
    UFUNCTION(BlueprintPure, Category="Character|BlendShape")
    float GetBlendShapeWeight(FName MorphName) const;
    UFUNCTION(BlueprintPure, Category="Character|BlendShape")
    TArray<FString> GetAvailableBlendShapeNames() const;
    UFUNCTION(BlueprintCallable, Category="Character|BlendShape")
    bool ClearBlendShapes(float BlendDuration = 0.0f);
    UFUNCTION(BlueprintCallable, Category="Character|BlendShape")
    bool TriggerBlendShapeEvent(const FString& EventName, float BlendDuration = 0.15f);


    /** Detaches the current runtime character mesh and releases all strong references without forcing a blocking GC. */
    void ReleaseRuntimeCharacterResources(bool bRestoreDefaultMesh = true);

    /** Internal completion hook used to serialize cancelled/in-flight glTFRuntime requests. Game-thread only. */
    void HandleCharacterLoadActionReleased(UCharacterLoadAsyncAction* ReleasedAction);

    void PrepareForMeshReload();
    void RestoreAfterMeshReload();
    void PrepareForPawnReplacement();
    void RestoreControlAfterRagdollRecovery();
    // --- Input Interface ---
    UFUNCTION(BlueprintCallable)
    void MovementInput(const float X, const float Y);
    UFUNCTION(BlueprintCallable)
    void ClearTransientInputState();
    /** Clears latched movement/jump/sprint inputs without zeroing physical velocity (used for Pause/UI). */
    void ClearTransientInputStatePreservingVelocity();
    /** Returns physical velocity including active ragdoll bone velocity. */
    FVector GetMeasuredVelocity() const;
    UFUNCTION(BlueprintCallable)
    void CameraInput(const float X, const float Y, const float Sensitive);
    UFUNCTION(BlueprintCallable)
    void Jumping(bool bDoJump);
    UFUNCTION(BlueprintCallable)
    void Sprinting(bool Value);
    UFUNCTION(BlueprintCallable)
    void Crouching(bool Value);
    UFUNCTION(BlueprintCallable)
    void Flying();
    UFUNCTION(BlueprintCallable)
    void ToggleRagdoll();
    UFUNCTION(BlueprintCallable, Category="Character|Combat")
    bool TriggerPunch();
    UFUNCTION(BlueprintCallable)
    FVector GetBottomLocation();
    UFUNCTION(BlueprintCallable)
    void SetFirstPersonEnabled(bool bEnabled);
    UFUNCTION(BlueprintCallable)
    void ToggleFirstPersonMode();
    UFUNCTION(BlueprintPure)
    bool IsFirstPersonMode() const { return bFirstPersonMode; }
    bool IsGazeLocked() const;
    bool IsAiming() const;

    /** True when the character is in a normal state that can visibly hold and operate an equipped weapon. */
    UFUNCTION(BlueprintPure, Category="Character|Weapon")
    bool CanUseEquippedWeapon() const;
    UFUNCTION(BlueprintPure)
    bool IsFirstPersonRagdollCameraLocked() const;

    /** Returns true while ragdoll physics or ragdoll recovery blend is active. */
    bool IsRagdollActive() const;
    UPROPERTY(BlueprintReadOnly)
    bool bIsLoaded; // Current glTF file path.
    UFUNCTION(BlueprintPure, Category="Character|Loading")
    float GetLoadProgress() const { return LoadProgress; }
    UFUNCTION(BlueprintPure, Category="Character|Loading")
    bool WasLastMeshLoadSuccessful() const { return bLastMeshLoadSucceeded; }
    /** Current non-ragdoll body mass loaded from project.json Gameplay.PlayerMassKg. */
    UFUNCTION(BlueprintPure, Category="Character|Physics")
    float GetCharacterMassKg() const { return CharacterMassKg; }
    /** Effective player pushing strength (Gameplay.PlayerStrength * PlayerRecord.Strength). */
    UFUNCTION(BlueprintPure, Category="Character|Physics")
    float GetCharacterStrength() const { return CharacterStrength; }
    /** Sustained horizontal push-force limit derived from mass, strength, gravity, and authored traction. */
    UFUNCTION(BlueprintPure, Category="Character|Physics")
    float GetCharacterPushForceLimit() const { return CharacterPushForceLimit; }
    /** Immediately re-applies mass, strength, and traction physics interaction limits. */
    void ForceRefreshPhysicsInteraction() { RefreshMassAwarePhysicsInteraction(true); }
    UPROPERTY(BlueprintReadOnly)
    bool bIsMoveable; // Current glTF file path.
    UPROPERTY(Transient, BlueprintReadOnly, Category="Character|Runtime Assets")
    TObjectPtr<UPhysicsAsset> DefaultPhysicsAsset = nullptr;
    UPROPERTY(Transient, BlueprintReadOnly, Category="Character|Runtime Assets")
    TObjectPtr<USkeleton> DefaultSkeleton = nullptr;
    UPROPERTY(Transient, BlueprintReadOnly, Category="Character|Runtime Assets")
    TObjectPtr<USkeletalMesh> DefaultSkeletalMesh = nullptr;
    /** Resolved from AssetRegistry.DefaultCharacterAnimInstanceClass and pinned while this character lives. */
    UPROPERTY(Transient, BlueprintReadOnly, Category="Character|Runtime Assets")
    TSubclassOf<UAnimInstance> DefaultAnimInstanceClass;
    UCharacterComponent *GetCharacterComponent() { return Component.Get(); }
    USpringArmComponent *GetSpringArm() { return SpringArm.Get(); }
    UCameraComponent *GetFollowCameraComponent() const { return FollowCamera.Get(); }
    bool RefreshWaterStateForRagdollRecovery(bool bRagdollBodyInWater, float Level);
    UFUNCTION(BlueprintCallable)
    void TriggerFootstepTrace(EControllerHand FootSide); // Foot-side selector for left/right traces.

    /** Keeps jump/ascend held without re-triggering double-tap flight (used by Touch hold). */
    void MaintainJumpHold();

    /** Returns true while jump input is currently held down. */
    bool IsJumpHeld() const { return bJumpHeld; }

    /** Sets the third-person aiming shoulder side (+1 = right shoulder / character left, -1 = left shoulder / character right). */
    UFUNCTION(BlueprintCallable, Category="Character|Camera")
    void SetAimShoulderSide(int32 InSide);

    /** Toggles third-person aiming shoulder side between right (+1) and left (-1). */
    UFUNCTION(BlueprintCallable, Category="Character|Camera")
    void ToggleAimShoulderSide();

    /** Returns current third-person aiming shoulder side (+1 right shoulder, -1 left shoulder). */
    UFUNCTION(BlueprintPure, Category="Character|Camera")
    int32 GetAimShoulderSide() const { return AimShoulderSide; }

    /** Smoothly turns the character horizontally to face a world target (used on aim place/attack/use). */
    void FaceWorldLocation(const FVector& TargetLocation, float HoldDurationSeconds = 0.35f);

    /** Smoothly turns the character horizontally to face a world direction (used on aim place/attack/use). */
    void FaceAimDirection(const FVector& WorldDirection, float HoldDurationSeconds = 0.35f);


protected:
    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

    /** Receives hits from simulating physics objects while the player is not ragdolled. */
    UFUNCTION()
    void HandleCapsulePhysicsHit(UPrimitiveComponent* HitComponent, AActor* OtherActor, UPrimitiveComponent* OtherComp, FVector NormalImpulse, const FHitResult& Hit);
    // --- Components ---
    // Do not move to private section. It needed to be visible in blueprint.
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
    TObjectPtr<UCharacterComponent> Component;
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
    TObjectPtr<USpringArmComponent> SpringArm;
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
    TObjectPtr<UCameraComponent> FollowCamera;

    /** Applies buoyancy to the targeted skeletal mesh while its bodies simulate in water. */
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
    TObjectPtr<UBuoyancyComponent> SkeletalMeshBuoyancyComponent;

    /** If true, non-ragdoll players receive velocity impulses from moving simulated physics objects. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Physics Impact")
    bool bReceivePhysicsObjectImpacts = true;

    // Physics impact tuning values are fixed native constants in CharacterController.cpp.
    // Only the feature toggle remains user-editable.
    UFUNCTION()
    void OnLoadCompleted(bool Result);
    UFUNCTION()
    void OnLoadProgress(float Progress);
private:
    UPROPERTY()
    TObjectPtr<UCharacterMovementComponent> Movement;
    UPROPERTY()
    TObjectPtr<UGameManagerSubSystem> SubSystem;
    UPROPERTY()
    TObjectPtr<UCharacterLoadAsyncAction> ActiveLoadAction;

    /** Latest on-demand request waiting for a cancelled glTFRuntime worker/finalizer to drain. */
    FString QueuedCharacterPath;

    /** Explicit ownership of the currently installed runtime resources. Resetting these after detaching the mesh
     *  lets Unreal's incremental GC reclaim the old character without a synchronous collection hitch. */
    UPROPERTY(Transient)
    TObjectPtr<USkeletalMesh> RuntimeSkeletalMesh = nullptr;

    UPROPERTY(Transient)
    TObjectPtr<UPhysicsAsset> RuntimePhysicsAsset = nullptr;

    UPROPERTY(Transient)
    TObjectPtr<USkeleton> RuntimeSkeleton = nullptr;
    UPROPERTY(Transient)
    TMap<FName, TObjectPtr<UAnimSequence>> RuntimeModelAnimations;
    void SetWaterState(bool bValue, float Level, bool bForceRagdollWaterState = false);
public:
    bool FindDirectWaterLevel(float& OutLevel) const;
private:
    void RefreshWaterStateFromQuery();
    void ClearDryWaterState(float Level, bool bUpdateMovementMode);
    void SyncRagdollWaterStateFromPhysics();
    void RefreshMassAwarePhysicsInteraction(bool bForce = false);
    void UpdateThirdPersonAimCamera(float DeltaSeconds);
    void UpdateAimFacing(float DeltaSeconds);
    void SyncEquippedWeaponUsability();
    void UpdateFromGameUpdate(float DeltaSeconds);
    void UpdateBlendShapeTransitions(float DeltaSeconds);
    TMap<FString, float> AuthoredBlendShapeDefaults;
    TMap<FString, TMap<FString, float>> AuthoredBlendShapeEvents;
    TMap<FName, float> BlendShapeTargetWeights;
    TMap<FName, float> BlendShapeCurrentWeights;
    float BlendShapeInterpSpeed = 0.0f;
    bool bBlendShapeTransitionActive = false;
    int32 GameUpdateTickHandle = INDEX_NONE;
    int32 CharacterStateBit = 0;
    FVector RawMoveInput;
    float JumpBufferRemaining = 0.0f;
    bool bJumpHeld = false;
    float WaterLevel = 0.0f;
    UPROPERTY(Transient)
    float LoadProgress = 0.0f;
    UPROPERTY(Transient)
    bool bLastMeshLoadSucceeded = false;

    struct FPendingCharacterSwitchState
    {
        bool bValid = false;
        FVector ActorLocation = FVector::ZeroVector;
        FRotator ActorRotation = FRotator::ZeroRotator;
        FVector Velocity = FVector::ZeroVector;
        TEnumAsByte<EMovementMode> MovementMode = MOVE_Walking;
        uint8 CustomMovementMode = 0;
        int32 CharacterStateBit = 0;
        float WaterLevel = 0.0f;
        bool bWaterStateFromOverlap = false;
        bool bIsCrouched = false;
    };
    FPendingCharacterSwitchState PendingSwitchState;
    bool bHasCompletedInitialLoad = false;
    /** Cached map-authored mass used by CharacterMovement and two-body impact calculations. */
    UPROPERTY(Transient)
    float CharacterMassKg = 80.0f;
    /** Cached authored traction coefficient used to derive CharacterPushForceLimit. */
    UPROPERTY(Transient)
    float CharacterPushTractionCoefficient = 0.30f;
    /** Cached effective pushing strength multiplier (world Gameplay.PlayerStrength * player Strength). */
    UPROPERTY(Transient)
    float CharacterStrength = 1.0f;
    /** Sustained horizontal force limit in Unreal force units (kg*cm/s^2). */
    UPROPERTY(Transient)
    float CharacterPushForceLimit = 0.0f;
    float PhysicsInteractionRefreshAccumulator = 0.0f;
    double LastPhysicsObjectImpactTime = -1.0;
    bool bFirstPersonMode = false;
    bool bFirstPersonPhysicsView = false;
    bool bHasValidFirstPersonView = false;
    FVector LastValidFirstPersonLocation = FVector::ZeroVector;
    FRotator LastValidFirstPersonRotation = FRotator::ZeroRotator;
    FQuat FirstPersonHeadToView = FQuat::Identity;
    FQuat FirstPersonEntryControl = FQuat::Identity;
    float FirstPersonPostRagdollBlendRemaining = 0.0f;
    EVisibilityBasedAnimTickOption SavedFirstPersonTickOption = EVisibilityBasedAnimTickOption::OnlyTickPoseWhenRendered;
    bool bSavedFirstPersonUpdateRate = false;
    bool bWaterStateFromOverlap = false;
    bool bWaterStateForcedByRagdoll = false;
    bool bHasSavedAnimationState = false;
    /** Requests one authoritative mesh/physics cleanup after load or ragdoll transitions. */
    bool bNeedsPostRagdollCleanup = true;
    /** Low-frequency safety audit replaces the previous full skeleton scan every frame. */
    float PhysicsStateAuditAccumulator = 0.0f;
    TEnumAsByte<EAnimationMode::Type> SavedAnimationMode;
    UPROPERTY()
    TSubclassOf<UAnimInstance> SavedAnimClass;
    float SavedThirdPersonArmLength = 350.0f;
    FVector SavedThirdPersonSocketOffset = FVector::ZeroVector;
    /** Smooth 0..1 blend weight for third-person over-the-shoulder aiming camera offset. */
    float AimCameraAlpha = 0.0f;
    /** +1 = right shoulder (character on left of screen), -1 = left shoulder (character on right). */
    int32 AimShoulderSide = 1;
    /** Brief horizontal facing lock toward the aimed target on placement, attack, or item use. */
    float AimFaceTargetYaw = 0.0f;
    float AimFaceHoldRemaining = 0.0f;
    bool bHasAimFaceTarget = false;
    bool CanPlayFootstep() const;
    void ResetFootstepRequests();
    uint64 FootstepGeneration = 0;
    uint64 LastFootstepFrame[2] = { MAX_uint64, MAX_uint64 };
    bool bFootstepPending[2] = { false, false };
    void OnFootstepTraceCompleted(const FTraceHandle &TraceHandle, FTraceDatum &TraceDatum);
};
