// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file PhysicsTransformInterpolationSubSystem.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "PhysicsTransformInterpolationSubSystem.generated.h"

class USceneComponent;

/**
 * Game-thread delta-time critically-damped spring interpolation bridge for async-physics results.
 *
 * This subsystem intentionally applies interpolation to the real component/actor transform.
 * It does not create a separate render transform. Simulating skeletal meshes are skipped by
 * default because their render mesh and physics asset are the same component; splitting them
 * would produce bone/physics divergence and unstable ragdoll/camera behavior.
 */
UCLASS()
class V3DSIMULATOR_API UPhysicsTransformInterpolationSubSystem : public UGameInstanceSubsystem
{
    GENERATED_BODY()

public:
    static UPhysicsTransformInterpolationSubSystem* Get(const UObject* WorldContextObject);

    virtual void Initialize(FSubsystemCollectionBase& Collection) override;
    virtual void Deinitialize() override;

    UFUNCTION(BlueprintCallable, Category="Physics|Interpolation", meta=(WorldContext="WorldContextObject"))
    static void SubmitPhysicsTransformForComponent(
        const UObject* WorldContextObject,
        USceneComponent* Component,
        const FTransform& TargetTransform,
        float InterpSpeed = 14.0f,
        float TeleportDistance = 500.0f,
        bool bApplyScale = false,
        bool bCanMoveSimulatingPrimitive = false);

    void SubmitTransform(
        USceneComponent* Component,
        const FTransform& TargetTransform,
        float InterpSpeed = 14.0f,
        float TeleportDistance = 500.0f,
        bool bApplyScale = false,
        bool bCanMoveSimulatingPrimitive = false);

    void ClearComponent(USceneComponent* Component);
    void ClearOwner(const UObject* Owner);
    void UpdateFromGameUpdate(float DeltaTime);

private:
    struct FInterpolatedTransformEntry
    {
        TWeakObjectPtr<USceneComponent> Component;
        uint64 Revision = 0;
        FTransform PrevTargetTransform = FTransform::Identity;
        FTransform TargetTransform = FTransform::Identity;
        FVector RenderLinearVelocity = FVector::ZeroVector;
        FVector RenderAngularVelocity = FVector::ZeroVector;
        FVector TargetLinearVelocity = FVector::ZeroVector;
        FVector TargetAngularVelocity = FVector::ZeroVector;
        double LastSubmitClock = 0.0;
        double LastTargetChangeClock = 0.0;
        double SmoothedStepInterval = 1.0 / 60.0;
        bool bHasPrevTarget = false;
        float InterpSpeed = 16.0f;
        float TeleportDistance = 500.0f;
        bool bApplyScale = false;
        bool bCanMoveSimulatingPrimitive = false;
        bool bAtTarget = false;
    };

    TArray<FInterpolatedTransformEntry> Entries;
    double ElapsedClock = 0.0;
    float SmoothedDeltaTime = 1.0f / 60.0f;
    int32 GameUpdateHandle = INDEX_NONE;
    uint64 NextRevision = 1;
    bool bIsUpdating = false;

    bool ShouldSkipComponent(const USceneComponent* Component, bool bCanMoveSimulatingPrimitive, bool bTickPhysicsAsync) const;
    void RegisterGameUpdate();
    void UnregisterGameUpdate();
};
