// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// 512 m world-object voxel streaming backed by one random-access .dat file.

/**
 * @file WorldObjectStreamingSubsystem.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "System/EntityArchive.h"
#include "WorldObjectStreamingSubsystem.generated.h"

/**
 * Owns Data/WorldName.dat. Disk work uses immutable snapshots on tracked workers; actor
 * creation/destruction and maps stay game-thread-only. Periodic writes are coalesced to one-second
 * checkpoints; unload/stop still flush immediately. A change made during a commit advances its
 * revision so a newer snapshot follows it.
 */
UCLASS()
class V3DSIMULATOR_API UWorldObjectStreamingSubsystem final : public UTickableWorldSubsystem
{
    GENERATED_BODY()

public:
    static constexpr double ChunkSizeCentimeters = 51200.0;

    virtual void Deinitialize() override;
    virtual void Tick(float DeltaTime) override;
    virtual TStatId GetStatId() const override;
    virtual bool IsTickable() const override { return bRunning && !HasAnyFlags(RF_ClassDefaultObject); }

    /** Opens and validates the save directory on a worker. Active-session completion runs on the game thread. */
    void Start(const FString& InWorldRoot, float InLoadRadiusMeters = 512.0f,
        TFunction<void(bool, FString)> OnReady = {});
    /** Applies a new settings-derived radius without reopening the .dat archive. */
    void SetLoadRadiusMeters(float InLoadRadiusMeters);
    void Stop();
    bool IsRunning() const { return bRunning; }
    /** Gates DynamicActor/Vehicle spawning until static world meshes finish loading (Phase 1 -> Phase 2). */
    void SetDynamicSpawnsAllowed(bool bAllowed);
    bool AreDynamicSpawnsAllowed() const { return bDynamicSpawnsAllowed; }
    /** Suspends physics/tick simulation on spawned dynamic actors while Host/Singleplayer world loading is active. */
    void SetLoadingSimulationSuspended(bool bSuspended);
    bool IsLoadingSimulationSuspended() const { return bLoadingSimulationSuspended; }
    /** A repeatedly unreadable .dat range is a startup failure, never an empty/successful chunk. */
    const FString& GetInitialLoadFailure() const { return InitialLoadFailure; }
    /** Compact game-thread diagnostic for the loading overlay's final restoration stage. */
    FString DescribeLoadingState() const;
    bool IsInitialAreaReady() const
    {
        // A failed range remains non-ready while its throttled retry loop is active; reporting ready
        // here could let shutdown save over state that was never successfully restored.
        return bRunning && ActiveLoads == 0 && PendingLoads.IsEmpty()
            && LoadingChunks.IsEmpty() && FailedLoadRetryAt.IsEmpty() && !HasPendingSpawns();
    }
    bool IsLocationLoaded(const FVector& WorldLocation) const;
    /** True only when every chunk in the configured streaming radius around WorldLocation is resident. */
    bool IsAreaLoaded(const FVector& WorldLocation, float RadiusMeters = -1.0f) const;
    /** Boundary crossing prefetch. The transient chunk is saved and released after the object moves. */
    void EnsureLocationLoaded(const FVector& WorldLocation);
    /** Adds a second observer without moving the player, used by spawn/teleport destination preloading. */
    void SetPriorityStreamingFocus(const FVector& WorldLocation);
    void ClearPriorityStreamingFocus();
    FWorldChunkCoordinate ToChunk(const FVector& WorldLocation) const;

    /** Registers a newly placed entity in the sole entity chunk store. */
    bool RegisterPlacedObject(AActor* Actor, const FGuid& ModelUUID);
    void UnregisterObject(AActor* Actor, bool bKeepPersistentRecord);
    void MarkObjectChanged(AActor* Actor);
    void RequestObjectCheckpoint();
    /** Loaded placements only; never reads .dat or loads the world to resolve a command. */
    AActor* FindLoadedEntity(const FGuid& EntityUUID);
    UFUNCTION(BlueprintPure, Category="Simulation|Commands")
    FGuid GetEntityUUID(AActor* Actor) const;

    /** Loads the non-spatial dynamic state from the same .dat commit log. */
    void LoadRuntimeStateAsync(
        TFunction<void(bool, bool, FWorldRuntimeState, FString)> Callback);

    /** Final synchronous checkpoint for application suspension or level teardown. */
    bool SaveRuntimeStateBlocking(const FWorldRuntimeState& State, FString& Error);
    /** Queues a detached player/time snapshot. Completion is delivered on the game thread. */
    bool SaveRuntimeStateAsync(
        FWorldRuntimeState State,
        FSafeFileIO::FWriteCallback Callback = FSafeFileIO::FWriteCallback());

private:
    friend class FV3DTransientChunkLifetimeTest;
    friend class FV3DStationaryChunkRetryTest;

    struct FRuntimeChunk
    {
        TArray<FWorldChunkObject> Objects;
        TArray<TWeakObjectPtr<AActor>> Actors;
        // Only not-yet-spawned rows are queued. Entries remain durable while work is sliced.
        TArray<int32> PendingSpawnIndices;
        uint64 InstallId = 0;
        bool bSpawnInFlight = false;
        void RemoveRowAtSwap(int32 Index)
        {
            const int32 Last = Objects.Num() - 1;
            PendingSpawnIndices.RemoveSingleSwap(Index, EAllowShrinking::No);
            if (Index != Last)
                for (int32& Pending : PendingSpawnIndices) if (Pending == Last) Pending = Index;
            Actors.RemoveAtSwap(Index, 1, EAllowShrinking::No);
            Objects.RemoveAtSwap(Index, 1, EAllowShrinking::No);
        }
        uint64 Revision = 0;
        uint64 SavingRevision = 0;
        double NextPeriodicSaveAt = 0.0;
        bool bDirty = false;
        bool bSaving = false;
        bool bUnloadAfterSave = false;
        bool bTransientBoundaryLoad = false;
        double TransientKeepAliveUntil = 0.0;
    };

