// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#include "World/WaterQuerySubsystem.h"
#include "World/WaterActor.h"
#include "System/GameManagerSubSystem.h"
#include "World/WorldData.h"
#include "World/WaterExclusionBoxComponent.h"
#include "Components/BoxComponent.h"
#include "Async/ParallelFor.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"

namespace
{
    struct FWaterQueryTolerance
    {
        float Horizontal = 0.0f;
        float Surface = 5.0f;
        float LowerBounds = 2.0f;
    };

    FWaterQueryTolerance GetTolerance(const EWaterQueryMode Mode)
    {
        if (Mode == EWaterQueryMode::Relaxed)
        {
            // Keep relaxed tolerances compact and metric so ragdolls outside or below a rotated
            // water volume are never falsely flagged as submerged.
            return {8.0f, 8.0f, 12.0f};
        }
        return {0.0f, 5.0f, 2.0f};
    }

    /** Exact oriented bounding-box containment in world centimeters (respects rotation + scale). */
    struct FWaterVolumeObbSnapshot
    {
        FVector Center = FVector::ZeroVector;
        FQuat InvRotation = FQuat::Identity;
        FVector ScaledExtent = FVector::ZeroVector;
        float SurfaceZ = 0.0f;
        int32 WaterActorIndex = INDEX_NONE;

        bool ContainsPoint(const FVector& WorldPoint, const FWaterQueryTolerance& Tol) const
        {
            if (WorldPoint.Z > static_cast<double>(SurfaceZ) + static_cast<double>(Tol.Surface))
            {
                return false;
            }
            const FVector LocalCm = InvRotation.RotateVector(WorldPoint - Center);
            return FMath::Abs(LocalCm.X) <= ScaledExtent.X + static_cast<double>(Tol.Horizontal)
                && FMath::Abs(LocalCm.Y) <= ScaledExtent.Y + static_cast<double>(Tol.Horizontal)
                && LocalCm.Z >= -ScaledExtent.Z - static_cast<double>(Tol.LowerBounds)
                && LocalCm.Z <= ScaledExtent.Z + static_cast<double>(Tol.Surface);
        }
    };

    FWaterVolumeObbSnapshot SnapshotWaterBox(const UBoxComponent& Box, float SurfaceZ)
    {
        const FTransform& Transform = Box.GetComponentTransform();
        FWaterVolumeObbSnapshot Snapshot;
        Snapshot.Center = Transform.GetLocation();
        Snapshot.InvRotation = Transform.GetRotation().Inverse();
        Snapshot.ScaledExtent = Box.GetScaledBoxExtent().GetAbs();
        Snapshot.SurfaceZ = SurfaceZ;
        return Snapshot;
    }

    struct FTrackedActorSampleSnapshot
    {
        int32 TrackedIndex = INDEX_NONE;
        TWeakObjectPtr<AActor> Actor;
        int32 SampleCount = 0;
        FVector Samples[9]; // Center + 8 oriented/world bounds corners
    };

    EWaterExclusionFeature GetExclusionFeature(const EWaterQueryPurpose Purpose)
    {
        return Purpose == EWaterQueryPurpose::Buoyancy
            ? EWaterExclusionFeature::Buoyancy
            : EWaterExclusionFeature::WaterInteraction;
    }
}

UWaterQuerySubsystem* UWaterQuerySubsystem::Get(const UObject* WorldContextObject)
{
    UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
    return World ? World->GetSubsystem<UWaterQuerySubsystem>() : nullptr;
}

void UWaterQuerySubsystem::RegisterWaterActor(AWaterActor* WaterActor)
{
    if (!IsValid(WaterActor) || WaterActor->GetWorld() != GetWorld())
    {
        return;
    }

    WaterActors.AddUnique(WaterActor);
    if (WaterActor->IsGlobalOcean())
    {
        GlobalOcean = WaterActor;
    }
    EnsureTriggerTicker();
}

