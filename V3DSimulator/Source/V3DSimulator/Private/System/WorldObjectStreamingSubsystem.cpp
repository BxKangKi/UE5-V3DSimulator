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
    // UE 5.8 returns int64 from FloorToInt(double). Chunk coordinates intentionally remain int32
    // for compact keys and filenames, so clamp before the explicit narrowing conversion.
    const auto ToChunkAxis = [](const double AxisCentimeters)
    {
        const int64 Index = FMath::FloorToInt(
            AxisCentimeters / UWorldObjectStreamingSubsystem::ChunkSizeCentimeters);
        return static_cast<int32>(FMath::Clamp<int64>(
            Index,
            static_cast<int64>(MIN_int32),
            static_cast<int64>(MAX_int32)));
    };
    return {
        ToChunkAxis(Location.X),
        ToChunkAxis(Location.Y),
        ToChunkAxis(Location.Z)};
}

void UWorldObjectStreamingSubsystem::Start(const FString& InWorldRoot, const float InLoadRadiusMeters)
{
    check(IsInGameThread());
    if (bStopInProgress) return;
    Stop();
    if (InWorldRoot.TrimStartAndEnd().IsEmpty())
    {
        UE_LOG(LogTemp, Error,
            TEXT("World-object loading aborted because the explicit world root is empty; no relative data paths will be used."));
        return;
    }
    WorldRoot = FSafeFileIO::NormalizeFilePath(InWorldRoot);
    if (WorldRoot.IsEmpty())
    {
        UE_LOG(LogTemp, Error, TEXT("World-object loading aborted because the explicit world root is invalid."));
        return;
    }
    // A network client receives authoritative dynamic actors through replication and must not
    // require or create the server's mutable .dat file. Keep the subsystem in a ready no-I/O
    // state so bootstrap can continue when the deployment contains only .v3d + config.json.
    if (!HasPersistenceAuthority())
    {
        const float RequestedRadiusMeters = FMath::IsFinite(InLoadRadiusMeters)
            ? InLoadRadiusMeters : 512.0f;
        LoadRadiusCentimeters = FMath::Clamp(
            RequestedRadiusMeters * 100.0f, 12800.0f, 204800.0f);
        ++Generation;
        bRunning = true;
        DesiredRefreshAccumulator = 0.0f;
        return;
    }
    FString ArchiveError;
    Archive = FEntityArchiveStore::Open(WorldRoot, true, ArchiveError);
    if (!Archive.IsValid())
    {
        UE_LOG(LogTemp, Error,
            TEXT("World-object loading aborted because the .dat archive could not be opened. Root=%s Reason=%s"),
            *WorldRoot,
            *ArchiveError);
        WorldRoot.Reset();
        return;
    }
    // Bound configuration-derived fan-out. At 512 m chunks the 2 km cap is at most 9^3 keys;
    // allowing an unbounded/NaN radius could otherwise enqueue billions of empty range requests.
    const float RequestedRadiusMeters = FMath::IsFinite(InLoadRadiusMeters)
        ? InLoadRadiusMeters : 512.0f;
    LoadRadiusCentimeters = FMath::Clamp(
        RequestedRadiusMeters * 100.0f, 12800.0f, 204800.0f);
    ++Generation;
    bRunning = true;
    bInitialAreaReadyOnce = false;
    // Rebuild once now, then wait a full interval instead of repeating the same radius scan on the
    // immediately following tick.
    bHasLastDesiredSnapshot = false;
    LastDesiredObserverChunks.Reset();
    DesiredRefreshAccumulator = DesiredRefreshIntervalSeconds;
    RebuildDesiredChunks();
    PumpLoads();
}

