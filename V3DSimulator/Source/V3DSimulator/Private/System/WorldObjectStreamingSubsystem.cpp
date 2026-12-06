// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file WorldObjectStreamingSubsystem.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "System/WorldObjectStreamingSubsystem.h"
#include "System/V3DStreamingBudget.h"
#include "Gravity/GravityFieldComponent.h"

#include "Components/PrimitiveComponent.h"
#include "Dom/JsonValue.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Templates/UnrealTemplate.h"
#include "Model/DynamicActor.h"
#include "Model/StaticActor.h"
#include "System/V3DSimulatorGameInstance.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "Simulator/ModelDatabaseSubsystem.h"
#include "System/MultiplayerWorldSubSystem.h"
#include "System/GameManagerSubSystem.h"
#include "System/SimulatorFileServices.h"
#include "System/SafeFileIO.h"
#include "System/StreamingMovementGateSubsystem.h"
#include "Vehicle/VehiclePawn.h"
#include "System/V3DRuntimeSafety.h"

namespace
{
    bool HasDynamicDifference(const FWorldChunkObject& A, const FWorldChunkObject& B)
    {
        return !A.Location.Equals(B.Location, 0.1)
            || !A.Rotation.Equals(B.Rotation, 0.0001)
            || !A.Scale.Equals(B.Scale, 0.0001)
            || !A.Velocity.Equals(B.Velocity, 0.1)
            || !A.AngularVelocity.Equals(B.AngularVelocity, 0.001)
            || !(A.GravityField == B.GravityField);
    }

    // Most entities remain in their original chunk. Build an index only when arrivals need
    // to be merged with an existing destination, preserving one snapshot per placement UUID.
    void MergeEntities(TArray<FWorldChunkObject>& Destination, const TArray<FWorldChunkObject>& Incoming)
    {
        TMap<FGuid, int32> Indices;
        Indices.Reserve(Destination.Num());
        for (int32 Index = 0; Index < Destination.Num(); ++Index)
            Indices.Add(Destination[Index].EntityUUID, Index);
        for (const FWorldChunkObject& Row : Incoming)
        {
            if (const int32* Index = Indices.Find(Row.EntityUUID)) Destination[*Index] = Row;
            else Indices.Add(Row.EntityUUID, Destination.Add(Row));
        }
    }

}

TStatId UWorldObjectStreamingSubsystem::GetStatId() const
{
    RETURN_QUICK_DECLARE_CYCLE_STAT(UWorldObjectStreamingSubsystem, STATGROUP_Tickables);
}

bool UWorldObjectStreamingSubsystem::HasPersistenceAuthority() const
{
    const UWorld* World = GetWorld();
    return World && World->GetNetMode() != NM_Client;
}

FWorldChunkCoordinate UWorldObjectStreamingSubsystem::ToChunk(const FVector& Location) const
{
    // Clamp finite world coordinates before converting them to integer grid coordinates.
    const auto ToChunkAxis = [](const double AxisCentimeters)
    {
        if (!FMath::IsFinite(AxisCentimeters)) return int32(0);
        const double Index = FMath::Clamp(AxisCentimeters / ChunkSizeCentimeters,
            static_cast<double>(MIN_int32), static_cast<double>(MAX_int32));
        return static_cast<int32>(FMath::FloorToInt(Index));
    };
    return {
        ToChunkAxis(Location.X),
        ToChunkAxis(Location.Y),
        ToChunkAxis(Location.Z)};
}

void UWorldObjectStreamingSubsystem::Start(const FString& InWorldRoot, const float InLoadRadiusMeters,
    TFunction<void(bool, FString)> OnReady)
{
    check(IsInGameThread());
    if (bStopInProgress)
    {
        if (OnReady) OnReady(false, TEXT("The previous world is stopping"));
        return;
    }
    Stop();
    WorldRoot = InWorldRoot.TrimStartAndEnd().IsEmpty() ? FString() : FSafeFileIO::NormalizeFilePath(InWorldRoot);
    if (WorldRoot.IsEmpty())
    {
        if (OnReady) OnReady(false, TEXT("Invalid .dat world root"));
        return;
    }

    SetLoadRadiusMeters(InLoadRadiusMeters);
    bDynamicSpawnsAllowed = !HasPersistenceAuthority();
    bLoadingSimulationSuspended = HasPersistenceAuthority();
    LoadingSuspendedActors.Reset();
    if (!HasPersistenceAuthority())
    {
        // Clients receive authoritative entities through replication.
        bRunning = true;
        if (OnReady) OnReady(true, FString());
        return;
    }

    const uint64 RequestGeneration = Generation;
    const TWeakObjectPtr<UWorldObjectStreamingSubsystem> WeakThis(this);
    const bool bQueued = FSafeFileIO::RunTrackedWorker([WeakThis, Root = WorldRoot, RequestGeneration, OnReady]() mutable
    {
        FString Error;
        auto Store = FEntityArchiveStore::Open(Root, true, Error);
        FSafeFileIO::DispatchTrackedGameThread([WeakThis, RequestGeneration, Store = MoveTemp(Store),
            Error = MoveTemp(Error), OnReady = MoveTemp(OnReady)]() mutable
        {
            auto* Self = WeakThis.Get();
            if (!Self || Self->Generation != RequestGeneration) return;
            Self->Archive = MoveTemp(Store);
            Self->bRunning = Self->Archive.IsValid();
            if (Self->bRunning)
            {
                Self->DesiredRefreshAccumulator = DesiredRefreshIntervalSeconds;
                Self->RebuildDesiredChunks();
                Self->PumpLoads();
            }
            if (Self->Generation == RequestGeneration && OnReady) OnReady(Self->bRunning, MoveTemp(Error));
        });
    });
    if (!bQueued && OnReady) OnReady(false, TEXT("The .dat open queue is shutting down"));
}

void UWorldObjectStreamingSubsystem::SetLoadRadiusMeters(const float InLoadRadiusMeters)
{
    check(IsInGameThread());
    const float RequestedRadiusMeters = FMath::IsFinite(InLoadRadiusMeters)
        ? InLoadRadiusMeters : 512.0f;
    const float NewRadiusCentimeters = FMath::Clamp(
        RequestedRadiusMeters * 100.0f, 5000.0f, 204800.0f);
    if (FMath::IsNearlyEqual(NewRadiusCentimeters, LoadRadiusCentimeters, 1.0f))
    {
        return;
    }
    LoadRadiusCentimeters = NewRadiusCentimeters;
    if (bRunning)
    {
        bHasLastDesiredSnapshot = false;
        DesiredRefreshAccumulator = DesiredRefreshIntervalSeconds;
        RebuildDesiredChunks();
        PumpLoads();
    }
}

void UWorldObjectStreamingSubsystem::Stop()
{
    check(IsInGameThread());
    if (bStopInProgress) return;
    TGuardValue<bool> StopGuard(bStopInProgress, true);
    ++Generation;
    bRunning = false;
    bInitialAreaReadyOnce = false;
    bDynamicSpawnsAllowed = false;
    bLoadingSimulationSuspended = false;
    LoadingSuspendedActors.Reset();
    CommandEntityIndex.Empty(); NextCommandIndexAt = 0;
    bHasPriorityStreamingFocus = false;
    PriorityStreamingFocus = FVector::ZeroVector;
    bHasLastDesiredSnapshot = false;
    LastDesiredObserverChunks.Reset();
    PendingLoads.Empty();
    LoadingChunks.Empty();
    DesiredChunks.Empty();
    FailedLoadRetryAt.Empty();
    FailedLoadAttempts.Empty();
    InitialLoadFailure.Reset();
    ActiveLoads = 0;
    NextSaveAttemptAt = 0.0;
    bHasSpawnCandidates = false;

    // Rebuild the changed portion of the spatial index from final actor transforms. Reserving one
    // write order per touched coordinate supersedes older in-flight snapshots; publishing the whole
    // set under one footer also keeps shutdown-time boundary crossings atomic.
    const TSharedPtr<FEntityArchiveStore, ESPMode::ThreadSafe> Store = Archive;
    const bool bCanPersist = Store.IsValid() && HasPersistenceAuthority();
    // EndPlay can call UnregisterObject and invalidate the subsystem's arrays during Destroy().
    // Take ownership of the outgoing session before publishing any destruction callbacks.
    auto StoppingChunks = MoveTemp(LoadedChunks);
    auto StoppingRegistrations = MoveTemp(PendingRegistrations);
    if (bCanPersist)
    {
        TMap<FWorldChunkCoordinate, TArray<FWorldChunkObject>> Arrivals;
        TSet<FWorldChunkCoordinate> ChangedCoordinates;
        TSet<FWorldChunkCoordinate> NeedsDiskMerge;
        for (auto& Pair : StoppingChunks)
        {
            const FWorldChunkCoordinate Source = Pair.Key;
            FRuntimeChunk& Chunk = Pair.Value;
            if (Chunk.bDirty || Chunk.bSaving || Chunk.Revision != Chunk.SavingRevision)
                ChangedCoordinates.Add(Source);

            bool bDepartures = false;
            for (int32 Index = 0; Index < Chunk.Objects.Num(); ++Index)
            {
                FWorldChunkObject& Row = Chunk.Objects[Index];
                if (Chunk.Actors.IsValidIndex(Index))
                {
                    if (AActor* Actor = Chunk.Actors[Index].Get())
                    {
                        const auto Snapshot = SnapshotActor(Actor, Row.EntityUUID, Row.ModelUUID);
                        if (HasDynamicDifference(Row, Snapshot)) ChangedCoordinates.Add(Source);
                        Row = Snapshot;
                    }
                }
                const auto Destination = ToChunk(Row.Location);
                if (!(Destination == Source))
                {
                    Arrivals.FindOrAdd(Destination).Add(Row);
                    ChangedCoordinates.Add(Source);
                    ChangedCoordinates.Add(Destination);
                    if (!StoppingChunks.Contains(Destination)) NeedsDiskMerge.Add(Destination);
                    bDepartures = true;
                }
            }
            if (bDepartures)
                Chunk.Objects.RemoveAll([this, Source](const FWorldChunkObject& Row) { return !(ToChunk(Row.Location) == Source); });
        }

        // A placement can be accepted while its destination range is loading. Include it in the same
        // final transaction; unloaded destinations are range-read and merged by the worker first.
        for (const FPendingRegistration& Pending : StoppingRegistrations)
        {
            if (AActor* Actor = Pending.Actor.Get())
            {
                const FWorldChunkObject Snapshot = SnapshotActor(
                    Actor, Pending.EntityUUID, Pending.ModelUUID);
                const FWorldChunkCoordinate Destination = ToChunk(Snapshot.Location);
                Arrivals.FindOrAdd(Destination).Add(Snapshot);
                ChangedCoordinates.Add(Destination);
                if (!StoppingChunks.Contains(Destination)) NeedsDiskMerge.Add(Destination);
            }
        }

        TMap<FWorldChunkCoordinate, TArray<FWorldChunkObject>> CommitSnapshots;
        TMap<FWorldChunkCoordinate, uint64> WriteOrders;
        if (!ChangedCoordinates.IsEmpty())
        {
            for (const FWorldChunkCoordinate& Coordinate : ChangedCoordinates)
            {
                auto& Rows = CommitSnapshots.Add(Coordinate);
                if (auto* Chunk = StoppingChunks.Find(Coordinate)) Rows = MoveTemp(Chunk->Objects);
                if (const auto* Incoming = Arrivals.Find(Coordinate)) MergeEntities(Rows, *Incoming);
                WriteOrders.Add(Coordinate, Store->ReserveChunkWrite(Coordinate));
            }
            Store->FinishSession(
                [CommitSnapshots = MoveTemp(CommitSnapshots), WriteOrders = MoveTemp(WriteOrders),
                    NeedsDiskMerge = MoveTemp(NeedsDiskMerge)](FEntityArchiveStore& FinalStore) mutable
            {
                // Only destinations absent from memory require an on-demand disk merge. This prevents
                // a teleport or last-frame placement from overwriting entities already in that chunk.
                for (const FWorldChunkCoordinate& Coordinate : NeedsDiskMerge)
                {
                    TArray<FWorldChunkObject> Existing;
                    FString Error;
                    if (!FinalStore.LoadChunk(Coordinate, Existing, Error))
                    {
                        UE_LOG(LogTemp, Error,
                            TEXT("Final .dat destination could not be merged; the prior generation remains active. Reason=%s"),
                            *Error);
                        return;
                    }
                    const TArray<FWorldChunkObject>& Incoming = CommitSnapshots.FindChecked(Coordinate);
                    MergeEntities(Existing, Incoming);
                    CommitSnapshots.Add(Coordinate, MoveTemp(Existing));
                }
                const FSafeFileWriteResult Result = FinalStore.SaveChunks(CommitSnapshots, WriteOrders);
                if (!Result.IsSuccess())
                {
                    UE_LOG(LogTemp, Error,
                        TEXT("Final .dat batch was not committed. File=%s Reason=%s"),
                        *Result.Path, *Result.Error);
                }
            });
        }
    }
    for (const FPendingRegistration& Pending : StoppingRegistrations)
        if (AActor* Actor = Pending.Actor.Get()) Actor->Destroy();
    for (TPair<FWorldChunkCoordinate, FRuntimeChunk>& Pair : StoppingChunks)
    {
        FRuntimeChunk& Chunk = Pair.Value;
        for (const TWeakObjectPtr<AActor>& Actor : Chunk.Actors)
            if (Actor.IsValid()) Actor->Destroy();
    }
    Archive.Reset();
    WorldRoot.Reset();
    DesiredRefreshAccumulator = 0.0f;
}