void UWaterQuerySubsystem::UnregisterWaterActor(AWaterActor* WaterActor)
{
    WaterActors.RemoveAllSwap([WaterActor](const TWeakObjectPtr<AWaterActor>& Entry)
    {
        return !Entry.IsValid() || Entry.Get() == WaterActor;
    }, EAllowShrinking::No);

    if (!GlobalOcean.IsValid() || GlobalOcean.Get() == WaterActor)
    {
        GlobalOcean.Reset();
    }
}

void UWaterQuerySubsystem::SetGlobalOceanActor(AWaterActor* WaterActor, const bool bIsGlobalOcean)
{
    if (!IsValid(WaterActor) || WaterActor->GetWorld() != GetWorld())
    {
        return;
    }

    WaterActors.AddUnique(WaterActor);
    if (bIsGlobalOcean)
    {
        GlobalOcean = WaterActor;
    }
    else if (GlobalOcean.Get() == WaterActor)
    {
        GlobalOcean.Reset();
    }
    if (!bIsGlobalOcean) EnsureTriggerTicker();
}

bool UWaterQuerySubsystem::HasLocalWaterActors() const
{
    for (const TWeakObjectPtr<AWaterActor>& Entry : WaterActors)
    {
        if (const AWaterActor* WaterActor = Entry.Get(); IsValid(WaterActor) && !WaterActor->IsGlobalOcean())
        {
            return true;
        }
    }
    return false;
}

void UWaterQuerySubsystem::GetRegisteredWaterActors(TArray<AWaterActor*>& OutWaterActors)
{
    CompactInvalidWaterActors();
    OutWaterActors.Reset();
    OutWaterActors.Reserve(WaterActors.Num());
    for (const TWeakObjectPtr<AWaterActor>& Entry : WaterActors)
    {
        if (AWaterActor* WaterActor = Entry.Get(); IsValid(WaterActor))
        {
            OutWaterActors.Add(WaterActor);
        }
    }
}

void UWaterQuerySubsystem::CompactInvalidWaterActors()
{
    WaterActors.RemoveAllSwap([](const TWeakObjectPtr<AWaterActor>& Entry)
    {
        return !Entry.IsValid();
    }, EAllowShrinking::No);

    if (!GlobalOcean.IsValid())
    {
        GlobalOcean.Reset();
    }
}

bool UWaterQuerySubsystem::GetGlobalOceanLevel(float& OutLevel) const
{
    const AWaterActor* WaterActor = GlobalOcean.Get();
    if (!IsValid(WaterActor) || !WaterActor->IsGlobalOcean())
    {
        return false;
    }

    OutLevel = WaterActor->Level;
    return true;
}

bool UWaterQuerySubsystem::QueryActorLocation(
    const AActor* Actor,
    const EWaterQueryMode Mode,
    const EWaterQueryPurpose Purpose,
    FWaterQueryResult& OutResult)
{
    if (!IsValid(Actor))
    {
        OutResult = FWaterQueryResult();
        return false;
    }
    return QueryWaterAtLocation(Actor->GetActorLocation(), Mode, Purpose, OutResult);
}