void UWorldObjectStreamingSubsystem::SetLoadRadiusMeters(const float InLoadRadiusMeters)
{
    check(IsInGameThread());
    const float RequestedRadiusMeters = FMath::IsFinite(InLoadRadiusMeters)
        ? InLoadRadiusMeters : 512.0f;
    const float NewRadiusCentimeters = FMath::Clamp(
        RequestedRadiusMeters * 100.0f, 12800.0f, 204800.0f);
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

    // Rebuild the changed portion of the spatial index from final actor transforms. Reserving one
    // write order per touched coordinate supersedes older in-flight snapshots; publishing the whole
    // set under one footer also keeps shutdown-time boundary crossings atomic.
    const TSharedPtr<FEntityArchiveStore, ESPMode::ThreadSafe> Store = Archive;
    const bool bCanPersist = Store.IsValid() && HasPersistenceAuthority();
    TSet<FWorldChunkCoordinate> LoadedCoordinates;
    TMap<FWorldChunkCoordinate, TArray<FWorldChunkObject>> FinalSnapshots;
    TSet<FWorldChunkCoordinate> ChangedCoordinates;
    TSet<FWorldChunkCoordinate> NeedsDiskMerge;
    for (const TPair<FWorldChunkCoordinate, FRuntimeChunk>& Pair : LoadedChunks)
    {
        LoadedCoordinates.Add(Pair.Key);
        FinalSnapshots.Add(Pair.Key);
    }

    const auto HasDynamicDifference = [](const FWorldChunkObject& A, const FWorldChunkObject& B)
    {
        return !A.Location.Equals(B.Location, 0.1)
            || !A.Rotation.Equals(B.Rotation, 0.0001)
            || !A.Scale.Equals(B.Scale, 0.0001)
            || !A.Velocity.Equals(B.Velocity, 0.1)
            || !A.AngularVelocity.Equals(B.AngularVelocity, 0.001)
            || !(A.GravityField == B.GravityField);
    };
    const auto AddOrReplace = [](TArray<FWorldChunkObject>& Objects, const FWorldChunkObject& Object)
    {
        Objects.RemoveAllSwap(
            [&Object](const FWorldChunkObject& Existing)
            {
                return Existing.EntityUUID == Object.EntityUUID;
            },
            EAllowShrinking::No);
        Objects.Add(Object);
    };

    for (TPair<FWorldChunkCoordinate, FRuntimeChunk>& Pair : LoadedChunks)
    {
        const FWorldChunkCoordinate Source = Pair.Key;
        FRuntimeChunk& Chunk = Pair.Value;
        if (Chunk.bDirty || Chunk.bSaving || Chunk.Revision != Chunk.SavingRevision)
        {
            ChangedCoordinates.Add(Source);
        }
        for (int32 Index = 0; Index < Chunk.Objects.Num(); ++Index)
        {
            const FWorldChunkObject Previous = Chunk.Objects[Index];
            FWorldChunkObject Snapshot = Previous;
            if (Chunk.Actors.IsValidIndex(Index))
            {
                if (AActor* Actor = Chunk.Actors[Index].Get())
                {
                    Snapshot = SnapshotActor(Actor, Previous.EntityUUID, Previous.ModelUUID);
                }
            }
            const FWorldChunkCoordinate Destination = ToChunk(Snapshot.Location);
            if (HasDynamicDifference(Previous, Snapshot)) ChangedCoordinates.Add(Source);
            if (!(Destination == Source))
            {
                ChangedCoordinates.Add(Source);
                ChangedCoordinates.Add(Destination);
                if (!LoadedCoordinates.Contains(Destination)) NeedsDiskMerge.Add(Destination);
            }
            AddOrReplace(FinalSnapshots.FindOrAdd(Destination), Snapshot);
        }
    }

    // A placement can be accepted while its destination range is loading. Include it in the same
    // final transaction; unloaded destinations are range-read and merged by the worker first.
    for (const FPendingRegistration& Pending : PendingRegistrations)
    {
        if (AActor* Actor = Pending.Actor.Get())
        {
            const FWorldChunkObject Snapshot = SnapshotActor(
                Actor, Pending.EntityUUID, Pending.ModelUUID);
            const FWorldChunkCoordinate Destination = ToChunk(Snapshot.Location);
            AddOrReplace(FinalSnapshots.FindOrAdd(Destination), Snapshot);
            ChangedCoordinates.Add(Destination);
            if (!LoadedCoordinates.Contains(Destination)) NeedsDiskMerge.Add(Destination);
            Actor->Destroy();
        }
    }

    TMap<FWorldChunkCoordinate, TArray<FWorldChunkObject>> CommitSnapshots;
    TMap<FWorldChunkCoordinate, uint64> WriteOrders;
    if (bCanPersist && !ChangedCoordinates.IsEmpty())
    {
        for (const FWorldChunkCoordinate& Coordinate : ChangedCoordinates)
        {
            if (TArray<FWorldChunkObject>* Snapshot = FinalSnapshots.Find(Coordinate))
                CommitSnapshots.Add(Coordinate, MoveTemp(*Snapshot));
            else CommitSnapshots.Add(Coordinate);
            WriteOrders.Add(Coordinate, Store->ReserveChunkWrite(Coordinate));
        }
        const bool bQueued = FSafeFileIO::RunTrackedWorker(
            [Store, CommitSnapshots = MoveTemp(CommitSnapshots),
                WriteOrders = MoveTemp(WriteOrders), NeedsDiskMerge = MoveTemp(NeedsDiskMerge)]() mutable
        {
            // Only destinations absent from memory require an on-demand disk merge. This prevents
            // a teleport or last-frame placement from overwriting entities already in that chunk.
            for (const FWorldChunkCoordinate& Coordinate : NeedsDiskMerge)
            {
                TArray<FWorldChunkObject> Existing;
                FString Error;
                if (!Store->LoadChunk(Coordinate, Existing, Error))
                {
                    UE_LOG(LogTemp, Error,
                        TEXT("Final .dat destination could not be merged; the prior generation remains active. Reason=%s"),
                        *Error);
                    return;
                }
                const TArray<FWorldChunkObject>& Incoming = CommitSnapshots.FindChecked(Coordinate);
                for (const FWorldChunkObject& Object : Incoming)
                {
                    Existing.RemoveAllSwap(
                        [&Object](const FWorldChunkObject& Item)
                        {
                            return Item.EntityUUID == Object.EntityUUID;
                        },
                        EAllowShrinking::No);
                    Existing.Add(Object);
                }
                CommitSnapshots.Add(Coordinate, MoveTemp(Existing));
            }
            const FSafeFileWriteResult Result = Store->SaveChunks(CommitSnapshots, WriteOrders);
            if (!Result.IsSuccess())
            {
                UE_LOG(LogTemp, Error,
                    TEXT("Final .dat batch was not committed. File=%s Reason=%s"),
                    *Result.Path, *Result.Error);
            }
        });
        if (!bQueued)
        {
            UE_LOG(LogTemp, Error,
                TEXT("Final .dat batch was not queued because the tracked worker pool is shutting down."));
        }
    }

    PendingRegistrations.Empty();
    for (TPair<FWorldChunkCoordinate, FRuntimeChunk>& Pair : LoadedChunks)
    {
        FRuntimeChunk& Chunk = Pair.Value;
        for (const TWeakObjectPtr<AActor>& Actor : Chunk.Actors)
            if (Actor.IsValid()) Actor->Destroy();
    }
    LoadedChunks.Empty();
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
                const FRuntimeChunk* Chunk = LoadedChunks.Find({X, Y, Z});
                if (FBox(ChunkCenter - FVector(ChunkSizeCentimeters * 0.5),
                    ChunkCenter + FVector(ChunkSizeCentimeters * 0.5)).ComputeSquaredDistanceToPoint(WorldLocation) <= RadiusSq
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
    TArray<FVector> Observers;
    const auto AddObserver = [this, Radius, RadiusSq, &NewDesired, &Observers](const FVector& Observer)
    {
        if (!FMath::IsFinite(Observer.X) || !FMath::IsFinite(Observer.Y) || !FMath::IsFinite(Observer.Z))
        {
            return;
        }
        Observers.Add(Observer);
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

    for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
    {
        const APlayerController* Controller = It->Get();
        const APawn* Pawn = Controller ? Controller->GetPawn() : nullptr;
        if (IsValid(Pawn)) AddObserver(Pawn->GetActorLocation());
    }
    // Spawn/teleport preloading is additive: keep the current player neighborhood resident while
    // the destination is prepared, then drop the extra observer after the move completes.
    if (bHasPriorityStreamingFocus) AddObserver(PriorityStreamingFocus);
    // Field-bearing placements remain active even outside the visual streaming neighbourhood.
    // This uses a compact persisted source index, never a scan/read of every object chunk.
    if (Archive.IsValid())
    {
        TArray<FWorldChunkCoordinate> Sources;
        Archive->GetGravitySourceChunks(Sources);
        for (const auto& Coordinate : Sources) NewDesired.Add(Coordinate);
    }
    // Include uncommitted changes/moving sources before the next archive checkpoint.
    for (const auto& Pair : LoadedChunks)
        for (const auto& WeakActor : Pair.Value.Actors)
            if (const AActor* Actor = WeakActor.Get())
                if (const auto* Field = Actor->FindComponentByClass<UGravityFieldComponent>())
                    if (Field->GetSettingsRef().bEnabled) { NewDesired.Add(Pair.Key); break; }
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
    PendingLoads.Sort([&NearestDistanceSq](const FPendingLoad& A, const FPendingLoad& B)
    {
        if (A.bTransientBoundaryLoad != B.bTransientBoundaryLoad) return !A.bTransientBoundaryLoad;
        return NearestDistanceSq(A.Coordinate) > NearestDistanceSq(B.Coordinate);
    });
    TArray<FWorldChunkCoordinate> NoLongerDesired;
    NoLongerDesired.Reserve(LoadedChunks.Num());
    const double Now = FPlatformTime::Seconds();
    for (const TPair<FWorldChunkCoordinate, FRuntimeChunk>& Pair : LoadedChunks)
        if (!NewDesired.Contains(Pair.Key)
            && (!Pair.Value.bTransientBoundaryLoad || Now >= Pair.Value.TransientKeepAliveUntil))
            NoLongerDesired.Add(Pair.Key);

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
    for (const FWorldChunkCoordinate& Coordinate : NoLongerDesired) RequestUnload(Coordinate);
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
        if (bRequired && Attempts >= MaxChunkReadAttempts && InitialLoadFailure.IsEmpty())
        {
            // Preserve the original archive row. Treating a bad payload as an empty chunk
            // would let autosave erase data and would falsely report a successful world load.
            InitialLoadFailure = FString::Printf(
                TEXT("World-object chunk (%d,%d,%d) failed after %d reads: %s"),
                Coordinate.X, Coordinate.Y, Coordinate.Z, Attempts, *Error);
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
        return IsValid(Candidate) && Candidate->IsChildOf(RequiredBase)
            && !Candidate->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists)
            ? Candidate : Fallback;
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
    const FWorldRuntimeState& State,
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

    const uint64 WriteOrder = Store->ReserveRuntimeStateWrite();
    const bool bQueued = FSafeFileIO::RunTrackedWorker(
        [Store, State, Callback, WriteOrder]() mutable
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
            else if (!Snapshot.Location.Equals(Chunk.Objects[Index].Location, 0.1)
                || !Snapshot.Rotation.Equals(Chunk.Objects[Index].Rotation, 0.0001)
                || !Snapshot.Scale.Equals(Chunk.Objects[Index].Scale, 0.0001)
                || !Snapshot.Velocity.Equals(Chunk.Objects[Index].Velocity, 0.1)
                || !Snapshot.AngularVelocity.Equals(Chunk.Objects[Index].AngularVelocity, 0.001)
                || !(Snapshot.GravityField == Chunk.Objects[Index].GravityField))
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
            WriteOrders = MoveTemp(WriteOrders), SavedRows, SavedGeneration]()
    {
        const FSafeFileWriteResult Result = Store->SaveChunks(Snapshots, WriteOrders);
        FSafeFileIO::DispatchTrackedGameThread(
            [WeakThis, SavedRows, SavedGeneration, Result]()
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
        UE_LOG(LogTemp, Error,
            TEXT("Chunk save failed without replacing the prior generation. File=%s Reason=%s"),
            *Result.Path, *Result.Error);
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

void UWorldObjectStreamingSubsystem::RequestUnload(const FWorldChunkCoordinate& Coordinate)
{
    FRuntimeChunk* Chunk = LoadedChunks.Find(Coordinate);
    if (!Chunk) return;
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
        for (const auto& WeakActor : Existing->Actors)
            if (const AActor* Actor = WeakActor.Get())
                if (const auto* Field = Actor->FindComponentByClass<UGravityFieldComponent>())
                    if (Field->GetSettingsRef().bEnabled)
                    { Existing->bUnloadAfterSave = false; return; }

    FRuntimeChunk Chunk;
    if (!LoadedChunks.RemoveAndCopyValue(Coordinate, Chunk)) return;
    UWorld* const World = GetWorld();
    UStreamingMovementGateSubsystem* Gate = World
        ? World->GetSubsystem<UStreamingMovementGateSubsystem>() : nullptr;
    for (const TWeakObjectPtr<AActor>& WeakActor : Chunk.Actors)
        if (AActor* Actor = WeakActor.Get())
        {
            if (Gate) Gate->UnregisterMovable(Actor);
            Actor->Destroy();
        }
    FV3DStreamingBudget::NotifyUnloaded();
}

bool UWorldObjectStreamingSubsystem::HasPendingSpawns() const
{
    for (const auto& Pair : LoadedChunks)
        if (Pair.Value.bSpawnInFlight || !Pair.Value.PendingSpawnIndices.IsEmpty()) return true;
    return false;
}

void UWorldObjectStreamingSubsystem::PumpSpawns()
{
    check(IsInGameThread());
    TArray<FWorldChunkCoordinate> Ready;
    for (const auto& Pair : LoadedChunks)
        if (!Pair.Value.bUnloadAfterSave && !Pair.Value.PendingSpawnIndices.IsEmpty()) Ready.Add(Pair.Key);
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
    PumpLoads();

    // Coalesce everything observed during this tick into one immutable write per changed chunk.
    if (HasPersistenceAuthority() && !LoadedChunks.IsEmpty())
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