void UWorldObjectStreamingSubsystem::Deinitialize()
{
    Stop();
    Super::Deinitialize();
}

bool UWorldObjectStreamingSubsystem::IsLocationLoaded(const FVector& WorldLocation) const
{
    if (bRunning && !HasPersistenceAuthority()) return true;
    const FRuntimeChunk* Chunk = LoadedChunks.Find(ToChunk(WorldLocation));
    return Chunk && !Chunk->bSpawnInFlight && Chunk->PendingSpawnIndices.IsEmpty();
}

bool UWorldObjectStreamingSubsystem::IsAreaLoaded(
    const FVector& WorldLocation,
    const float RadiusMeters) const
{
    check(IsInGameThread());
    if (!bRunning) return false;
    if (!HasPersistenceAuthority()) return true;
    if (!FMath::IsFinite(WorldLocation.X)
        || !FMath::IsFinite(WorldLocation.Y)
        || !FMath::IsFinite(WorldLocation.Z))
    {
        return false;
    }

    const double RadiusCentimeters = RadiusMeters >= 0.0f && FMath::IsFinite(RadiusMeters)
        ? FMath::Clamp(static_cast<double>(RadiusMeters) * 100.0,
            12800.0, 204800.0)
        : static_cast<double>(LoadRadiusCentimeters);
    const int32 Radius = FMath::CeilToInt(RadiusCentimeters / ChunkSizeCentimeters);
    const double RadiusSq = FMath::Square(RadiusCentimeters);
    const FWorldChunkCoordinate Center = ToChunk(WorldLocation);

    for (int32 DeltaZ = -Radius; DeltaZ <= Radius; ++DeltaZ)
    {
        for (int32 DeltaY = -Radius; DeltaY <= Radius; ++DeltaY)
        {
            for (int32 DeltaX = -Radius; DeltaX <= Radius; ++DeltaX)
            {
                const int32 X = static_cast<int32>(FMath::Clamp<int64>(
                    static_cast<int64>(Center.X) + DeltaX, MIN_int32, MAX_int32));
                const int32 Y = static_cast<int32>(FMath::Clamp<int64>(
                    static_cast<int64>(Center.Y) + DeltaY, MIN_int32, MAX_int32));
                const int32 Z = static_cast<int32>(FMath::Clamp<int64>(
                    static_cast<int64>(Center.Z) + DeltaZ, MIN_int32, MAX_int32));
                const FVector ChunkCenter((X + 0.5) * ChunkSizeCentimeters,
                    (Y + 0.5) * ChunkSizeCentimeters, (Z + 0.5) * ChunkSizeCentimeters);
                const FWorldChunkCoordinate Coord{X, Y, Z};
                const FRuntimeChunk* Chunk = LoadedChunks.Find(Coord);
                if (FBox(ChunkCenter - FVector(ChunkSizeCentimeters * 0.5),
                    ChunkCenter + FVector(ChunkSizeCentimeters * 0.5)).ComputeSquaredDistanceToPoint(WorldLocation) <= RadiusSq
                    && FailedLoadAttempts.FindRef(Coord) < MaxChunkReadAttempts
                    && (!Chunk || Chunk->bSpawnInFlight || !Chunk->PendingSpawnIndices.IsEmpty()))
                {
                    return false;
                }
            }
        }
    }
    return true;
}

void UWorldObjectStreamingSubsystem::EnsureLocationLoaded(const FVector& WorldLocation)
{
    check(IsInGameThread());
    if (!bRunning || !HasPersistenceAuthority() || !FMath::IsFinite(WorldLocation.X)
        || !FMath::IsFinite(WorldLocation.Y) || !FMath::IsFinite(WorldLocation.Z)) return;
    const FWorldChunkCoordinate Coordinate = ToChunk(WorldLocation);
    if (FRuntimeChunk* Existing = LoadedChunks.Find(Coordinate))
    {
        if (Existing->bTransientBoundaryLoad)
        {
            Existing->TransientKeepAliveUntil = FPlatformTime::Seconds() + TransientChunkKeepAliveSeconds;
            Existing->bUnloadAfterSave = false;
        }
    }
    else if (!LoadingChunks.Contains(Coordinate))
    {
        QueueLoad(Coordinate, true);
        PumpLoads();
    }
}

void UWorldObjectStreamingSubsystem::SetPriorityStreamingFocus(const FVector& WorldLocation)
{
    check(IsInGameThread());
    if (!bRunning
        || !FMath::IsFinite(WorldLocation.X)
        || !FMath::IsFinite(WorldLocation.Y)
        || !FMath::IsFinite(WorldLocation.Z))
    {
        return;
    }
    if (bHasPriorityStreamingFocus && PriorityStreamingFocus.Equals(WorldLocation, 1.0))
    {
        if (HasPersistenceAuthority())
        {
            PumpLoads();
            PumpSpawns();
        }
        return;
    }

    bHasPriorityStreamingFocus = true;
    PriorityStreamingFocus = WorldLocation;
    if (HasPersistenceAuthority())
    {
        RebuildDesiredChunks();
        PumpLoads();
    }
}

void UWorldObjectStreamingSubsystem::ClearPriorityStreamingFocus()
{
    check(IsInGameThread());
    if (!bHasPriorityStreamingFocus) return;
    bHasPriorityStreamingFocus = false;
    PriorityStreamingFocus = FVector::ZeroVector;
    bHasLastDesiredSnapshot = false;
    LastDesiredObserverChunks.Reset();
    if (bRunning && HasPersistenceAuthority())
    {
        RebuildDesiredChunks();
        PumpLoads();
    }
}