bool UWaterQuerySubsystem::QueryWaterAtLocation(
    const FVector& WorldLocation,
    const EWaterQueryMode Mode,
    const EWaterQueryPurpose Purpose,
    FWaterQueryResult& OutResult)
{
    OutResult = FWaterQueryResult();
    if (!GetWorld() || WorldLocation.ContainsNaN())
    {
        return false;
    }

    const EWaterExclusionFeature ExclusionFeature = GetExclusionFeature(Purpose);
    if (UWaterExclusionBoxComponent::IsLocationExcluded(this, WorldLocation, ExclusionFeature))
    {
        return false;
    }

    const FWaterQueryTolerance Tolerance = GetTolerance(Mode);

    bool bFound = false;
    bool bFoundStale = false;
    float BestSurfaceZ = -TNumericLimits<float>::Max();
    AWaterActor* BestWaterActor = nullptr;

    for (const TWeakObjectPtr<AWaterActor>& Entry : WaterActors)
    {
        AWaterActor* WaterActor = Entry.Get();
        if (!IsValid(WaterActor))
        {
            bFoundStale = true;
            continue;
        }

        const float SurfaceZ = WaterActor->Level;
        if (!FMath::IsFinite(SurfaceZ)) continue;
        bool bContainsPoint = false;

        if (WaterActor->IsGlobalOcean())
        {
            // Infinite XY ocean: visual mesh/decal bounds never participate in gameplay queries.
            bContainsPoint = WorldLocation.Z <= SurfaceZ + Tolerance.Surface;
        }
        else if (const UBoxComponent* WaterCollision = WaterActor->Collision.Get())
        {
            // Always test exact oriented bounding box in scaled metric cm space (both Strict and Relaxed)
            // so rotated or scaled water volumes never expand into inflated AABBs or scaled local tolerances.
            bContainsPoint = IsValid(WaterCollision) && SnapshotWaterBox(*WaterCollision, SurfaceZ).ContainsPoint(WorldLocation, Tolerance);
        }
        else
        {
            const FBox Bounds = WaterActor->GetComponentsBoundingBox(true);
            bContainsPoint = Bounds.IsValid
                && WorldLocation.X >= Bounds.Min.X - Tolerance.Horizontal
                && WorldLocation.X <= Bounds.Max.X + Tolerance.Horizontal
                && WorldLocation.Y >= Bounds.Min.Y - Tolerance.Horizontal
                && WorldLocation.Y <= Bounds.Max.Y + Tolerance.Horizontal
                && WorldLocation.Z >= Bounds.Min.Z - Tolerance.LowerBounds
                && WorldLocation.Z <= SurfaceZ + Tolerance.Surface;
        }

        if (!bContainsPoint)
        {
            continue;
        }

        if (!bFound || SurfaceZ > BestSurfaceZ)
        {
            bFound = true;
            BestSurfaceZ = SurfaceZ;
            BestWaterActor = WaterActor;
        }
    }

    if (bFoundStale)
    {
        CompactInvalidWaterActors();
    }

    // Also evaluate Water Regions authored directly in project.json (WorldData->Waters).
    if (const UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(GetWorld()))
    {
        if (const UWorldData* WorldData = Manager->GetActiveWorldData(); IsValid(WorldData))
        {
            for (const FV3DWaterRegionDefinition& Region : WorldData->Waters)
            {
                bool bInsideRegion = false;
                if (Region.bSphere)
                {
                    const double R = static_cast<double>(Region.Radius) + Tolerance.Horizontal;
                    bInsideRegion = FVector::DistSquared(WorldLocation, Region.Center) <= R * R
                        && WorldLocation.Z <= Region.WaterLevel + Tolerance.Surface;
                }
                else if (!Region.ConvexPlanes.IsEmpty())
                {
                    if (WorldLocation.X >= Region.Min.X - Tolerance.Horizontal
                        && WorldLocation.X <= Region.Max.X + Tolerance.Horizontal
                        && WorldLocation.Y >= Region.Min.Y - Tolerance.Horizontal
                        && WorldLocation.Y <= Region.Max.Y + Tolerance.Horizontal
                        && WorldLocation.Z >= Region.Min.Z - Tolerance.LowerBounds
                        && WorldLocation.Z <= Region.WaterLevel + Tolerance.Surface)
                    {
                        bInsideRegion = true;
                        const double PlaneTol = static_cast<double>(FMath::Max(1.0f, Tolerance.Horizontal));
                        for (const FPlane& Plane : Region.ConvexPlanes)
                        {
                            if (Plane.PlaneDot(WorldLocation) > PlaneTol)
                            {
                                bInsideRegion = false;
                                break;
                            }
                        }
                    }
                }
                else
                {
                    bInsideRegion = WorldLocation.X >= Region.Min.X - Tolerance.Horizontal
                        && WorldLocation.X <= Region.Max.X + Tolerance.Horizontal
                        && WorldLocation.Y >= Region.Min.Y - Tolerance.Horizontal
                        && WorldLocation.Y <= Region.Max.Y + Tolerance.Horizontal
                        && WorldLocation.Z >= Region.Min.Z - Tolerance.LowerBounds
                        && WorldLocation.Z <= Region.WaterLevel + Tolerance.Surface;
                }
                if (bInsideRegion && (!bFound || Region.WaterLevel > BestSurfaceZ))
                {
                    bFound = true;
                    BestSurfaceZ = Region.WaterLevel;
                    BestWaterActor = nullptr;
                }
            }
        }
    }

    if (!bFound)
    {
        return false;
    }

    OutResult.bInWater = true;
    OutResult.SurfaceZ = BestSurfaceZ;
    OutResult.ImmersionDepth = BestSurfaceZ - WorldLocation.Z;
    OutResult.WaterActor = BestWaterActor;
    OutResult.bGlobalOcean = IsValid(BestWaterActor) && BestWaterActor->IsGlobalOcean();
    return true;
}

