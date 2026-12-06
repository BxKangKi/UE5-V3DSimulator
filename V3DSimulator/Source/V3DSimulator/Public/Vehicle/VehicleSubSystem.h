// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file VehicleSubSystem.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Vehicle/VehiclePawn.h"
#include "VehicleSubSystem.generated.h"

class AVehiclePawn;
class UGameUpdateSubSystem;
class FVehicleChaosSimCallback;

/**
 * World-level vehicle update coordinator.
 *
 * Vehicle pawns register here instead of owning individual Actor ticks. The subsystem gathers
 * per-vehicle state on the game thread, runs input/control math in parallel, and then applies
 * the resulting force integration back on the game thread in one deterministic update phase.
 */
UCLASS()
class V3DSIMULATOR_API UVehicleSubSystem : public UWorldSubsystem
{
    GENERATED_BODY()

public:
    UVehicleSubSystem();

    static UVehicleSubSystem* Get(const UObject* WorldContextObject);

    virtual void Initialize(FSubsystemCollectionBase& Collection) override;
    virtual void Deinitialize() override;

    void RegisterVehicle(AVehiclePawn* VehiclePawn);
    void UnregisterVehicle(AVehiclePawn* VehiclePawn);
    void UpdateVehiclesFromGameUpdate(float DeltaSeconds);

private:
    TArray<TWeakObjectPtr<AVehiclePawn>> Vehicles;
    // Reusable per-frame scratch buffers to eliminate GT heap churn across ticks.
    TArray<TWeakObjectPtr<AVehiclePawn>> ScratchVehiclePtrs;
    TArray<AVehiclePawn::FVehicleParallelControlInput> ScratchControlInputs;
    TArray<AVehiclePawn::FVehicleParallelControlOutput> ScratchControlOutputs;
    TArray<AVehiclePawn::FVehicleAsyncStepSnapshot> ScratchAsyncSnapshots;
    int32 GameUpdateHandle = INDEX_NONE;
    FVehicleChaosSimCallback* ChaosSimCallback = nullptr;

    void RegisterGameUpdate();
    void UnregisterGameUpdate();
    void EnsureChaosSimCallbackRegistered();
    void UnregisterChaosSimCallback();
    void CompactVehicles();
};