void UWorldObjectStreamingSubsystem::RebuildDesiredChunks()
{
    UWorld* World = GetWorld();
    if (!World) return;
    TArray<FWorldChunkCoordinate> CurrentObserverChunks;
    TArray<FVector, TInlineAllocator<4>> Observers;
    for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
    {
        const APlayerController* Controller = It->Get();
        const APawn* Pawn = Controller ? Controller->GetPawn() : nullptr;
        if (IsValid(Pawn))
        {
            const FVector Loc = Pawn->GetActorLocation();
            if (FMath::IsFinite(Loc.X) && FMath::IsFinite(Loc.Y) && FMath::IsFinite(Loc.Z))
            {
                CurrentObserverChunks.Add(ToChunk(Loc));
                Observers.Add(Loc);
            }
        }
    }
    const FWorldChunkCoordinate CurrentPriorityChunk = bHasPriorityStreamingFocus ? ToChunk(PriorityStreamingFocus) : FWorldChunkCoordinate{};
    if (bHasLastDesiredSnapshot
        && bLastDesiredPriorityFocus == bHasPriorityStreamingFocus
        && (!bHasPriorityStreamingFocus || LastDesiredPriorityChunk == CurrentPriorityChunk)
        && FMath::IsNearlyEqual(LastDesiredLoadRadiusCm, LoadRadiusCentimeters, 1.0f)
        && LastDesiredObserverChunks == CurrentObserverChunks)
    {
        // Speculative cells keep aging while the observer stays in the same chunk.
        UnloadDistantChunks();
        return;
    }
    bHasLastDesiredSnapshot = true;
    bLastDesiredPriorityFocus = bHasPriorityStreamingFocus;
    LastDesiredPriorityChunk = CurrentPriorityChunk;
    LastDesiredLoadRadiusCm = LoadRadiusCentimeters;
    LastDesiredObserverChunks = MoveTemp(CurrentObserverChunks);
    TSet<FWorldChunkCoordinate> NewDesired;
    const int32 Radius = FMath::CeilToInt(LoadRadiusCentimeters / ChunkSizeCentimeters);
    const int32 Diameter = Radius * 2 + 1;
    // Reserve the one-observer cube up front. The spherical distance check will use less, and
    // additional players can grow normally without penalizing the dominant single-player path.
    NewDesired.Reserve(Diameter * Diameter * Diameter);
    const double RadiusSq = FMath::Square(static_cast<double>(LoadRadiusCentimeters));
    const auto AddObserver = [this, Radius, RadiusSq, &NewDesired](const FVector& Observer)
    {
        const FWorldChunkCoordinate Center = ToChunk(Observer);
        for (int32 DeltaZ = -Radius; DeltaZ <= Radius; ++DeltaZ)
            for (int32 DeltaY = -Radius; DeltaY <= Radius; ++DeltaY)
                for (int32 DeltaX = -Radius; DeltaX <= Radius; ++DeltaX)
                {
                    const int32 X = static_cast<int32>(FMath::Clamp<int64>(
                        static_cast<int64>(Center.X) + DeltaX, MIN_int32, MAX_int32));
                    const int32 Y = static_cast<int32>(FMath::Clamp<int64>(
                        static_cast<int64>(Center.Y) + DeltaY, MIN_int32, MAX_int32));
                    const int32 Z = static_cast<int32>(FMath::Clamp<int64>(
                        static_cast<int64>(Center.Z) + DeltaZ, MIN_int32, MAX_int32));
                    const FVector ChunkCenter((X + 0.5) * ChunkSizeCentimeters,
                        (Y + 0.5) * ChunkSizeCentimeters, (Z + 0.5) * ChunkSizeCentimeters);
                    if (FBox(ChunkCenter - FVector(ChunkSizeCentimeters * 0.5),
                        ChunkCenter + FVector(ChunkSizeCentimeters * 0.5)).ComputeSquaredDistanceToPoint(Observer) <= RadiusSq)
                        NewDesired.Add({X, Y, Z});
                }
    };

    // Spawn/teleport preloading is additive: keep the current player neighborhood resident while
    // the destination is prepared, then drop the extra observer after the move completes.
    if (bHasPriorityStreamingFocus) Observers.Add(PriorityStreamingFocus);
    for (const FVector& Observer : Observers) AddObserver(Observer);
    // Field-bearing placements remain active even outside the visual streaming neighbourhood.
    // This uses a compact persisted source index, never a scan/read of every object chunk.
    if (Archive.IsValid())
    {
        TArray<FWorldChunkCoordinate> Sources;
        Archive->GetGravitySourceChunks(Sources);
        for (const auto& Coordinate : Sources) NewDesired.Add(Coordinate);
    }
    auto IsProtectedActiveActor = [](const AActor* Actor) -> bool
    {
        if (!IsValid(Actor)) return false;
        if (const AVehiclePawn* Vehicle = Cast<AVehiclePawn>(Actor))
        {
            if (Vehicle->IsOccupied()) return true;
        }
        if (const APawn* Pawn = Cast<APawn>(Actor))
        {
            if (Pawn->IsPlayerControlled()) return true;
        }
        if (const auto* Field = Actor->FindComponentByClass<UGravityFieldComponent>())
        {
            if (Field->GetSettingsRef().bEnabled) return true;
        }
        return false;
    };

    // Keep chunks hosting active gravity sources, occupied vehicles, or player-controlled pawns
    // resident until the actor cleanly migrates into its destination chunk or is vacated.
    for (const auto& Pair : LoadedChunks)
        for (const auto& WeakActor : Pair.Value.Actors)
            if (IsProtectedActiveActor(WeakActor.Get())) { NewDesired.Add(Pair.Key); break; }
    // Known-empty cells are installed synchronously by PumpLoads. Reserve all three containers so
    // the first 2-4 km radius does not repeatedly rehash on the game thread.
    int32 NewLoadCount = 0;
    for (const FWorldChunkCoordinate& Coordinate : NewDesired)
        if (!LoadedChunks.Contains(Coordinate) && !LoadingChunks.Contains(Coordinate)) ++NewLoadCount;
    if (NewLoadCount > 0)
    {
        LoadedChunks.Reserve(LoadedChunks.Num() + LoadingChunks.Num() + NewLoadCount);
        LoadingChunks.Reserve(LoadingChunks.Num() + NewLoadCount);
        PendingLoads.Reserve(PendingLoads.Num() + NewLoadCount);
    }
    for (const FWorldChunkCoordinate& Coordinate : NewDesired)
    {
        if (FRuntimeChunk* Existing = LoadedChunks.Find(Coordinate))
        {
            Existing->bTransientBoundaryLoad = false;
            // An observer may return while the departing cell's save is still active.
            Existing->bUnloadAfterSave = false;
        }
        else if (!LoadingChunks.Contains(Coordinate)) QueueLoad(Coordinate, false);
    }
    // TSet iteration has no spatial order. Keep the tail nearest-first for O(1) dispatch so
    // dense distant cells cannot occupy every disk slot before the player's collision area.
    const auto NearestDistanceSq = [&Observers](const FWorldChunkCoordinate& Coordinate)
    {
        const FVector Center((static_cast<double>(Coordinate.X) + 0.5) * ChunkSizeCentimeters,
            (static_cast<double>(Coordinate.Y) + 0.5) * ChunkSizeCentimeters,
            (static_cast<double>(Coordinate.Z) + 0.5) * ChunkSizeCentimeters);
        double Best = TNumericLimits<double>::Max();
        for (const FVector& Observer : Observers)
            Best = FMath::Min(Best, static_cast<double>(FVector::DistSquared(Center, Observer)));
        return Best;
    };
    for (FPendingLoad& Pending : PendingLoads) Pending.DistanceSq = NearestDistanceSq(Pending.Coordinate);
    PendingLoads.Sort([](const FPendingLoad& A, const FPendingLoad& B)
    {
        if (A.bTransientBoundaryLoad != B.bTransientBoundaryLoad) return !A.bTransientBoundaryLoad;
        return A.DistanceSq > B.DistanceSq;
    });
    // A caller can destroy a just-placed actor before its destination range finishes loading.
    // Remove that weak registration now so it cannot retain retry/readiness state indefinitely.
    PendingRegistrations.RemoveAllSwap(
        [](const FPendingRegistration& Pending)
        {
            return !Pending.Actor.IsValid();
        },
        EAllowShrinking::No);

    // A failed desired read remains part of initial readiness until it succeeds. Once neither an
    // observer nor a pending placement needs that coordinate, discard its retry marker so an old
    // corrupt far-away cell cannot hold the current area in a permanent loading state.
    for (auto It = FailedLoadRetryAt.CreateIterator(); It; ++It)
    {
        const FWorldChunkCoordinate FailedCoordinate = It.Key();
        const bool bHasPendingRegistration = PendingRegistrations.ContainsByPredicate(
            [&FailedCoordinate](const FPendingRegistration& Pending)
            {
                return Pending.Coordinate == FailedCoordinate;
            });
        if (!NewDesired.Contains(FailedCoordinate) && !bHasPendingRegistration)
        {
            FailedLoadAttempts.Remove(FailedCoordinate);
            It.RemoveCurrent();
        }
    }

    DesiredChunks = MoveTemp(NewDesired);
    UnloadDistantChunks();
}

void UWorldObjectStreamingSubsystem::UnloadDistantChunks()
{
    TArray<FWorldChunkCoordinate, TInlineAllocator<16>> NoLongerDesired;
    const double Now = FPlatformTime::Seconds();
    for (const TPair<FWorldChunkCoordinate, FRuntimeChunk>& Pair : LoadedChunks)
        if (!DesiredChunks.Contains(Pair.Key) && !Pair.Value.bUnloadAfterSave
            && (!Pair.Value.bTransientBoundaryLoad || Now >= Pair.Value.TransientKeepAliveUntil))
            NoLongerDesired.Add(Pair.Key);
    const uint64 Session = Generation;
    for (const FWorldChunkCoordinate& Coordinate : NoLongerDesired)
    {
        if (!bRunning || Generation != Session) break;
        if (!DesiredChunks.Contains(Coordinate)) RequestUnload(Coordinate);
    }
}

void UWorldObjectStreamingSubsystem::QueueLoad(const FWorldChunkCoordinate& Coordinate, const bool bTransient)
{
    if (LoadedChunks.Contains(Coordinate) || LoadingChunks.Contains(Coordinate)) return;
    if (FailedLoadAttempts.FindRef(Coordinate) >= MaxChunkReadAttempts) return;

    // Persistent corruption must not enqueue and log ten reads per second. A later rebuild or a
    // boundary check retries after this short cooldown while readiness remains explicitly false.
    if (const double* RetryAt = FailedLoadRetryAt.Find(Coordinate))
    {
        if (FPlatformTime::Seconds() < *RetryAt)
        {
            return;
        }
        FailedLoadRetryAt.Remove(Coordinate);
    }

    LoadingChunks.Add(Coordinate);
    PendingLoads.Add({Coordinate, bTransient});
}

void UWorldObjectStreamingSubsystem::PumpLoads()
{
    while (bRunning && ActiveLoads < MaxConcurrentLoads && PendingLoads.Num() > 0)
    {
        // Queue order is irrelevant because every requested chunk is independently versioned.
        // Pop from the tail to avoid shifting the remaining array on every dispatch.
        const FPendingLoad Request = PendingLoads.Pop(EAllowShrinking::No);
        const uint64 RequestGeneration = Generation;
        TWeakObjectPtr<UWorldObjectStreamingSubsystem> WeakThis(this);
        const TSharedPtr<FEntityArchiveStore, ESPMode::ThreadSafe> Store = Archive;
        const FWorldChunkCoordinate Coordinate = Request.Coordinate;
        const bool bTransient = Request.bTransientBoundaryLoad;

        const bool bHasPendingPlacement = PendingRegistrations.ContainsByPredicate(
            [&Coordinate](const FPendingRegistration& Value) { return Value.Coordinate == Coordinate; });
        if (!bTransient && !DesiredChunks.Contains(Coordinate) && !bHasPendingPlacement)
        {
            LoadingChunks.Remove(Coordinate);
            continue;
        }

        if (!Store.IsValid())
        {
            const double RetryAt = FPlatformTime::Seconds() + FailedLoadRetryDelaySeconds;
            LoadingChunks.Remove(Coordinate);
            FailedLoadRetryAt.Add(Coordinate, RetryAt);
            UE_LOG(LogTemp, Error,
                TEXT("Entity chunk request rejected because its archive store is closed. Chunk=(%d,%d,%d)"),
                Coordinate.X, Coordinate.Y, Coordinate.Z);
            for (const FPendingLoad& Pending : PendingLoads)
            {
                LoadingChunks.Remove(Pending.Coordinate);
                FailedLoadRetryAt.Add(Pending.Coordinate, RetryAt);
            }
            PendingLoads.Empty();
            break;
        }

        // Most cells in a large spherical streaming radius have never contained an entity. The
        // in-memory commit directory proves those cells are empty, so install them synchronously
        // and reserve the worker/OS range-read path only for coordinates that own a payload.
        if (!Store->ContainsChunk(Coordinate))
        {
            LoadingChunks.Remove(Coordinate);
            FailedLoadRetryAt.Remove(Coordinate);
            FailedLoadAttempts.Remove(Coordinate);
            InstallLoadedChunk(
                Coordinate, bTransient, TArray<FWorldChunkObject>());
            continue;
        }

        ++ActiveLoads; // Includes requests waiting for shared memory admission.
        const auto Reject = [WeakThis, Coordinate, RequestGeneration]()
        {
            UWorldObjectStreamingSubsystem* Self = WeakThis.Get();
            if (!Self || !Self->bRunning || Self->Generation != RequestGeneration) return;
            Self->ActiveLoads = FMath::Max(0, Self->ActiveLoads - 1);
            Self->LoadingChunks.Remove(Coordinate);
            Self->FailedLoadRetryAt.Add(Coordinate,
                FPlatformTime::Seconds() + FailedLoadRetryDelaySeconds);
            // Tick retries; never recursively pump a synchronously rejected queue.
            UE_LOG(LogTemp, Warning, TEXT("Entity chunk deferred after streaming worker/admission rejection. Chunk=(%d,%d,%d)"),
                Coordinate.X, Coordinate.Y, Coordinate.Z);
        };
        // Dynamic .dat ranges share the same transient memory budget as baked meshes/textures.
        // Eight legal 256 MiB cells must not allocate alongside all baked terrain builds at once.
        FV3DStreamingBudget::Enqueue(this,
            [Store, Coordinate]() { return Store->EstimateChunkLoadBytes(Coordinate); },
            [WeakThis, Store, Coordinate, bTransient, RequestGeneration, Reject](FV3DStreamingBudget::FPermit Permit) mutable
            {
                const bool bQueued = FSafeFileIO::RunTrackedWorker(
                    [WeakThis, Store, Coordinate, bTransient, RequestGeneration, Permit]() mutable
                    {
                        TArray<FWorldChunkObject> Entities;
                        FString Error;
                        const bool bSuccess = Store->LoadChunk(Coordinate, Entities, Error, Permit->Bytes);
                        FSafeFileIO::DispatchTrackedGameThread(
                            [WeakThis, Coordinate, bTransient, RequestGeneration, bSuccess, Permit,
                                Entities = MoveTemp(Entities), Error = MoveTemp(Error)]() mutable
                            {
                                if (UWorldObjectStreamingSubsystem* Self = WeakThis.Get())
                                    Self->FinishLoad(Coordinate, bTransient, bSuccess,
                                        MoveTemp(Entities), MoveTemp(Error), RequestGeneration);
                            });
                    });
                if (!bQueued) Reject();
            }, Reject,
            [WeakThis, RequestGeneration]()
            {
                const UWorldObjectStreamingSubsystem* Self = WeakThis.Get();
                return Self && Self->bRunning && Self->Generation == RequestGeneration;
            });
    }
}