void UWaterQuerySubsystem::RequestExclusionRenderRefresh()
{
    if (!ensure(IsInGameThread()) || ExclusionRenderRefreshTimer.IsValid()) return;
    if (UWorld* World = GetWorld(); IsValid(World) && !World->bIsTearingDown)
        ExclusionRenderRefreshTimer = World->GetTimerManager().SetTimerForNextTick(
            FTimerDelegate::CreateUObject(this, &UWaterQuerySubsystem::FlushExclusionRenderRefresh));
}

void UWaterQuerySubsystem::FlushExclusionRenderRefresh()
{
    ExclusionRenderRefreshTimer.Invalidate();
    if (UWorld* World = GetWorld(); !IsValid(World) || World->bIsTearingDown) return;
    CompactInvalidWaterActors();
    for (const auto& Weak : WaterActors)
        if (AWaterActor* Water = Weak.Get(); IsValid(Water) && !Water->IsActorBeingDestroyed())
            Water->ApplyWaterExclusionRenderParameters();
}

void UWaterQuerySubsystem::RegisterWaterInteractActor(AActor* Actor)
{
    if (!IsValid(Actor) || Actor->GetWorld() != GetWorld())
    {
        return;
    }
    for (const FTrackedWaterActorState& Entry : TrackedActors)
    {
        if (Entry.Actor.Get() == Actor)
        {
            EnsureTriggerTicker();
            return;
        }
    }
    FTrackedWaterActorState NewEntry;
    NewEntry.Actor = Actor;
    TrackedActors.Add(NewEntry);
    EnsureTriggerTicker();
}

void UWaterQuerySubsystem::UnregisterWaterInteractActor(AActor* Actor)
{
    TrackedActors.RemoveAllSwap([Actor](const FTrackedWaterActorState& Entry)
    {
        return !Entry.Actor.IsValid() || Entry.Actor.Get() == Actor;
    }, EAllowShrinking::No);
    if (TrackedActors.IsEmpty())
    {
        StopTriggerTicker();
    }
}

void UWaterQuerySubsystem::EnsureTriggerTicker()
{
    if (TriggerTickerHandle.IsValid() || TrackedActors.IsEmpty())
    {
        return;
    }
    if (!HasLocalWaterActors())
    {
        return;
    }
    TriggerTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
        FTickerDelegate::CreateUObject(this, &UWaterQuerySubsystem::TickParallelWaterTriggers));
}

void UWaterQuerySubsystem::StopTriggerTicker()
{
    if (TriggerTickerHandle.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(TriggerTickerHandle);
        TriggerTickerHandle.Reset();
    }
}