    struct FPendingLoad
    {
        FWorldChunkCoordinate Coordinate;
        bool bTransientBoundaryLoad = false;
        double DistanceSq = 0.0;
    };

    struct FPendingRegistration
    {
        TWeakObjectPtr<AActor> Actor;
        FGuid EntityUUID;
        FGuid ModelUUID;
        FWorldChunkCoordinate Coordinate;
    };

    bool HasPendingSpawns() const;
    void PumpSpawns();
    uint64 NextInstallId = 1;
    int32 SpawnRoundRobin = 0;
    bool bHasSpawnCandidates = false;

    FString WorldRoot;
    TSharedPtr<FEntityArchiveStore, ESPMode::ThreadSafe> Archive;
    float LoadRadiusCentimeters = 51200.0f;
    uint64 Generation = 0;
    bool bRunning = false;
    bool bInitialAreaReadyOnce = false;
    bool bDynamicSpawnsAllowed = false;
    bool bLoadingSimulationSuspended = false;
    TArray<TWeakObjectPtr<AActor>> LoadingSuspendedActors;
    bool bStopInProgress = false;
    // Keep across Stop/Start: a nested session must wait for the current tick stack to unwind.
    bool bTickInProgress = false;
    bool bHasPriorityStreamingFocus = false;
    FVector PriorityStreamingFocus = FVector::ZeroVector;
    float DesiredRefreshAccumulator = 0.0f;
    int32 ActiveLoads = 0;
    double NextSaveAttemptAt = 0.0;
    static constexpr int32 MaxConcurrentLoads = 8;
    static constexpr double PeriodicSaveIntervalSeconds = 1.0;
    static constexpr double FailedLoadRetryDelaySeconds = 1.0;
    static constexpr double TransientChunkKeepAliveSeconds = 2.0;
    static constexpr float DesiredRefreshIntervalSeconds = 0.50f;
    TArray<FWorldChunkCoordinate> LastDesiredObserverChunks;
    bool bHasLastDesiredSnapshot = false;
    bool bLastDesiredPriorityFocus = false;
    FWorldChunkCoordinate LastDesiredPriorityChunk{};
    float LastDesiredLoadRadiusCm = 0.0f;

    TMap<FWorldChunkCoordinate, FRuntimeChunk> LoadedChunks;
    TSet<FWorldChunkCoordinate> LoadingChunks;
    TSet<FWorldChunkCoordinate> DesiredChunks;
    TArray<FPendingLoad> PendingLoads;
    /** Corrupt/transient reads are throttled instead of being re-enqueued every frame. */
    TMap<FWorldChunkCoordinate, double> FailedLoadRetryAt;
    TMap<FWorldChunkCoordinate, int32> FailedLoadAttempts;
    FString InitialLoadFailure;
    static constexpr int32 MaxChunkReadAttempts = 3;
    /** Objects accepted while their destination chunk is still loading. */
    TArray<FPendingRegistration> PendingRegistrations;
    TMap<FGuid, TWeakObjectPtr<AActor>> CommandEntityIndex;
    double NextCommandIndexAt = 0;

    void RebuildDesiredChunks();
    void UnloadDistantChunks();
    void QueueLoad(const FWorldChunkCoordinate& Coordinate, bool bTransientBoundaryLoad);
    void PumpLoads();
    /** Retry cooldowns advance even when the cached observer/radius snapshot is unchanged. */
    void RetryFailedLoads();
    /** Installs one validated payload (including a known-empty cell) on the game thread. */
    void InstallLoadedChunk(const FWorldChunkCoordinate& Coordinate, bool bTransientBoundaryLoad,
        TArray<FWorldChunkObject>&& Entities);
    void FinishLoad(const FWorldChunkCoordinate& Coordinate, bool bTransientBoundaryLoad,
        bool bSuccess, TArray<FWorldChunkObject>&& Entities, FString&& Error, uint64 RequestGeneration);
    AActor* SpawnObject(const FWorldChunkObject& Object);
    void UpdateObjectsAndCrossings();
    void UpdateDynamicActorSimulationDistances();
    /** Publishes all eligible coordinates beneath one .dat commit footer. */
    void BeginSaveBatch(const TArray<FWorldChunkCoordinate>& Coordinates);
    void CompleteSave(const FWorldChunkCoordinate& Coordinate, uint64 SavedRevision,
        uint64 SavedGeneration, const FSafeFileWriteResult& Result);
    void RequestUnload(const FWorldChunkCoordinate& Coordinate);
    void FinalizeUnload(const FWorldChunkCoordinate& Coordinate);
    FWorldChunkObject SnapshotActor(
        AActor* Actor,
        const FGuid& EntityUUID,
        const FGuid& ModelUUID) const;
    bool IsPersistableEntity(const FGuid& UUID) const;
    bool HasPersistenceAuthority() const;
};