void UWorldObjectStreamingSubsystem::RetryFailedLoads()
{
    check(IsInGameThread());
    if (FailedLoadRetryAt.IsEmpty()) return;
    const double Now = FPlatformTime::Seconds();
    TArray<FPendingLoad, TInlineAllocator<8>> Due;
    for (auto It = FailedLoadRetryAt.CreateIterator(); It; ++It)
    {
        const FWorldChunkCoordinate Coordinate = It.Key();
        const bool bDesired = DesiredChunks.Contains(Coordinate);
        const bool bPendingPlacement = PendingRegistrations.ContainsByPredicate(
            [&Coordinate](const FPendingRegistration& Pending)
            { return Pending.Actor.IsValid() && Pending.Coordinate == Coordinate; });
        if (!bDesired && !bPendingPlacement)
        {
            // Cancelled speculative cells must not retain the startup barrier indefinitely.
            FailedLoadAttempts.Remove(Coordinate);
            It.RemoveCurrent();
        }
        else if (Now >= It.Value() && FailedLoadAttempts.FindRef(Coordinate) < MaxChunkReadAttempts)
        {
            Due.Add({Coordinate, !bDesired});
        }
    }
    // QueueLoad removes retry markers, so it must run after the map iterator is gone.
    for (const FPendingLoad& Request : Due)
        QueueLoad(Request.Coordinate, Request.bTransientBoundaryLoad);
}

FString UWorldObjectStreamingSubsystem::DescribeLoadingState() const
{
    check(IsInGameThread());
    int32 PendingSpawns = 0;
    for (const auto& Pair : LoadedChunks)
        PendingSpawns += Pair.Value.PendingSpawnIndices.Num() + (Pair.Value.bSpawnInFlight ? 1 : 0);
    return FString::Printf(TEXT("Chunks running=%d resident=%d queued=%d active=%d retry=%d spawns=%d"),
        bRunning, LoadedChunks.Num(), PendingLoads.Num(), ActiveLoads, FailedLoadRetryAt.Num(), PendingSpawns);
}

void UWorldObjectStreamingSubsystem::InstallLoadedChunk(
    const FWorldChunkCoordinate& Coordinate,
    const bool bTransient,
    TArray<FWorldChunkObject>&& Entities)
{
    check(IsInGameThread());

    // This is the sole map-install path for both file-backed and known-empty coordinates. Keeping
    // actor-array alignment and pending-registration transfer together prevents index aliasing.
    FRuntimeChunk& Chunk = LoadedChunks.Add(Coordinate);
    Chunk.Objects = MoveTemp(Entities);
    Chunk.Actors.SetNum(Chunk.Objects.Num());
    Chunk.bTransientBoundaryLoad = bTransient && !DesiredChunks.Contains(Coordinate);
    // Predicted movement may be cancelled before a crossing occurs. Retain speculative cells
    // briefly, then let the regular radius pass release their actors and decoded payload.
    Chunk.TransientKeepAliveUntil = FPlatformTime::Seconds() + TransientChunkKeepAliveSeconds;
    Chunk.InstallId = NextInstallId++;
    bHasSpawnCandidates |= !Chunk.Objects.IsEmpty();
    Chunk.PendingSpawnIndices.Reserve(Chunk.Objects.Num());
    for (int32 Index = Chunk.Objects.Num() - 1; Index >= 0; --Index)
        Chunk.PendingSpawnIndices.Add(Index);

    UWorld* const World = GetWorld();
    UStreamingMovementGateSubsystem* const Gate = World
        ? World->GetSubsystem<UStreamingMovementGateSubsystem>() : nullptr;

    // Register objects that were placed while this coordinate was queued. Reverse removal keeps
    // RemoveAtSwap valid and ensures each accepted placement is transferred exactly once.
    for (int32 Index = PendingRegistrations.Num() - 1; Index >= 0; --Index)
    {
        const FPendingRegistration& Pending = PendingRegistrations[Index];
        if (!(Pending.Coordinate == Coordinate)) continue;
        if (AActor* Actor = Pending.Actor.Get())
        {
            Chunk.Objects.Add(SnapshotActor(
                Actor,
                Pending.EntityUUID,
                Pending.ModelUUID));
            Chunk.Actors.Add(Actor);
            Chunk.bDirty = true;
            ++Chunk.Revision;
            if (Gate)
            {
                Gate->RegisterMovable(Actor);
            }
        }
        PendingRegistrations.RemoveAtSwap(Index, 1, EAllowShrinking::No);
    }
}

void UWorldObjectStreamingSubsystem::FinishLoad(
    const FWorldChunkCoordinate& Coordinate, const bool bTransient, const bool bSuccess,
    TArray<FWorldChunkObject>&& Entities, FString&& Error, const uint64 RequestGeneration)
{
    check(IsInGameThread());
    // Stop()/Start() can reuse this subsystem while an old range read is still returning. Validate
    // its session before touching counters or sets: otherwise an obsolete completion could decrement
    // the new session's ActiveLoads or remove the new request's LoadingChunks key.
    if (!bRunning || Generation != RequestGeneration) return;
    ActiveLoads = FMath::Max(0, ActiveLoads - 1);
    LoadingChunks.Remove(Coordinate);
    if (!bSuccess)
    {
        const int32 Attempts = ++FailedLoadAttempts.FindOrAdd(Coordinate);
        FailedLoadRetryAt.Add(
            Coordinate,
            FPlatformTime::Seconds() + FailedLoadRetryDelaySeconds);
        UE_LOG(LogTemp, Error, TEXT("Entity chunk rejected. Archive=%s Chunk=(%d,%d,%d) Reason=%s"),
            Archive.IsValid() ? *Archive->GetPath() : TEXT("<closed>"),
            Coordinate.X, Coordinate.Y, Coordinate.Z, *Error);
        const bool bRequired = DesiredChunks.Contains(Coordinate) || PendingRegistrations.ContainsByPredicate(
            [&Coordinate](const FPendingRegistration& Pending)
            { return Pending.Actor.IsValid() && Pending.Coordinate == Coordinate; });
        if (Attempts >= MaxChunkReadAttempts && bRequired && !bInitialAreaReadyOnce)
        {
            // An unread directory entry is still authoritative. Installing an empty cell here
            // would allow a later placement or shutdown snapshot to replace every saved entity.
            InitialLoadFailure = FString::Printf(TEXT("Could not restore .dat chunk (%d,%d,%d): %s"),
                Coordinate.X, Coordinate.Y, Coordinate.Z, *Error);
        }
        PumpLoads();
        return;
    }

    FailedLoadRetryAt.Remove(Coordinate);
    FailedLoadAttempts.Remove(Coordinate);
    const bool bHasPendingPlacement = PendingRegistrations.ContainsByPredicate(
        [&Coordinate](const FPendingRegistration& Value) { return Value.Coordinate == Coordinate; });
    if (!bTransient && !DesiredChunks.Contains(Coordinate) && !bHasPendingPlacement)
    {
        PumpLoads(); // The immutable disk row remains authoritative; no actor needs to be created.
        return;
    }
    InstallLoadedChunk(Coordinate, bTransient, MoveTemp(Entities));
    PumpLoads();
}

