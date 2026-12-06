// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file GameUpdateSubSystem.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Tickable.h"
#include "GameUpdateSubSystem.generated.h"

/**
 * Global game-instance update dispatcher.
 *
 * Gameplay classes register compact update callbacks here instead of enabling their
 * own Actor/Component/Subsystem tick functions. The dispatcher keeps one sorted
 * execution list and rebuilds it only when registration changes, so per-frame work
 * is a linear pass over live callbacks instead of many scattered tick functions and
 * a sort every frame.
 */
UCLASS()
class V3DSIMULATOR_API UGameUpdateSubSystem : public UGameInstanceSubsystem, public FTickableGameObject
{
    GENERATED_BODY()

public:
    UGameUpdateSubSystem();

    static UGameUpdateSubSystem* Get(const UObject* WorldContextObject);

    virtual void Initialize(FSubsystemCollectionBase& Collection) override;
    virtual void Deinitialize() override;

    /** Distance-based dynamic tick interval policy (smoothly stretches delta time with observer distance). */
    struct FDistanceTickPolicy
    {
        bool bEnabled = false;
        float NearDistanceCm = 2500.0f;
        float FarDistanceCm = 12000.0f;
        float MinIntervalSeconds = 0.0f;
        float MaxIntervalSeconds = 0.20f;
    };

    /** Registers a game-thread update callback. Returns INDEX_NONE when registration fails. */
    int32 RegisterUpdate(UObject* Owner, TFunction<void(float)>&& UpdateFunction, int32 Priority = 0);

    /** Registers an owner-bound update callback whose tick delta interval scales smoothly with distance from the observer. */
    int32 RegisterDistanceAdaptiveUpdate(
        UObject* Owner,
        TFunction<void(float)>&& UpdateFunction,
        const FDistanceTickPolicy& Policy,
        int32 Priority = 0);

    void UnregisterUpdate(int32 Handle);
    void UnregisterOwner(const UObject* Owner);

    virtual void Tick(float DeltaTime) override;
    virtual ETickableTickType GetTickableTickType() const override { return ETickableTickType::Conditional; }
    virtual bool IsTickable() const override { return !IsTemplate() && bInitialized && UpdateEntries.Num() > 0; }
    virtual TStatId GetStatId() const override { RETURN_QUICK_DECLARE_CYCLE_STAT(UGameUpdateSubSystem, STATGROUP_Tickables); }
    virtual UWorld* GetTickableGameObjectWorld() const override;

    UFUNCTION(BlueprintPure, Category="Game Update")
    int32 GetRegisteredUpdateCount() const { return UpdateEntries.Num(); }

private:
    struct FGameUpdateEntry
    {
        TWeakObjectPtr<UObject> Owner;
        TSharedPtr<TFunction<void(float)>> UpdateFunction;
        FDistanceTickPolicy DistancePolicy;
        float AccumulatedDelta = 0.0f;
        int32 Priority = 0;
        uint64 Serial = 0;
    };

    TMap<int32, FGameUpdateEntry> UpdateEntries;
    TArray<int32> SortedHandles;
    TSet<int32> PendingRemoveHandleSet;
    int32 NextHandle = 1;
    uint64 NextSerial = 1;
    uint64 LifecycleGeneration = 0;
    bool bInitialized = false;
    bool bIsDispatching = false;
    bool bSortedHandlesDirty = true;
    float SmoothedRenderDeltaSeconds = 1.0f / 60.0f;
    float LastAppliedAsyncInterpMultiplier = -1.0f;
    float LastAppliedChaosMaxDelta = -1.0f;

    void UpdateAdaptiveAsyncPhysicsInterpolation(float DeltaTime);
    void MarkDispatchOrderDirty();
    void RebuildDispatchOrderIfNeeded();
    void RemoveInvalidEntries();
    void FlushPendingRemovals();
};
