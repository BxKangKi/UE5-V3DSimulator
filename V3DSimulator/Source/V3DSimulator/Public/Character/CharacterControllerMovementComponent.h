// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "CharacterControllerMovementComponent.generated.h"

class APhysicsVolume;
class UCharacterComponent;

/**
 * Character movement implementation used by V3DSimulator.
 *
 * The stock MOVE_Swimming implementation assumes that the character is inside an
 * APhysicsVolume whose bWaterVolume flag is set. V3DSimulator deliberately keeps
 * global/local water gameplay queries independent from PhysicsVolume so the same
 * UWaterQuerySubsystem can be used by characters, ragdolls, vehicles and props.
 *
 * When gameplay has already selected MOVE_Swimming, this component therefore uses
 * collision-safe 3D flying physics while keeping MovementMode == MOVE_Swimming.
 * MaxSwimSpeed / BrakingDecelerationSwimming / acceleration are still selected from
 * the normal CharacterMovement swimming settings because the movement mode remains
 * MOVE_Swimming throughout the physics step.
 */
UCLASS(ClassGroup=(Movement), meta=(BlueprintSpawnableComponent))
class V3DSIMULATOR_API UCharacterControllerMovementComponent : public UCharacterMovementComponent
{
    GENERATED_BODY()

public:
    virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* TickFunction) override;
    virtual float GetGravityZ() const override;
    /** Also called before each predicted/server move, not only once per render frame. */
    void RefreshGravity();
    /** Effective player pushing strength multiplier synced from ACharacterController. */
    void SetPushStrengthMultiplier(float InStrength) { PushStrengthMultiplier = FMath::Clamp(FMath::IsFinite(InStrength) ? InStrength : 1.0f, 0.0f, 100.0f); }
    float GetPushStrengthMultiplier() const { return PushStrengthMultiplier; }
protected:
    virtual void PerformMovement(float DeltaSeconds) override;
    virtual void SimulateMovement(float DeltaSeconds) override;
    virtual void PhysicsRotation(float DeltaTime) override;
    virtual void ApplyDownwardForce(float DeltaSeconds) override;
    virtual void ApplyImpactPhysicsForces(const FHitResult& Impact, const FVector& ImpactAcceleration, const FVector& ImpactVelocity) override;
    virtual void ApplyRepulsionForce(float DeltaSeconds) override;
private:
    const UCharacterComponent* GetCachedCharacterState() const;
    void AlignWithGravity();
    mutable TWeakObjectPtr<AActor> CachedCharacterOwner;
    mutable TWeakObjectPtr<UCharacterComponent> CachedCharacterComponent;
    double FieldGravityMagnitude = 0.0;
    bool bInGravityField = false;
    bool DetectSteepWedgeSupport(const FVector& CapsuleLocation, FHitResult& OutSupportHit) const;
    float PushStrengthMultiplier = 1.0f;
    float SteepWedgeStuckTime = 0.0f;
    bool bStandingInSteepWedge = false;
protected:
    virtual void PhysFalling(float DeltaTime, int32 Iterations) override;
    virtual void FindFloor(const FVector& CapsuleLocation, FFindFloorResult& OutFloorResult, bool bCanUseCachedLocation, const FHitResult* DownwardSweepResult = nullptr) const override;
    virtual void OnMovementModeChanged(EMovementMode PreviousMovementMode, uint8 PreviousCustomMode) override;
    virtual void PhysSwimming(float DeltaTime, int32 Iterations) override;
    virtual void PhysicsVolumeChanged(APhysicsVolume* NewVolume) override;
};