AActor* UWorldObjectStreamingSubsystem::SpawnObject(const FWorldChunkObject& Object)
{
    const uint64 Session = Generation;
    UWorld* World = GetWorld();
    UGameInstance* GameInstance = World ? World->GetGameInstance() : nullptr;
    UModelDatabaseSubsystem* Database = GameInstance ? GameInstance->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    FModelDefinition Definition;
    FString RuntimeReference;
    if (!World || !Database || !Database->ResolveLoadable(Object.ModelUUID, Definition, RuntimeReference))
    {
        const FString Message = FString::Printf(
            TEXT("Chunk object skipped because UUID is absent, invalid, or not loadable. UUID=%s"),
            *Object.ModelUUID.ToString(EGuidFormats::DigitsWithHyphensLower));
        UE_LOG(LogTemp, Error, TEXT("%s"), *Message);
        FSimulatorFileServices::WriteLogAsync(TEXT("ModelUUID"), Message);
        return nullptr;
    }
    if (Definition.IsHumanoid())
    {
        return nullptr;
    }

    const FTransform Transform(Object.Rotation, Object.Location, Object.Scale);
    FActorSpawnParameters Params;
    Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
    AActor* Spawned = nullptr;
    UV3DSimulatorAssetRegistry* Registry =
        UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);

    auto ResolveClass = [](UClass* Candidate, UClass* RequiredBase, UClass* Fallback) -> UClass*
    {
        return FV3DRuntimeSafety::IsInstantiableClass(Candidate, RequiredBase) ? Candidate : Fallback;
    };
    const auto SpawnForSession = [this, World, Session, &Transform, &Params](UClass* Class) -> AActor*
    {
        if (!bRunning || Generation != Session) return nullptr;
        AActor* Actor = World->SpawnActor<AActor>(Class, Transform, Params);
        // Construction/BeginPlay can synchronously stop this session and start another world.
        if (!bRunning || Generation != Session)
        {
            if (IsValid(Actor)) Actor->Destroy();
            return nullptr;
        }
        return Actor;
    };

    if (Definition.ModelType == EModelDefinitionType::Static)
    {
        UClass* Candidate = Registry ? Registry->StaticActorClass.LoadSynchronous() : nullptr;
        UClass* SpawnClass = ResolveClass(Candidate, AStaticActor::StaticClass(), AStaticActor::StaticClass());
        AStaticActor* Static = Cast<AStaticActor>(SpawnForSession(SpawnClass));
        if (!bRunning || Generation != Session) return nullptr;
        if (!IsValid(Static) && SpawnClass != AStaticActor::StaticClass())
        {
            UE_LOG(LogTemp, Warning,
                TEXT("Configured Static actor class failed during chunk restore; retrying native AStaticActor. Class=%s"),
                *GetNameSafe(SpawnClass));
            Static = Cast<AStaticActor>(SpawnForSession(AStaticActor::StaticClass()));
        }
        if (IsValid(Static))
        {
            Static->SetRenderOnlyStreaming(UMultiplayerWorldSubSystem::ShouldUseClientRenderOnlyStreaming(this));
            if (Static->LoadStatic(RuntimeReference, Definition.Name))
            {
                Spawned = Static;
            }
            else
            {
                Static->Destroy();
            }
        }
    }
    else if (Definition.IsVehicle())
    {
        UClass* Candidate = Registry ? Registry->VehiclePawnClass.LoadSynchronous() : nullptr;
        UClass* SpawnClass = ResolveClass(Candidate, AVehiclePawn::StaticClass(), AVehiclePawn::StaticClass());
        AVehiclePawn* Vehicle = Cast<AVehiclePawn>(SpawnForSession(SpawnClass));
        if (!bRunning || Generation != Session) return nullptr;
        if (!IsValid(Vehicle) && SpawnClass != AVehiclePawn::StaticClass())
        {
            UE_LOG(LogTemp, Warning,
                TEXT("Configured vehicle class failed during chunk restore; retrying native AVehiclePawn. Class=%s"),
                *GetNameSafe(SpawnClass));
            Vehicle = Cast<AVehiclePawn>(SpawnForSession(AVehiclePawn::StaticClass()));
        }
        if (IsValid(Vehicle) && Vehicle->LoadVehicleModel(RuntimeReference, Definition.Name))
        {
            Spawned = Vehicle;
        }
        else if (IsValid(Vehicle))
        {
            Vehicle->Destroy();
        }
    }
    else if (Definition.ModelType == EModelDefinitionType::Dynamic)
    {
        UClass* Candidate = Registry ? Registry->DynamicActorClass.LoadSynchronous() : nullptr;
        UClass* SpawnClass = ResolveClass(Candidate, ADynamicActor::StaticClass(), ADynamicActor::StaticClass());
        ADynamicActor* Entity = Cast<ADynamicActor>(SpawnForSession(SpawnClass));
        if (!bRunning || Generation != Session) return nullptr;
        if (!IsValid(Entity) && SpawnClass != ADynamicActor::StaticClass())
        {
            UE_LOG(LogTemp, Warning,
                TEXT("Configured Dynamic actor class failed during chunk restore; retrying native ADynamicActor. Class=%s"),
                *GetNameSafe(SpawnClass));
            Entity = Cast<ADynamicActor>(SpawnForSession(ADynamicActor::StaticClass()));
        }
        if (IsValid(Entity))
        {
            Entity->SetRenderOnlyMode(UMultiplayerWorldSubSystem::ShouldUseClientRenderOnlyStreaming(this));
        }
        if (IsValid(Entity) && Entity->LoadDynamic(RuntimeReference, Definition.Name))
        {
            Spawned = Entity;
        }
        else if (IsValid(Entity))
        {
            Entity->Destroy();
        }
    }

    if (!bRunning || Generation != Session)
    {
        if (IsValid(Spawned)) Spawned->Destroy();
        return nullptr;
    }
    if (IsValid(Spawned))
    {
        if (auto* Field = Spawned->FindComponentByClass<UGravityFieldComponent>())
            Field->SetSettings(Object.GravityField);
        if (UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(this))
        {
            Manager->TrackStreamedWorldObject(Spawned);
        }
        if (UPrimitiveComponent* Primitive = Cast<UPrimitiveComponent>(Spawned->GetRootComponent());
            IsValid(Primitive) && Primitive->IsSimulatingPhysics())
        {
            const FVector SafeLinVel = Object.Velocity.ContainsNaN() ? FVector::ZeroVector : Object.Velocity.GetClampedToMaxSize(12000.0);
            const FVector SafeAngVel = Object.AngularVelocity.ContainsNaN() ? FVector::ZeroVector : Object.AngularVelocity.GetClampedToMaxSize(30.0);
            Primitive->SetPhysicsLinearVelocity(SafeLinVel);
            Primitive->SetPhysicsAngularVelocityInRadians(SafeAngVel);
        }
        if (UStreamingMovementGateSubsystem* Gate = World->GetSubsystem<UStreamingMovementGateSubsystem>())
        {
            Gate->RegisterMovable(Spawned);
        }
    }
    return Spawned;
}

FWorldChunkObject UWorldObjectStreamingSubsystem::SnapshotActor(
    AActor* Actor,
    const FGuid& EntityUUID,
    const FGuid& ModelUUID) const
{
    FWorldChunkObject Result;
    Result.EntityUUID = EntityUUID;
    Result.ModelUUID = ModelUUID;
    if (!IsValid(Actor)) return Result;
    const FTransform Transform = Actor->GetActorTransform();
    Result.Location = Transform.GetLocation();
    Result.Rotation = Transform.GetRotation().GetNormalized();
    Result.Scale = Transform.GetScale3D();
    if (const auto* Field = Actor->FindComponentByClass<UGravityFieldComponent>())
        Result.GravityField = Field->GetSettings();
    if (const UPrimitiveComponent* Primitive = Cast<UPrimitiveComponent>(Actor->GetRootComponent());
        IsValid(Primitive) && Primitive->IsSimulatingPhysics())
    {
        Result.Velocity = Primitive->GetPhysicsLinearVelocity();
        Result.AngularVelocity = Primitive->GetPhysicsAngularVelocityInRadians();
    }
    else Result.Velocity = Actor->GetVelocity();
    return Result;
}

bool UWorldObjectStreamingSubsystem::IsPersistableEntity(const FGuid& UUID) const
{
    const UWorld* World = GetWorld();
    const UGameInstance* GameInstance = World ? World->GetGameInstance() : nullptr;
    const UModelDatabaseSubsystem* Database = GameInstance
        ? GameInstance->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    FModelDefinition Definition;
    FString RuntimeReference;
    if (!Database || !Database->ResolveLoadable(UUID, Definition, RuntimeReference))
    {
        return false;
    }
    return Definition.ModelType == EModelDefinitionType::Static
        || Definition.ModelType == EModelDefinitionType::Dynamic;
}

bool UWorldObjectStreamingSubsystem::RegisterPlacedObject(AActor* Actor, const FGuid& ModelUUID)
{
    check(IsInGameThread());
    if (!bRunning || !HasPersistenceAuthority() || !IsValid(Actor) || !ModelUUID.IsValid())
    {
        if (!ModelUUID.IsValid())
        {
            const FString Message = FString::Printf(
                TEXT("Placed object registration rejected because its model UUID is invalid. Actor=%s"),
                *GetNameSafe(Actor));
            UE_LOG(LogTemp, Error, TEXT("%s"), *Message);
            FSimulatorFileServices::WriteLogAsync(TEXT("ModelUUID"), Message);
        }
        return false;
    }
    if (!IsPersistableEntity(ModelUUID))
    {
        const FString Message = FString::Printf(
            TEXT("Placed object registration rejected because UUID does not resolve to a Static or Dynamic model. UUID=%s"),
            *ModelUUID.ToString(EGuidFormats::DigitsWithHyphensLower));
        UE_LOG(LogTemp, Error, TEXT("%s"), *Message);
        FSimulatorFileServices::WriteLogAsync(TEXT("ModelUUID"), Message);
        return false;
    }
    const FWorldChunkCoordinate Coordinate = ToChunk(Actor->GetActorLocation());
    FRuntimeChunk* Chunk = LoadedChunks.Find(Coordinate);
    if (!Chunk)
    {
        const bool bAlreadyPending = PendingRegistrations.ContainsByPredicate(
            [Actor](const FPendingRegistration& Pending) { return Pending.Actor.Get() == Actor; });
        if (!bAlreadyPending)
        {
            PendingRegistrations.Add({Actor, FGuid::NewGuid(), ModelUUID, Coordinate});
        }
        QueueLoad(Coordinate, true);
        PumpLoads();
        return true;
    }
    Chunk->Objects.Add(SnapshotActor(Actor, FGuid::NewGuid(), ModelUUID));
    Chunk->Actors.Add(Actor);
    Chunk->bDirty = true;
    ++Chunk->Revision;
    UWorld* const World = GetWorld();
    if (UStreamingMovementGateSubsystem* Gate = World
        ? World->GetSubsystem<UStreamingMovementGateSubsystem>() : nullptr)
        Gate->RegisterMovable(Actor);
    return true;
}

void UWorldObjectStreamingSubsystem::UnregisterObject(AActor* Actor, const bool bKeepPersistentRecord)
{
    CommandEntityIndex.Empty(); NextCommandIndexAt = 0;
    check(IsInGameThread());
    PendingRegistrations.RemoveAllSwap(
        [Actor](const FPendingRegistration& Pending) { return Pending.Actor.Get() == Actor; },
        EAllowShrinking::No);
    for (TPair<FWorldChunkCoordinate, FRuntimeChunk>& Pair : LoadedChunks)
    {
        FRuntimeChunk& Chunk = Pair.Value;
        for (int32 Index = Chunk.Actors.Num() - 1; Index >= 0; --Index)
            if (Chunk.Actors[Index].Get() == Actor)
            {
                if (bKeepPersistentRecord && Chunk.Objects.IsValidIndex(Index))
                    Chunk.Objects[Index] = SnapshotActor(
                        Actor,
                        Chunk.Objects[Index].EntityUUID,
                        Chunk.Objects[Index].ModelUUID);
                else
                {
                    Chunk.RemoveRowAtSwap(Index);
                    // Flush deletion to the world save .dat file immediately so destroyed actors never respawn.
                    Chunk.NextPeriodicSaveAt = 0.0;
                }
                Chunk.bDirty = true;
                ++Chunk.Revision;
                break;
            }
    }
    UWorld* const World = GetWorld();
    if (UStreamingMovementGateSubsystem* Gate = World
        ? World->GetSubsystem<UStreamingMovementGateSubsystem>() : nullptr)
        Gate->UnregisterMovable(Actor);
}

void UWorldObjectStreamingSubsystem::RequestObjectCheckpoint()
{
    check(IsInGameThread());
    // A single pass captures all tracked transforms, including both halves of a boundary crossing.
    UpdateObjectsAndCrossings();
    for (auto& Pair : LoadedChunks)
        if (Pair.Value.bDirty) Pair.Value.NextPeriodicSaveAt = 0.0;
}

void UWorldObjectStreamingSubsystem::MarkObjectChanged(AActor* Actor)
{
    check(IsInGameThread());
    for (TPair<FWorldChunkCoordinate, FRuntimeChunk>& Pair : LoadedChunks)
        if (Pair.Value.Actors.ContainsByPredicate([Actor](const TWeakObjectPtr<AActor>& Item)
            { return Item.Get() == Actor; }))
        {
            Pair.Value.bDirty = true;
            ++Pair.Value.Revision;
            return;
    }
}