bool UWaterQuerySubsystem::TickParallelWaterTriggers(float DeltaTime)
{
    UWorld* World = GetWorld();
    if (!IsValid(World) || World->bIsTearingDown)
    {
        TriggerTickerHandle.Reset();
        return false;
    }

    TrackedActors.RemoveAllSwap([](const FTrackedWaterActorState& Entry)
    {
        const AActor* Actor = Entry.Actor.Get();
        return !IsValid(Actor) || Actor->IsActorBeingDestroyed();
    }, EAllowShrinking::No);

    if (TrackedActors.IsEmpty())
    {
        TriggerTickerHandle.Reset();
        return false;
    }

    // 1. Game Thread: build read-only POD snapshots of local oriented water volumes & tracked actor vertices.
    TArray<TWeakObjectPtr<AWaterActor>, TInlineAllocator<16>> LocalWaterRefs;
    TArray<FWaterVolumeObbSnapshot, TInlineAllocator<16>> WaterVolumes;
    bool bFoundStaleWater = false;
    for (const TWeakObjectPtr<AWaterActor>& WeakWater : WaterActors)
    {
        AWaterActor* Water = WeakWater.Get();
        if (!IsValid(Water) || Water->IsActorBeingDestroyed())
        {
            bFoundStaleWater = true;
            continue;
        }
        if (Water->IsGlobalOcean()) continue;
        const UBoxComponent* Box = Water->Collision.Get();
        if (!IsValid(Box) || !FMath::IsFinite(Water->Level)) continue;
        FWaterVolumeObbSnapshot Snap = SnapshotWaterBox(*Box, Water->Level);
        Snap.WaterActorIndex = LocalWaterRefs.Num();
        LocalWaterRefs.Add(Water);
        WaterVolumes.Add(Snap);
    }
    if (bFoundStaleWater) CompactInvalidWaterActors();
    if (WaterVolumes.IsEmpty())
    {
        // An exit callback may unregister or destroy another actor. Publish the dry
        // state before invoking gameplay, and iterate an independent list of weak handles.
        TArray<FTrackedWaterActorState, TInlineAllocator<8>> Exits;
        for (FTrackedWaterActorState& State : TrackedActors)
        {
            if (State.ActiveWater.IsValid()) Exits.Add(State);
            State.ActiveWater.Reset();
        }
        for (const FTrackedWaterActorState& Exit : Exits)
        {
            if (AWaterActor* Water = Exit.ActiveWater.Get())
                Water->WaterTrigger(Exit.Actor.Get(), false);
        }
        // Registration starts the ticker again if local water streams back in.
        if (!HasLocalWaterActors())
        {
            TriggerTickerHandle.Reset();
            return false;
        }
        return true;
    }

    TArray<FTrackedActorSampleSnapshot> ActorSamples;
    ActorSamples.Reserve(TrackedActors.Num());
    for (int32 Idx = 0; Idx < TrackedActors.Num(); ++Idx)
    {
        AActor* Actor = TrackedActors[Idx].Actor.Get();
        if (!IsValid(Actor) || Actor->IsActorBeingDestroyed()) continue;

        const FVector ActorLoc = Actor->GetActorLocation();
        if (ActorLoc.ContainsNaN()) continue;
        FTrackedActorSampleSnapshot& Snap = ActorSamples.AddDefaulted_GetRef();
        Snap.TrackedIndex = Idx;
        Snap.Actor = Actor;

        FVector Origin = ActorLoc;
        FVector Extent = FVector::ZeroVector;
        Actor->GetActorBounds(true, Origin, Extent);
        Snap.Samples[0] = Origin;
        Snap.SampleCount = 1;
        if (!Extent.IsNearlyZero(1.0f) && !Origin.ContainsNaN() && !Extent.ContainsNaN())
        {
            const FVector ClampedExtent(
                FMath::Min(Extent.X, 1000.0),
                FMath::Min(Extent.Y, 1000.0),
                FMath::Min(Extent.Z, 1000.0));
            // Include the 8 bounding vertices so rotated/tilted bodies trigger accurately on convex entry.
            int32 S = 1;
            for (int32 sx = -1; sx <= 1; sx += 2)
            {
                for (int32 sy = -1; sy <= 1; sy += 2)
                {
                    for (int32 sz = -1; sz <= 1; sz += 2)
                    {
                        Snap.Samples[S++] = Origin + FVector(ClampedExtent.X * sx, ClampedExtent.Y * sy, ClampedExtent.Z * sz);
                    }
                }
            }
            Snap.SampleCount = S;
        }
    }

    // 2. Worker Threads (ParallelFor): pure read-only OBB convex containment evaluation (zero UObject access).
    TArray<int32> MatchedWaterIndices;
    MatchedWaterIndices.SetNumUninitialized(ActorSamples.Num());
    const FWaterQueryTolerance StrictTol = GetTolerance(EWaterQueryMode::Strict);

    auto EvalActor = [&](const int32 SampleIdx)
    {
        const FTrackedActorSampleSnapshot& ActorSnap = ActorSamples[SampleIdx];
        int32 BestWaterIdx = INDEX_NONE;
        float BestSurfaceZ = -TNumericLimits<float>::Max();
        for (const FWaterVolumeObbSnapshot& Vol : WaterVolumes)
        {
            bool bInside = false;
            for (int32 V = 0; V < ActorSnap.SampleCount; ++V)
            {
                if (Vol.ContainsPoint(ActorSnap.Samples[V], StrictTol))
                {
                    bInside = true;
                    break;
                }
            }
            if (bInside && (BestWaterIdx == INDEX_NONE || Vol.SurfaceZ > BestSurfaceZ))
            {
                BestWaterIdx = Vol.WaterActorIndex;
                BestSurfaceZ = Vol.SurfaceZ;
            }
        }
        MatchedWaterIndices[SampleIdx] = BestWaterIdx;
    };

    if (ActorSamples.Num() >= 4)
    {
        ParallelFor(ActorSamples.Num(), EvalActor);
    }
    else
    {
        for (int32 I = 0; I < ActorSamples.Num(); ++I) EvalActor(I);
    }

    // 3. Game Thread: dispatch enter/exit transitions cleanly.
    for (int32 I = 0; I < ActorSamples.Num(); ++I)
    {
        const auto& Sample = ActorSamples[I];
        AActor* Actor = Sample.Actor.Get();
        if (!IsValid(Actor) || Actor->IsActorBeingDestroyed()) continue;

        // RemoveAllSwap in an earlier callback can move a different actor into this
        // slot. Only search the registry if the sampled slot no longer matches.
        const auto FindState = [&]() -> FTrackedWaterActorState*
        {
            if (TrackedActors.IsValidIndex(Sample.TrackedIndex) && TrackedActors[Sample.TrackedIndex].Actor == Sample.Actor)
                return &TrackedActors[Sample.TrackedIndex];
            return TrackedActors.FindByPredicate([&](const FTrackedWaterActorState& Entry) { return Entry.Actor == Sample.Actor; });
        };
        FTrackedWaterActorState* State = FindState();
        if (!State) continue;
        const int32 MatchIdx = MatchedWaterIndices[I];
        TWeakObjectPtr<AWaterActor> NewWater;
        if (LocalWaterRefs.IsValidIndex(MatchIdx)) NewWater = LocalWaterRefs[MatchIdx];
        const TWeakObjectPtr<AWaterActor> Previous = State->ActiveWater;
        if (NewWater == Previous) continue;

        State->ActiveWater = NewWater;
        if (AWaterActor* PrevWater = Previous.Get())
        {
            PrevWater->WaterTrigger(Actor, false);
            State = FindState();
            if (!State || State->ActiveWater != NewWater) continue;
        }
        if (AWaterActor* Water = NewWater.Get())
            Water->WaterTrigger(Sample.Actor.Get(), true);
    }

    return true;
}

void UWaterQuerySubsystem::Deinitialize()
{
    StopTriggerTicker();
    if (UWorld* World = GetWorld()) World->GetTimerManager().ClearTimer(ExclusionRenderRefreshTimer);
    ExclusionRenderRefreshTimer.Invalidate();
    TrackedActors.Empty();
    WaterActors.Empty();
    GlobalOcean.Reset();
    Super::Deinitialize();
}