AActor* UWorldObjectStreamingSubsystem::FindLoadedEntity(const FGuid& EntityUUID)
{
    check(IsInGameThread());
    if (!bRunning || !EntityUUID.IsValid()) return nullptr;
    const double Now = FPlatformTime::Seconds();
    // One lazy pass across resident chunks per second, shared by all command target lookups.
    if (Now >= NextCommandIndexAt)
    {
        CommandEntityIndex.Empty(); NextCommandIndexAt = Now + 1.0;
        for (const auto& Pair : LoadedChunks)
            for (int32 Index = 0; Index < Pair.Value.Objects.Num(); ++Index)
                if (Pair.Value.Actors.IsValidIndex(Index) && Pair.Value.Actors[Index].IsValid())
                    CommandEntityIndex.Add(Pair.Value.Objects[Index].EntityUUID, Pair.Value.Actors[Index]);
        for (const auto& Pending : PendingRegistrations)
            if (Pending.Actor.IsValid()) CommandEntityIndex.Add(Pending.EntityUUID, Pending.Actor);
    }
    const auto* Actor = CommandEntityIndex.Find(EntityUUID);
    return Actor ? Actor->Get() : nullptr;
}

FGuid UWorldObjectStreamingSubsystem::GetEntityUUID(AActor* Actor) const
{
    if (!IsValid(Actor)) return FGuid();
    for (const auto& Pair : LoadedChunks)
        for (int32 Index = 0; Index < Pair.Value.Actors.Num(); ++Index)
            if (Pair.Value.Actors[Index].Get() == Actor && Pair.Value.Objects.IsValidIndex(Index)) return Pair.Value.Objects[Index].EntityUUID;
    for (const auto& Pending : PendingRegistrations) if (Pending.Actor.Get() == Actor) return Pending.EntityUUID;
    return FGuid();
}

void UWorldObjectStreamingSubsystem::LoadRuntimeStateAsync(
    TFunction<void(bool, bool, FWorldRuntimeState, FString)> Callback)
{
    check(IsInGameThread());
    if (bRunning && !HasPersistenceAuthority())
    {
        // Clients receive mutable world/player state through replication. Report a valid missing
        // local record so startup can continue without touching or warning about the server-owned
        // .dat file, which is intentionally absent from a two-file client deployment.
        if (Callback)
        {
            Callback(true, true, FWorldRuntimeState(), FString());
        }
        return;
    }
    const TSharedPtr<FEntityArchiveStore, ESPMode::ThreadSafe> Store = Archive;
    if (!bRunning || !Store.IsValid())
    {
        if (Callback)
        {
            Callback(false, false, FWorldRuntimeState(), TEXT("The .dat streamer is not running"));
        }
        return;
    }

    // Keep the caller-owned fallback callback intact until queue submission succeeds. Moving it
    // into a rejected task would silently drop the completion and strand startup state machines.
    const bool bQueued = FSafeFileIO::RunTrackedWorker([Store, Callback]() mutable
    {
        FWorldRuntimeState State;
        bool bMissing = false;
        FString Error;
        const bool bSuccess = Store->LoadRuntimeState(State, bMissing, Error);
        FSafeFileIO::DispatchTrackedGameThread(
            [Callback = MoveTemp(Callback), bSuccess, bMissing,
                State = MoveTemp(State), Error = MoveTemp(Error)]() mutable
        {
            if (Callback) Callback(bSuccess, bMissing, MoveTemp(State), MoveTemp(Error));
        });
    });
    if (!bQueued && Callback)
    {
        Callback(false, false, FWorldRuntimeState(), TEXT("The .dat read queue is shutting down"));
    }
}

bool UWorldObjectStreamingSubsystem::SaveRuntimeStateAsync(
    FWorldRuntimeState State,
    FSafeFileIO::FWriteCallback Callback)
{
    check(IsInGameThread());
    const TSharedPtr<FEntityArchiveStore, ESPMode::ThreadSafe> Store = Archive;
    if (!bRunning || !Store.IsValid())
    {
        if (Callback)
        {
            FSafeFileWriteResult Result;
            Result.Status = ESafeFileIOStatus::InvalidPath;
            Result.Error = TEXT("The .dat streamer is not running");
            Callback(MoveTemp(Result));
        }
        return false;
    }

    // FWorldPlayerRecord contains shared JSON. Detach it while its owner is still on
    // the game thread so gameplay can mutate custom fields while serialization runs.
    for (FWorldPlayerRecord& Player : State.Players)
    {
        if (!Player.CustomJson) continue;
        auto Detached = MakeShared<FJsonObject>();
        for (const auto& Field : Player.CustomJson->Values)
            Detached->SetField(Field.Key, FJsonValue::Duplicate(Field.Value));
        Player.CustomJson = MoveTemp(Detached);
    }
    const uint64 WriteOrder = Store->ReserveRuntimeStateWrite();
    const bool bQueued = FSafeFileIO::RunTrackedWorker(
        [Store, State = MoveTemp(State), Callback, WriteOrder]() mutable
    {
        FSafeFileWriteResult Result = Store->SaveRuntimeState(State, WriteOrder);
        FSafeFileIO::DispatchTrackedGameThread(
            [Callback = MoveTemp(Callback), Result = MoveTemp(Result)]() mutable
        {
            if (Callback) Callback(MoveTemp(Result));
        });
    });
    if (!bQueued && Callback)
    {
        FSafeFileWriteResult Result;
        Result.Status = ESafeFileIOStatus::ShuttingDown;
        Result.Path = Store->GetPath();
        Result.Error = TEXT("The .dat write queue is shutting down");
        Callback(MoveTemp(Result));
    }
    return bQueued;
}

void UWorldObjectStreamingSubsystem::UpdateObjectsAndCrossings()
{
    TArray<TTuple<FWorldChunkCoordinate, int32, FWorldChunkCoordinate>> Crossings;
    for (TPair<FWorldChunkCoordinate, FRuntimeChunk>& Pair : LoadedChunks)
    {
        FRuntimeChunk& Chunk = Pair.Value;
        for (int32 Index = 0; Index < Chunk.Actors.Num() && Index < Chunk.Objects.Num(); ++Index)
        {
            AActor* Actor = Chunk.Actors[Index].Get();
            if (!IsValid(Actor)) continue;
            const FWorldChunkObject Snapshot = SnapshotActor(
                Actor,
                Chunk.Objects[Index].EntityUUID,
                Chunk.Objects[Index].ModelUUID);
            const FWorldChunkCoordinate Destination = ToChunk(Snapshot.Location);
            if (!(Destination == Pair.Key))
            {
                FRuntimeChunk* DestinationChunk = LoadedChunks.Find(Destination);
                if (!DestinationChunk)
                {
                    QueueLoad(Destination, true);
                    continue; // Movement gate freezes this object until the boundary file is ready.
                }
                // Do not mutate either side while one of its immutable snapshots is being written.
                // The crossing is retried after completion and will then commit both rows together.
                if (Chunk.bSaving || DestinationChunk->bSaving) continue;
                Crossings.Emplace(Pair.Key, Index, Destination);
            }
            else if (HasDynamicDifference(Chunk.Objects[Index], Snapshot))
            {
                Chunk.Objects[Index] = Snapshot;
                Chunk.bDirty = true;
                ++Chunk.Revision;
            }
        }
    }
    for (int32 MoveIndex = Crossings.Num() - 1; MoveIndex >= 0; --MoveIndex)
    {
        const FWorldChunkCoordinate Source = Crossings[MoveIndex].Get<0>();
        const int32 Index = Crossings[MoveIndex].Get<1>();
        const FWorldChunkCoordinate Destination = Crossings[MoveIndex].Get<2>();
        FRuntimeChunk* From = LoadedChunks.Find(Source);
        FRuntimeChunk* To = LoadedChunks.Find(Destination);
        if (!From || !To || !From->Actors.IsValidIndex(Index) || !From->Objects.IsValidIndex(Index)) continue;
        AActor* Actor = From->Actors[Index].Get();
        // An actor can become pending-kill between the observation and mutation phases (for example,
        // another gameplay system may destroy it from an earlier tick callback). Never manufacture a
        // zero-transform archive row from an expired weak pointer; leave the prior durable row intact
        // until the owning gameplay path explicitly unregisters it.
        if (!IsValid(Actor)) continue;
        To->Objects.Add(SnapshotActor(
            Actor,
            From->Objects[Index].EntityUUID,
            From->Objects[Index].ModelUUID));
        To->Actors.Add(Actor);
        From->RemoveRowAtSwap(Index);
        From->bDirty = To->bDirty = true;
        ++From->Revision; ++To->Revision;
        // Both halves must enter the same batch this tick even if their ordinary one-second save
        // windows differ. This makes a durable generation show either side of the crossing, never
        // a duplicate or a missing entity.
        From->NextPeriodicSaveAt = 0.0;
        To->NextPeriodicSaveAt = 0.0;
        if (To->bTransientBoundaryLoad && !DesiredChunks.Contains(Destination)) To->bUnloadAfterSave = true;
    }
}

void UWorldObjectStreamingSubsystem::BeginSaveBatch(
    const TArray<FWorldChunkCoordinate>& Coordinates)
{
    if (!HasPersistenceAuthority() || Coordinates.IsEmpty()) return;
    const TSharedPtr<FEntityArchiveStore, ESPMode::ThreadSafe> Store = Archive;
    if (!Store.IsValid()) return;

    TMap<FWorldChunkCoordinate, TArray<FWorldChunkObject>> Snapshots;
    TMap<FWorldChunkCoordinate, uint64> WriteOrders;
    TArray<TTuple<FWorldChunkCoordinate, uint64>> SavedRows;
    TSet<FWorldChunkCoordinate> Seen;
    for (const FWorldChunkCoordinate& Coordinate : Coordinates)
    {
        if (Seen.Contains(Coordinate)) continue;
        Seen.Add(Coordinate);
        FRuntimeChunk* Chunk = LoadedChunks.Find(Coordinate);
        if (!Chunk || Chunk->bSaving || !Chunk->bDirty) continue;

        Chunk->bSaving = true;
        Chunk->bDirty = false;
        Chunk->SavingRevision = Chunk->Revision;
        Snapshots.Add(Coordinate, Chunk->Objects);
        WriteOrders.Add(Coordinate, Store->ReserveChunkWrite(Coordinate));
        SavedRows.Emplace(Coordinate, Chunk->SavingRevision);
    }
    if (Snapshots.IsEmpty()) return;

    const uint64 SavedGeneration = Generation;
    TWeakObjectPtr<UWorldObjectStreamingSubsystem> WeakThis(this);
    const bool bQueued = FSafeFileIO::RunTrackedWorker(
        [WeakThis, Store, Snapshots = MoveTemp(Snapshots),
            WriteOrders = MoveTemp(WriteOrders), SavedRows, SavedGeneration]() mutable
    {
        FSafeFileWriteResult Result = Store->SaveChunks(Snapshots, WriteOrders);
        FSafeFileIO::DispatchTrackedGameThread(
            [WeakThis, SavedRows = MoveTemp(SavedRows), SavedGeneration, Result = MoveTemp(Result)]()
        {
            if (UWorldObjectStreamingSubsystem* StrongThis = WeakThis.Get())
            {
                for (const TTuple<FWorldChunkCoordinate, uint64>& Row : SavedRows)
                {
                    StrongThis->CompleteSave(
                        Row.Get<0>(), Row.Get<1>(), SavedGeneration, Result);
                }
            }
        });
    });
    if (!bQueued)
    {
        FSafeFileWriteResult Result;
        Result.Status = ESafeFileIOStatus::ShuttingDown;
        Result.Path = Store->GetPath();
        Result.Error = TEXT(".dat commit worker queue is shutting down");
        for (const TTuple<FWorldChunkCoordinate, uint64>& Row : SavedRows)
        {
            CompleteSave(Row.Get<0>(), Row.Get<1>(), SavedGeneration, Result);
        }
    }
}

void UWorldObjectStreamingSubsystem::CompleteSave(
    const FWorldChunkCoordinate& Coordinate,
    const uint64 SavedRevision,
    const uint64 SavedGeneration,
    const FSafeFileWriteResult& Result)
{
    if (Generation != SavedGeneration) return;
    FRuntimeChunk* Current = LoadedChunks.Find(Coordinate);
    if (!Current || Current->SavingRevision != SavedRevision) return;
    if (!Result.IsSuccess())
    {
        if (Result.Status != ESafeFileIOStatus::Superseded)
        {
            UE_LOG(LogTemp, Error, TEXT("Chunk save failed. File=%s Reason=%s"), *Result.Path, *Result.Error);
        }
        // Delay the whole batch together. A full disk or locked file must not enqueue
        // another write every frame, even when its chunks are waiting to unload.
        NextSaveAttemptAt = FPlatformTime::Seconds() + PeriodicSaveIntervalSeconds;
        Current->bDirty = true;
        Current->bSaving = false;
        return;
    }
    Current->bSaving = false;
    Current->NextPeriodicSaveAt = FPlatformTime::Seconds() + PeriodicSaveIntervalSeconds;
    if (Current->Revision != SavedRevision)
    {
        Current->bDirty = true;
        return;
    }
    if (Current->bUnloadAfterSave)
    {
        FinalizeUnload(Coordinate);
    }
}

static bool IsChunkProtectedFromUnload(const TArray<TWeakObjectPtr<AActor>>& Actors)
{
    for (const TWeakObjectPtr<AActor>& WeakActor : Actors)
    {
        const AActor* Actor = WeakActor.Get();
        if (!IsValid(Actor)) continue;
        if (const AVehiclePawn* Vehicle = Cast<AVehiclePawn>(Actor))
        {
            if (Vehicle->IsOccupied()) return true;
        }
        if (const APawn* Pawn = Cast<APawn>(Actor))
        {
            if (Pawn->IsPlayerControlled()) return true;
        }
        if (const auto* Field = Actor->FindComponentByClass<UGravityFieldComponent>())
        {
            if (Field->GetSettingsRef().bEnabled) return true;
        }
    }
    return false;
}

void UWorldObjectStreamingSubsystem::RequestUnload(const FWorldChunkCoordinate& Coordinate)
{
    FRuntimeChunk* Chunk = LoadedChunks.Find(Coordinate);
    if (!Chunk) return;
    if (IsChunkProtectedFromUnload(Chunk->Actors))
    {
        Chunk->bUnloadAfterSave = false;
        return;
    }
    Chunk->bUnloadAfterSave = true;
    if (!HasPersistenceAuthority())
    {
        FinalizeUnload(Coordinate);
        return;
    }
    // Dirty chunks are picked up by the end-of-tick batch together with any related boundary
    // crossing. A chunk already being written is released by CompleteSave().
    if (!Chunk->bDirty && !Chunk->bSaving) FinalizeUnload(Coordinate);
}

void UWorldObjectStreamingSubsystem::FinalizeUnload(const FWorldChunkCoordinate& Coordinate)
{
    if (FRuntimeChunk* Existing = LoadedChunks.Find(Coordinate))
    {
        if (IsChunkProtectedFromUnload(Existing->Actors))
        {
            Existing->bUnloadAfterSave = false;
            return;
        }
    }

    FRuntimeChunk Chunk;
    if (!LoadedChunks.RemoveAndCopyValue(Coordinate, Chunk)) return;
    UWorld* const World = GetWorld();
    UStreamingMovementGateSubsystem* Gate = World
        ? World->GetSubsystem<UStreamingMovementGateSubsystem>() : nullptr;
    for (const TWeakObjectPtr<AActor>& WeakActor : Chunk.Actors)
        if (AActor* Actor = WeakActor.Get())
        {
            if (const AVehiclePawn* Vehicle = Cast<AVehiclePawn>(Actor); Vehicle && Vehicle->IsOccupied())
            {
                continue;
            }
            if (const APawn* Pawn = Cast<APawn>(Actor); Pawn && Pawn->IsPlayerControlled())
            {
                continue;
            }
            if (Gate) Gate->UnregisterMovable(Actor);
            Actor->Destroy();
        }
    FV3DStreamingBudget::NotifyUnloaded();
}

bool UWorldObjectStreamingSubsystem::HasPendingSpawns() const
{
    if (!bHasSpawnCandidates) return false;
    for (const auto& Pair : LoadedChunks)
        if (Pair.Value.bSpawnInFlight || !Pair.Value.PendingSpawnIndices.IsEmpty()) return true;
    return false;
}

void UWorldObjectStreamingSubsystem::SetDynamicSpawnsAllowed(const bool bAllowed)
{
    check(IsInGameThread());
    if (bDynamicSpawnsAllowed == bAllowed) return;
    bDynamicSpawnsAllowed = bAllowed;
    if (bDynamicSpawnsAllowed && bRunning)
    {
        PumpSpawns();
    }
}

void UWorldObjectStreamingSubsystem::SetLoadingSimulationSuspended(const bool bSuspended)
{
    check(IsInGameThread());
    if (bLoadingSimulationSuspended == bSuspended) return;
    bLoadingSimulationSuspended = bSuspended;
    if (!bLoadingSimulationSuspended)
    {
        for (const TWeakObjectPtr<AActor>& WeakActor : LoadingSuspendedActors)
        {
            AActor* Actor = WeakActor.Get();
            if (!IsValid(Actor) || Actor->IsActorBeingDestroyed()) continue;
            Actor->SetActorTickEnabled(true);
            TInlineComponentArray<UPrimitiveComponent*> Primitives;
            Actor->GetComponents(Primitives);
            for (UPrimitiveComponent* Prim : Primitives)
            {
                if (IsValid(Prim) && Prim->IsSimulatingPhysics())
                {
                    Prim->WakeAllRigidBodies();
                }
            }
            if (UWorld* World = GetWorld())
            {
                if (UStreamingMovementGateSubsystem* Gate = World->GetSubsystem<UStreamingMovementGateSubsystem>())
                {
                    Gate->ForceThawActor(Actor, 1.0);
                }
            }
        }
        LoadingSuspendedActors.Reset();
    }
}

void UWorldObjectStreamingSubsystem::PumpSpawns()
{
    check(IsInGameThread());
    if (!bHasSpawnCandidates) return;
    if (HasPersistenceAuthority() && !bDynamicSpawnsAllowed) return;
    TArray<FWorldChunkCoordinate, TInlineAllocator<16>> Ready;
    bHasSpawnCandidates = false;
    for (const auto& Pair : LoadedChunks)
    {
        if (Pair.Value.PendingSpawnIndices.IsEmpty()) continue;
        // A temporarily unloading chunk can be rescued, so keep it eligible for the next tick.
        bHasSpawnCandidates = true;
        if (!Pair.Value.bUnloadAfterSave) Ready.Add(Pair.Key);
    }
    if (Ready.IsEmpty()) return;
    const uint64 Session = Generation;
    const bool bInitialBurst = !bInitialAreaReadyOnce;
    const double Deadline = FPlatformTime::Seconds() + (bInitialBurst ? 0.008 : 0.002);
    const int32 MaxSpawnsThisTick = bInitialBurst ? 48 : 16;
    int32 Spawned = 0;
    // Round robin across chunks: file reads and independent actor loads keep overlapping while
    // UObject creation yields every frame. A single native SpawnObject call cannot be preempted.
    while (!Ready.IsEmpty() && Spawned < MaxSpawnsThisTick && FPlatformTime::Seconds() < Deadline)
    {
        SpawnRoundRobin %= Ready.Num();
        const FWorldChunkCoordinate Coordinate = Ready[SpawnRoundRobin];
        FRuntimeChunk* Chunk = LoadedChunks.Find(Coordinate);
        if (!Chunk || Chunk->bUnloadAfterSave || Chunk->PendingSpawnIndices.IsEmpty())
        {
            Ready.RemoveAtSwap(SpawnRoundRobin, 1, EAllowShrinking::No);
            continue;
        }
        const int32 Index = Chunk->PendingSpawnIndices.Pop(EAllowShrinking::No);
        if (Chunk->PendingSpawnIndices.IsEmpty()) Chunk->PendingSpawnIndices.Empty();
        if (!Chunk->Objects.IsValidIndex(Index) || !Chunk->Actors.IsValidIndex(Index)) continue;
        if (Chunk->Actors[Index].IsValid()) continue;
        const FWorldChunkObject Object = Chunk->Objects[Index];
        const uint64 InstallId = Chunk->InstallId;
        Chunk->bSpawnInFlight = true;
        AActor* Actor = SpawnObject(Object);
        ++Spawned;
        if (bLoadingSimulationSuspended && HasPersistenceAuthority() && IsValid(Actor))
        {
            Actor->SetActorTickEnabled(false);
            TInlineComponentArray<UPrimitiveComponent*> Primitives;
            Actor->GetComponents(Primitives);
            for (UPrimitiveComponent* Prim : Primitives)
            {
                if (IsValid(Prim) && Prim->IsSimulatingPhysics())
                {
                    Prim->PutAllRigidBodiesToSleep();
                }
            }
            LoadingSuspendedActors.AddUnique(Actor);
        }
        // Spawn/BeginPlay can re-enter registration, unload, or Stop/Start. Do not keep a TMap
        // element/reference across that call; resolve both session and row identity again.
        Chunk = LoadedChunks.Find(Coordinate);
        if (!bRunning || Generation != Session || !Chunk || Chunk->InstallId != InstallId)
        {
            if (IsValid(Actor)) Actor->Destroy();
            if (!bRunning || Generation != Session) return;
            continue;
        }
        Chunk->bSpawnInFlight = false;
        int32 Row = Index;
        if (!Chunk->Objects.IsValidIndex(Row) || Chunk->Objects[Row].EntityUUID != Object.EntityUUID)
            Row = Chunk->Objects.IndexOfByPredicate([&Object](const FWorldChunkObject& Value)
                { return Value.EntityUUID == Object.EntityUUID; });
        if (Chunk->Actors.IsValidIndex(Row)) Chunk->Actors[Row] = Actor;
        else if (IsValid(Actor)) Actor->Destroy();
        ++SpawnRoundRobin;
    }
}

void UWorldObjectStreamingSubsystem::UpdateDynamicActorSimulationDistances()
{
    UWorld* World = GetWorld();
    if (!IsValid(World) || LoadedChunks.IsEmpty()) return;

    // Multiplayer union of all player simulation spheres: a dynamic actor simulates iff it is
    // within LoadRadiusCentimeters of at least one connected player pawn.
    TArray<FVector, TInlineAllocator<16>> Observers;
    for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
    {
        if (const APlayerController* PC = It->Get())
        {
            if (const APawn* Pawn = PC->GetPawn(); IsValid(Pawn))
            {
                const FVector Loc = Pawn->GetActorLocation();
                if (!Loc.ContainsNaN()) Observers.Add(Loc);
            }
        }
    }
    if (Observers.IsEmpty()) return;

    const double ActivateRadiusSq = FMath::Square(static_cast<double>(LoadRadiusCentimeters));
    const double SuspendRadiusSq = FMath::Square(static_cast<double>(LoadRadiusCentimeters) * 1.10);

    TArray<TPair<TWeakObjectPtr<ADynamicActor>, bool>, TInlineAllocator<16>> Changes;
    for (const TPair<FWorldChunkCoordinate, FRuntimeChunk>& Pair : LoadedChunks)
    {
        for (const TWeakObjectPtr<AActor>& WeakActor : Pair.Value.Actors)
        {
            ADynamicActor* DynActor = Cast<ADynamicActor>(WeakActor.Get());
            if (!IsValid(DynActor)) continue;

            const FVector ActorLoc = DynActor->GetActorLocation();
            double NearestSq = TNumericLimits<double>::Max();
            for (const FVector& Obs : Observers)
            {
                NearestSq = FMath::Min(NearestSq, static_cast<double>(FVector::DistSquared(ActorLoc, Obs)));
            }

            const bool bCurrentlyTicking = DynActor->IsActorTickEnabled();
            const bool bShouldSimulate = bCurrentlyTicking ? (NearestSq <= SuspendRadiusSq) : (NearestSq <= ActivateRadiusSq);
            if (bShouldSimulate != bCurrentlyTicking)
                Changes.Emplace(TWeakObjectPtr<ADynamicActor>(DynActor), bShouldSimulate);
        }
    }
    const uint64 Session = Generation;
    for (const auto& Change : Changes)
    {
        if (!bRunning || Generation != Session) break;
        ADynamicActor* Actor = Change.Key.Get();
        if (!Actor || Actor->IsActorTickEnabled() == Change.Value) continue;
        Actor->SetActorTickEnabled(Change.Value);
        // Tick/physics changes can invoke gameplay callbacks. No LoadedChunks reference survives them.
        if (!bRunning || Generation != Session || !Change.Key.IsValid()) continue;
        if (UPrimitiveComponent* RootPrim = Cast<UPrimitiveComponent>(Actor->GetRootComponent()); IsValid(RootPrim))
        {
            if (!Change.Value) RootPrim->PutAllRigidBodiesToSleep();
            else if (RootPrim->IsSimulatingPhysics()) RootPrim->WakeAllRigidBodies();
        }
    }
}

void UWorldObjectStreamingSubsystem::Tick(float DeltaTime)
{
    check(IsInGameThread());
    if (!bRunning || bTickInProgress || !HasPersistenceAuthority()) return;
    TGuardValue<bool> TickGuard(bTickInProgress, true);
    const uint64 Session = Generation;
    // RebuildDesiredChunks intentionally returns early for stationary observers. Retry work
    // has its own clock and must not depend on movement, especially during the loading screen.
    RetryFailedLoads();
    DesiredRefreshAccumulator -= FMath::Max(0.0f, DeltaTime);
    if (DesiredRefreshAccumulator <= 0.0f)
    {
        RebuildDesiredChunks();
        if (!bRunning || Generation != Session) return;
        // Boundary-crossing prefetch still runs every tick; the expensive radius-set rebuild only
        // needs a quarter-second cadence for 512 m cells and their one-cell safety margin.
        DesiredRefreshAccumulator = DesiredRefreshIntervalSeconds;
    }
    PumpSpawns();
    if (!bRunning || Generation != Session) return;
    if (!bInitialAreaReadyOnce && IsInitialAreaReady()) { bInitialAreaReadyOnce = true; }
    UpdateObjectsAndCrossings();
    if (DesiredRefreshAccumulator >= DesiredRefreshIntervalSeconds - KINDA_SMALL_NUMBER)
    {
        UpdateDynamicActorSimulationDistances();
        if (!bRunning || Generation != Session) return;
    }
    PumpLoads();
    if (!bRunning || Generation != Session) return;

    // Coalesce everything observed during this tick into one immutable write per changed chunk.
    if (!LoadedChunks.IsEmpty() && FPlatformTime::Seconds() >= NextSaveAttemptAt)
    {
        TArray<FWorldChunkCoordinate> Dirty;
        const double Now = FPlatformTime::Seconds();
        for (const TPair<FWorldChunkCoordinate, FRuntimeChunk>& Pair : LoadedChunks)
        {
            if (Pair.Value.bDirty && !Pair.Value.bSaving
                && (Pair.Value.bUnloadAfterSave || Now >= Pair.Value.NextPeriodicSaveAt))
            {
                Dirty.Add(Pair.Key);
            }
        }
        if (!Dirty.IsEmpty())
        {
            BeginSaveBatch(Dirty);
        }
    }
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DStationaryChunkRetryTest,
    "V3DSimulator.World.Startup.StationaryChunkRetry",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FV3DStationaryChunkRetryTest::RunTest(const FString&)
{
    const auto Values = UWorld::InitializationValues().AllowAudioPlayback(false)
        .CreatePhysicsScene(false).CreateNavigation(false).CreateAISystem(false).ShouldSimulatePhysics(false);
    UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, NAME_None,
        nullptr, true, ERHIFeatureLevel::Num, &Values);
    if (!TestNotNull(TEXT("World"), World)) return false;
    ON_SCOPE_EXIT { World->DestroyWorld(false); };
    auto* Streamer = World->GetSubsystem<UWorldObjectStreamingSubsystem>();
    if (!TestNotNull(TEXT("Streamer"), Streamer)) return false;
    ON_SCOPE_EXIT { Streamer->Stop(); };
    const FWorldChunkCoordinate Due{0, 0, 0}, Cooling{1, 0, 0}, Obsolete{2, 0, 0};
    Streamer->bRunning = true;
    Streamer->bHasLastDesiredSnapshot = true;
    Streamer->LastDesiredLoadRadiusCm = Streamer->LoadRadiusCentimeters;
    Streamer->DesiredChunks.Add(Due);
    Streamer->DesiredChunks.Add(Cooling);
    Streamer->FailedLoadRetryAt.Add(Due, -1.0);
    Streamer->FailedLoadRetryAt.Add(Cooling, FPlatformTime::Seconds() + 60.0);
    Streamer->FailedLoadRetryAt.Add(Obsolete, -1.0);
    // Occupy dispatch slots to observe scheduling without starting a disk read in this test.
    Streamer->ActiveLoads = Streamer->MaxConcurrentLoads;
    Streamer->Tick(1.0f / 60.0f);
    TestTrue(TEXT("Stationary cached view still queues an expired retry"), Streamer->LoadingChunks.Contains(Due));
    TestEqual(TEXT("One retry queued"), Streamer->PendingLoads.Num(), 1);
    TestTrue(TEXT("Unexpired cooldown retained"), Streamer->FailedLoadRetryAt.Contains(Cooling));
    TestFalse(TEXT("Undesired retry no longer blocks startup"), Streamer->FailedLoadRetryAt.Contains(Obsolete));
    Streamer->Tick(1.0f / 60.0f);
    TestEqual(TEXT("Already queued retry is not duplicated"), Streamer->PendingLoads.Num(), 1);
    Streamer->PendingLoads.Reset();
    Streamer->LoadingChunks.Reset();
    Streamer->FailedLoadRetryAt.Reset();
    Streamer->ActiveLoads = 0;
    AddExpectedError(TEXT("Entity chunk rejected"), EAutomationExpectedErrorFlags::Contains, 3);
    for (int32 Attempt = 0; Attempt < 3; ++Attempt)
        Streamer->FinishLoad(Due, false, false, TArray<FWorldChunkObject>(), FString(TEXT("bad checksum")), Streamer->Generation);
    TestFalse(TEXT("Repeated corruption has a terminal diagnostic"), Streamer->GetInitialLoadFailure().IsEmpty());
    TestFalse(TEXT("Corrupt data is never published as an empty successful chunk"), Streamer->IsInitialAreaReady());
    Streamer->RetryFailedLoads();
    TestTrue(TEXT("Terminal corruption stops the retry loop"), Streamer->PendingLoads.IsEmpty());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DTransientChunkLifetimeTest,
    "V3DSimulator.Streaming.Memory.TransientBoundaryLifetime",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FV3DTransientChunkLifetimeTest::RunTest(const FString&)
{
    const UWorld::InitializationValues Values = UWorld::InitializationValues()
        .AllowAudioPlayback(false).CreatePhysicsScene(false).CreateNavigation(false)
        .CreateAISystem(false).ShouldSimulatePhysics(false);
    UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, NAME_None,
        nullptr, true, ERHIFeatureLevel::Num, &Values);
    if (!TestNotNull(TEXT("Test world"), World)) return false;
    UWorldObjectStreamingSubsystem* Streamer = World->GetSubsystem<UWorldObjectStreamingSubsystem>();
    if (!TestNotNull(TEXT("Object streamer"), Streamer))
    {
        World->DestroyWorld(false);
        return false;
    }
    const FVector Location(1.e7, 0, 0);
    Streamer->EnsureLocationLoaded(Location);
    TestTrue(TEXT("A stopped streamer cannot enqueue speculative reads"), Streamer->PendingLoads.IsEmpty());
    TestTrue(TEXT("A stopped streamer cannot retain pending coordinate keys"), Streamer->LoadingChunks.IsEmpty());

    Streamer->bRunning = true;
    const FWorldChunkCoordinate Coordinate = Streamer->ToChunk(Location);
    Streamer->InstallLoadedChunk(Coordinate, true, TArray<FWorldChunkObject>());
    Streamer->RebuildDesiredChunks();
    TestTrue(TEXT("A fresh prefetch survives the next radius pass"), Streamer->LoadedChunks.Contains(Coordinate));
    if (auto* Chunk = Streamer->LoadedChunks.Find(Coordinate))
    {
        Chunk->TransientKeepAliveUntil = -1.0;
        Chunk->bUnloadAfterSave = true;
    }
    Streamer->EnsureLocationLoaded(Location);
    if (const auto* Chunk = Streamer->LoadedChunks.Find(Coordinate))
        TestFalse(TEXT("A renewed prefetch is rescued from a pending unload"), Chunk->bUnloadAfterSave);
    Streamer->RebuildDesiredChunks();
    TestTrue(TEXT("An active prediction renews its prefetch"), Streamer->LoadedChunks.Contains(Coordinate));
    if (auto* Chunk = Streamer->LoadedChunks.Find(Coordinate)) Chunk->TransientKeepAliveUntil = -1.0;
    Streamer->RebuildDesiredChunks();
    TestFalse(TEXT("A cancelled prediction releases the speculative chunk"), Streamer->LoadedChunks.Contains(Coordinate));
    Streamer->Stop();
    World->DestroyWorld(false);
    return true;
}
#endif

bool UWorldObjectStreamingSubsystem::SaveRuntimeStateBlocking(const FWorldRuntimeState& State, FString& Error)
{
    check(IsInGameThread());
    if (!bRunning || !Archive.IsValid() || !HasPersistenceAuthority())
    { Error = TEXT("Runtime persistence is unavailable."); return false; }
    // Reserve a newer order so an older autosave cannot overwrite this final snapshot.
    const FSafeFileWriteResult Result = Archive->SaveRuntimeState(State, Archive->ReserveRuntimeStateWrite());
    Error = Result.Error;
    return Result.IsSuccess();
}
