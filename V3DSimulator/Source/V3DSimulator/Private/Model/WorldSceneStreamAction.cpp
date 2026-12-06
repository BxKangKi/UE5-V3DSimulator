// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file WorldSceneStreamAction.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Model/WorldSceneStreamAction.h"
#include "System/V3DAINavigationSubsystem.h"
#include "System/V3DTagSubsystem.h"
#include "World/RailTrackSubsystem.h"
#include "Model/V3DMeshRendering.h"
#include "Simulator/NodeTokenLibrary.h"
#include "System/WorldSurfaceSubsystem.h"
#include "Model/WorldSceneStreamingSubsystem.h"
#include "System/V3DStreamingPolicy.h"
#include "System/V3DImpostor.h"
#include "System/V3DStreamingBudget.h"
#include "System/GameManagerSubSystem.h"
#include "System/MacroLibrary.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/BoxComponent.h"
#include "Components/SphereComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/RectLightComponent.h"
#include "Components/SpotLightComponent.h"
#include "Model/DynamicPointLightComponent.h"
#include "Engine/World.h"
#include "Engine/StaticMesh.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Setting/GameSettings.h"
#include "Model/StaticActor.h"
#include "Model/InstancedMeshActor.h"
#include "Model/V3DHISMChunkPolicy.h"
#include "Async/ParallelFor.h"
#include "System/StreamingMovementGateSubsystem.h"
#include "System/SafeFileIO.h"
#include "System/WorldBakedModelAsset.h"
#include "Misc/ScopeExit.h"
#include "System/V3DRuntimeSafety.h"
#include "TimerManager.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/StrongObjectPtr.h"
#include "World/WaterActor.h"

struct FWorldSceneStreamPlan
{
    TMap<FName, FModelNodeData> NodeMap;
    TMap<FName, FWaterStreamNodeData> WaterNodeMap;
    TMap<FName, FModelMeshData> MeshMap;
    TSet<FName> LoadedWaterNodes;
    TArray<FName> InvalidWaterNodes;
    TArray<FName> PendingLoadNodes;
    TArray<FName> PendingUnloadNodes;
    TSet<FName> PendingUnloadNodeSet;
    TArray<FName> PendingLoadWaterNodes;
    TArray<FName> PendingUnloadWaterNodes;
    TArray<FWorldSceneUnavailableRegion> UnavailableRegions;
    int32 OriginalNodeWorkCount = 0;
};

namespace
{
    // The baked facade builds detached runtime LODs on a worker and uses the guarded finalizer.
    // HISMC cannot select authored LODs if the shared UStaticMesh contains only LOD0.
    constexpr int32 DefaultRuntimeMultiLOD = 1;
    constexpr int32 DefaultMaxRuntimeLODs = 4;

    TAutoConsoleVariable<int32> CVarEnableRuntimeMultiLOD(
        TEXT("v3d.Streaming.EnableRuntimeMultiLOD"),
        DefaultRuntimeMultiLOD,
        TEXT("Enables glTFRuntime multi-LOD mesh assembly. 0 loads one validated LOD (prefers LOD0); 1 enables bounded multi-LOD."),
        ECVF_Default);

    TAutoConsoleVariable<int32> CVarMaxRuntimeLODs(
        TEXT("v3d.Streaming.MaxRuntimeLODs"),
        DefaultMaxRuntimeLODs,
        TEXT("Maximum number of runtime LOD levels built per static mesh (1..4). Default 4 preserves LOD0..LOD3 and impostor."),
        ECVF_Default);

    /** Every UObject/component mutation in this action is intentionally game-thread-only. */
    bool EnsureStreamActionGameThread(const TCHAR* FunctionName)
    {
        return ensureMsgf(IsInGameThread(), TEXT("%s must run on the game thread"), FunctionName);
    }

    bool ConfigureGeneratedMeshCollision(
        UInstancedStaticMeshComponent* Component,
        const FMeshData* MeshData,
        const bool bRenderOnly)
    {
        if (!IsValid(Component))
        {
            return false;
        }

        const bool bHasCustomColliders = MeshData && MeshData->Colliders.ContainsByPredicate([](const FModelCollider& C) { return C.Collider != EColliderType::None; });
        const bool bIsDecalMesh = V3DMeshRendering::FindDecalMaterial(Component->GetStaticMesh()) != nullptr;
        const bool bEnableCollision =
            !bRenderOnly && !bIsDecalMesh && MeshData
            && (MeshData->bComplexCollision || (MeshData->bSimpleCollision && !bHasCustomColliders));

        Component->SetGenerateOverlapEvents(false);
        UV3DAINavigationSubsystem::RegisterNavMeshComponent(Component, bEnableCollision);
        if (bEnableCollision)
        {
            if (UWorld* CompWorld = Component->GetWorld())
            {
                if (UV3DTagSubsystem* TagSub = CompWorld->GetSubsystem<UV3DTagSubsystem>())
                {
                    const AActor* Owner = Component->GetOwner();
                    if (IsValid(Owner))
                    {
                        for (const FName& OwnerTag : Owner->Tags)
                        {
                            TagSub->RegisterGlobalComponentTag(Component, OwnerTag.ToString());
                        }
                    }
                    for (const FName& CompTag : Component->ComponentTags)
                    {
                        TagSub->RegisterGlobalComponentTag(Component, CompTag.ToString());
                    }
                    if (const UStaticMesh* SM = Component->GetStaticMesh())
                    {
                        TArray<FString> MatTags;
                        for (const FStaticMaterial& Mat : SM->GetStaticMaterials())
                        {
                            MatTags.Reset();
                            TagSub->GetGlobalMaterialTags(Mat.MaterialSlotName.ToString(), MatTags);
                            if (IsValid(Mat.MaterialInterface))
                            {
                                TagSub->GetGlobalMaterialTags(Mat.MaterialInterface->GetName(), MatTags);
                            }
                            for (const FString& MatTag : MatTags)
                            {
                                TagSub->RegisterGlobalComponentTag(Component, MatTag);
                            }
                        }
                    }
                }
            }
        }
        if (!bEnableCollision)
        {
            Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
            Component->SetCollisionResponseToAllChannels(ECR_Ignore);
            return false;
        }

        Component->SetCollisionProfileName(TEXT("BlockAll"));
        Component->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
        Component->SetCollisionObjectType(ECC_WorldStatic);
        Component->SetCollisionResponseToAllChannels(ECR_Block);
        return true;
    }

    void BuildNativeStreamPlan(
        FWorldSceneStreamPlan& Plan,
        const TSet<FName>& LoadedMeshNodes,
        const FTransform& OwnerWorldTransform,
        const TArray<FVector>& ObserverLocations,
        const float Distance,
        const double MaxDistanceCm,
        const float UnloadDistanceMultiplier,
        const bool bRenderOnly,
        const TSharedPtr<FThreadSafeCounter, ESPMode::ThreadSafe>& Cancellation)
    {
        uint32 Examined = 0;
        const auto IsCancelled = [&Cancellation, &Examined]()
        {
            return (Examined++ & 255) == 0 && Cancellation.IsValid() && Cancellation->GetValue() != 0;
        };
        // Everything in this routine is detached native data. It is intentionally safe to execute
        // on a worker and must never dereference a UObject or Actor.
        Plan.InvalidWaterNodes.Reset();
        for (auto It = Plan.WaterNodeMap.CreateIterator(); It; ++It)
        {
            if (IsCancelled()) return;
            const FWaterStreamNodeData& Water = It.Value();
            if (It.Key().IsNone() || Water.Transform.ContainsNaN()
                || !FMath::IsFinite(Water.StreamRadius) || Water.StreamRadius <= 0.0f)
            {
                Plan.InvalidWaterNodes.Add(It.Key());
                Plan.LoadedWaterNodes.Remove(It.Key());
                It.RemoveCurrent();
            }
        }
        for (auto It = Plan.LoadedWaterNodes.CreateIterator(); It; ++It)
        {
            if (IsCancelled()) return;
            if (!Plan.WaterNodeMap.Contains(*It)) It.RemoveCurrent();
        }

        TSet<FName> ReferencedMeshes;
        ReferencedMeshes.Reserve(Plan.MeshMap.Num());
        for (auto It = Plan.NodeMap.CreateIterator(); It; ++It)
        {
            if (IsCancelled()) return;
            const FModelNodeData& Node = It.Value();
            if (It.Key().IsNone() || Node.MeshName.IsNone() || Node.Transform.ContainsNaN())
            {
                It.RemoveCurrent();
                continue;
            }
            ReferencedMeshes.Add(Node.MeshName);
        }

        for (auto It = Plan.MeshMap.CreateIterator(); It; ++It)
        {
            if (IsCancelled()) return;
            const FModelMeshData& Mesh = It.Value();
            const bool bHasRuntimeMesh = Mesh.LOD0 != INDEX_NONE || Mesh.LOD1 != INDEX_NONE
                || Mesh.LOD2 != INDEX_NONE || Mesh.LOD3 != INDEX_NONE;
            if (!ReferencedMeshes.Contains(It.Key()) || !bHasRuntimeMesh || Mesh.Size.ContainsNaN())
            {
                It.RemoveCurrent();
            }
        }
        for (auto It = Plan.NodeMap.CreateIterator(); It; ++It)
        {
            if (IsCancelled()) return;
            if (!Plan.MeshMap.Contains(It.Value().MeshName)) It.RemoveCurrent();
        }

        Plan.PendingLoadNodes.Reset();
        Plan.PendingUnloadNodes.Reset();
        Plan.PendingLoadWaterNodes.Reset();
        Plan.PendingUnloadWaterNodes.Reset();
        Plan.UnavailableRegions.Reset();
        Plan.PendingLoadNodes.Reserve(FMath::Min(Plan.NodeMap.Num(), 256));
        Plan.PendingUnloadNodes.Reserve(LoadedMeshNodes.Num());
        Plan.UnavailableRegions.Reserve(FMath::Min(Plan.NodeMap.Num(), 256));
        TMap<FName, int32> PendingNodeClusters;
        PendingNodeClusters.Reserve(FMath::Min(Plan.NodeMap.Num(), 256));
        TMap<FName, double> WaterDistanceSqCache;
        WaterDistanceSqCache.Reserve(Plan.WaterNodeMap.Num());

        const float SafeUnloadMultiplier = FMath::Max(1.0f, UnloadDistanceMultiplier);
        const auto NearestObserverDistanceSq = [&ObserverLocations](const FVector& WorldLocation)
        {
            double BestDistanceSq = TNumericLimits<double>::Max();
            for (const FVector& Observer : ObserverLocations)
            {
                BestDistanceSq = FMath::Min(
                    BestDistanceSq, static_cast<double>(FVector::DistSquared(Observer, WorldLocation)));
            }
            return BestDistanceSq;
        };
        // Partition HISM instances into spatial clusters bounded by MaxDistanceCm so transforms
        // that cannot be simultaneously visible within render distance are excluded into separate
        // HISM clusters. Each cluster's combined bounding box is evaluated atomically in parallel
        // so the entire HISM cluster loads/unloads as one unit without per-instance churn.
        const double ClusterCellSizeCm = FMath::Clamp(MaxDistanceCm, 10000.0, 200000.0);
        auto MakeRenderClusterKey = [ClusterCellSizeCm](const FVector& WorldPos) -> FIntVector
        {
            return V3DHISMChunkPolicy::Key(WorldPos, ClusterCellSizeCm);
        };
        struct FClusterSelection
        {
            FIntVector Key = FIntVector::ZeroValue;
            FBox CombinedWorldBounds = FBox(ForceInit);
            double Radius = 0.0;
            bool bResident = false;
            bool bSelected = false;
            double DistanceSq = 0.0;
        };
        TMap<FIntVector, int32> ClusterKeyToIndex;
        TArray<FClusterSelection> ClusterList;
        for (const auto& Pair : Plan.NodeMap)
        {
            if (IsCancelled()) return;
            const FModelNodeData& Node = Pair.Value;
            const FModelMeshData* Mesh = Plan.MeshMap.Find(Node.MeshName);
            if (!Mesh) continue;
            const FTransform Transform = Node.Transform * OwnerWorldTransform;
            const FIntVector Key = MakeRenderClusterKey(Transform.GetLocation());
            int32* FoundIdx = ClusterKeyToIndex.Find(Key);
            int32 ClusterIdx = FoundIdx ? *FoundIdx : INDEX_NONE;
            if (ClusterIdx == INDEX_NONE)
            {
                ClusterIdx = ClusterList.Num();
                ClusterKeyToIndex.Add(Key, ClusterIdx);
                FClusterSelection& NewCluster = ClusterList.AddDefaulted_GetRef();
                NewCluster.Key = Key;
            }
            FClusterSelection& Cluster = ClusterList[ClusterIdx];
            const FVector Half = Mesh->Size.GetAbs() * 0.5;
            const FBox InstanceWorldBox = FBox(-Half, Half).TransformBy(Transform);
            Cluster.CombinedWorldBounds += InstanceWorldBox;
            const double InstRadius = V3DStreamingPolicy::LoadRadius(
                Mesh->Size, Transform.GetScale3D().GetAbs().GetMax(), Distance, MaxDistanceCm);
            Cluster.Radius = FMath::Max(Cluster.Radius, InstRadius);
            if (Node.bAlwaysLoaded) Cluster.Radius = FMath::Max(Cluster.Radius, MaxDistanceCm);
            Cluster.bResident |= LoadedMeshNodes.Contains(Pair.Key);
        }
        // Parallel worker-thread distance evaluation across all HISM clusters using each cluster's
        // full combined bounding box as its effective mesh size.
        if (ClusterList.Num() > 0)
        {
            ParallelFor(ClusterList.Num(), [&](const int32 Idx)
            {
                FClusterSelection& Cluster = ClusterList[Idx];
                if (!Cluster.CombinedWorldBounds.IsValid)
                {
                    Cluster.bSelected = false;
                    Cluster.DistanceSq = TNumericLimits<double>::Max();
                    return;
                }
                const FVector CombinedSize = Cluster.CombinedWorldBounds.GetSize();
                const double CombinedRadius = FMath::Max(
                    Cluster.Radius,
                    V3DStreamingPolicy::LoadRadius(CombinedSize, 1.0, Distance, MaxDistanceCm));
                const double EffectiveRange = FMath::Min(
                    MaxDistanceCm * (Cluster.bResident ? SafeUnloadMultiplier : 1.0),
                    CombinedRadius * (Cluster.bResident ? SafeUnloadMultiplier : 1.0));
                Cluster.bSelected = V3DHISMChunkPolicy::InRange(
                    Cluster.CombinedWorldBounds, ObserverLocations, EffectiveRange);
                Cluster.DistanceSq = NearestObserverDistanceSq(Cluster.CombinedWorldBounds.GetCenter());
            }, ClusterList.Num() < 64 ? EParallelForFlags::ForceSingleThread : EParallelForFlags::None);
        }
        for (const TPair<FName, FModelNodeData>& NodePair : Plan.NodeMap)
        {
            if (IsCancelled()) return;
            const FModelNodeData& Info = NodePair.Value;
            const FModelMeshData* MeshPtr = Plan.MeshMap.Find(Info.MeshName);
            if (!MeshPtr) continue;

            const FTransform WorldTransform = Info.Transform * OwnerWorldTransform;
            const bool bIsLoaded = LoadedMeshNodes.Contains(NodePair.Key);
            const int32 ClusterIndex = ClusterKeyToIndex.FindChecked(MakeRenderClusterKey(WorldTransform.GetLocation()));
            const bool bInRange = ClusterList[ClusterIndex].bSelected;

            if (bIsLoaded)
            {
                if (!bInRange)
                {
                    PendingNodeClusters.Add(NodePair.Key, ClusterIndex);
                    Plan.PendingUnloadNodes.Add(NodePair.Key);
                }
                continue;
            }

            if (bInRange)
            {
                // Match IsNodeWithinCurrentRenderRange / IsLocationStreamingReady so a cluster
                // straddling MaxDistanceCm never admits an out-of-range node that ProcessLoadNode
                // immediately rejects and turns into an infinite RequestStreamingRefresh() loop.
                bool bWithinHardRenderCap = false;
                for (const FVector& Observer : ObserverLocations)
                {
                    if (V3DStreamingPolicy::BoundsInRenderRange(
                            FVector::ZeroVector, MeshPtr->Size, WorldTransform, Observer, MaxDistanceCm))
                    {
                        bWithinHardRenderCap = true;
                        break;
                    }
                }
                if (!bWithinHardRenderCap)
                {
                    continue;
                }
                PendingNodeClusters.Add(NodePair.Key, ClusterIndex);
                if (!bRenderOnly && (MeshPtr->Data.bComplexCollision || MeshPtr->Data.bSimpleCollision))
                {
                    const FVector HalfExtent = (MeshPtr->Size * 0.5f).GetAbs();
                    const FBox WorldBox = FBox(-HalfExtent, HalfExtent).TransformBy(WorldTransform);
                    const double WorldMaxDim = WorldBox.IsValid ? WorldBox.GetSize().GetMax() : 0.0;
                    // Only gate movement on large/structural collidable geometry (terrain, roads, large floors/buildings),
                    // never on small props/poles/foliage, and apply a tight world-space buffer after transform scale.
                    if (WorldBox.IsValid && (MeshPtr->Data.bComplexCollision || WorldMaxDim >= 400.0))
                    {
                        FWorldSceneUnavailableRegion& Region = Plan.UnavailableRegions.AddDefaulted_GetRef();
                        Region.NodeName = NodePair.Key;
                        Region.WorldBounds = WorldBox.ExpandBy(FVector(50.0, 50.0, 50.0));
                    }
                }
                Plan.PendingLoadNodes.Add(NodePair.Key);
            }
        }

        const double WaterDistanceRadius = FMath::Min<double>(
            FMath::Max<double>(Distance * 1024.0, 2048.0), MaxDistanceCm);
        const double OwnerMaxScale = OwnerWorldTransform.GetScale3D().GetAbs().GetMax();
        for (const TPair<FName, FWaterStreamNodeData>& WaterPair : Plan.WaterNodeMap)
        {
            if (IsCancelled()) return;
            const FVector WaterWorldLocation =
                (WaterPair.Value.Transform * OwnerWorldTransform).GetLocation();
            const double CurrentDistSq = NearestObserverDistanceSq(WaterWorldLocation);
            WaterDistanceSqCache.Add(WaterPair.Key, CurrentDistSq);

            const double WaterWorldRadius = static_cast<double>(WaterPair.Value.StreamRadius) * OwnerMaxScale;
            const double LoadRadius = FMath::Min<double>(
                FMath::Max<double>(WaterWorldRadius, WaterDistanceRadius), MaxDistanceCm) + WaterWorldRadius;
            const double UnloadRadius = LoadRadius * static_cast<double>(SafeUnloadMultiplier);
            if (Plan.LoadedWaterNodes.Contains(WaterPair.Key))
            {
                if (CurrentDistSq > FMath::Square(UnloadRadius))
                {
                    Plan.PendingUnloadWaterNodes.Add(WaterPair.Key);
                }
            }
            else if (CurrentDistSq <= FMath::Square(LoadRadius))
            {
                Plan.PendingLoadWaterNodes.Add(WaterPair.Key);
            }
        }
        if (Cancellation.IsValid() && Cancellation->GetValue() != 0) return;
        // The node pass already resolved both the transform and spatial cluster. Reuse its key for sorting.
        const auto ChunkOrder = [&ClusterList, &PendingNodeClusters](FName A, FName B, bool bUnload)
        {
            const int32 IndexA = PendingNodeClusters.FindChecked(A);
            const int32 IndexB = PendingNodeClusters.FindChecked(B);
            if (IndexA == IndexB) return A.LexicalLess(B);
            const FClusterSelection& CA = ClusterList[IndexA];
            const FClusterSelection& CB = ClusterList[IndexB];
            if (CA.DistanceSq != CB.DistanceSq)
                return bUnload ? CA.DistanceSq > CB.DistanceSq : CA.DistanceSq < CB.DistanceSq;
            if (CA.Key.X != CB.Key.X) return CA.Key.X < CB.Key.X;
            if (CA.Key.Y != CB.Key.Y) return CA.Key.Y < CB.Key.Y;
            return CA.Key.Z < CB.Key.Z;
        };
        Plan.PendingLoadNodes.Sort([&ChunkOrder](FName A, FName B) { return ChunkOrder(A, B, false); });
        Plan.PendingUnloadNodes.Sort([&ChunkOrder](FName A, FName B) { return ChunkOrder(A, B, true); });
        Plan.PendingLoadWaterNodes.Sort([&WaterDistanceSqCache](const FName A, const FName B) { return WaterDistanceSqCache.FindChecked(A) < WaterDistanceSqCache.FindChecked(B); });
        Plan.PendingUnloadWaterNodes.Sort([&WaterDistanceSqCache](const FName A, const FName B) { return WaterDistanceSqCache.FindChecked(A) > WaterDistanceSqCache.FindChecked(B); });
    }
}

UWorldSceneStreamAction *UWorldSceneStreamAction::StreamAsync(
    UObject *WorldContextObject,
    AStaticActor *Actor,
    AInstancedMeshActor *InMeshActor,
    const FVector &InPlayerLocation,
    const FglTFRuntimeStaticMeshConfig &StaticMeshConfig,
    int32 InChunkSize,
    bool bInRenderOnly,
    bool bInWaterGroup,
    float InUnloadDistanceMultiplier)
{
    TArray<FVector> Observers;
    Observers.Add(InPlayerLocation);
    return StreamAsyncForObservers(
        WorldContextObject, Actor, InMeshActor, Observers, StaticMeshConfig,
        InChunkSize, bInRenderOnly, bInWaterGroup, InUnloadDistanceMultiplier);
}

UWorldSceneStreamAction* UWorldSceneStreamAction::StreamAsyncForObservers(
    UObject* WorldContextObject,
    AStaticActor* Actor,
    AInstancedMeshActor* InMeshActor,
    const TArray<FVector>& InObserverLocations,
    const FglTFRuntimeStaticMeshConfig& StaticMeshConfig,
    int32 InChunkSize,
    bool bInRenderOnly,
    bool bInWaterGroup,
    float InUnloadDistanceMultiplier)
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::StreamAsyncForObservers")))
    {
        return nullptr;
    }

    TArray<FVector> ValidObservers;
    ValidObservers.Reserve(InObserverLocations.Num());
    for (const FVector& Observer : InObserverLocations)
    {
        if (!Observer.ContainsNaN()
            && FMath::IsFinite(Observer.X) && FMath::IsFinite(Observer.Y) && FMath::IsFinite(Observer.Z))
        {
            ValidObservers.Add(Observer);
        }
    }

    if (!IsValid(Actor)
        || (bInWaterGroup ? IsValid(InMeshActor) : !IsValid(InMeshActor))
        || (!bInWaterGroup && InMeshActor->GetOwner() != Actor)
        || ValidObservers.IsEmpty()
        || InChunkSize <= 0
        || !FMath::IsFinite(InUnloadDistanceMultiplier) || InUnloadDistanceMultiplier < 1.0f
        || Actor->GetActorTransform().ContainsNaN())
    {
        return nullptr;
    }

    const float InDistance = V3DStreamingPolicy::GetScreenSizeDistance(Actor);

    auto* Action = NewObject<UWorldSceneStreamAction>();
    Action->WorldContextObject = WorldContextObject;
    Action->OwnerActor = Actor;
    Action->MeshActor = InMeshActor;
    Action->Asset = Actor->GetBakedAsset();
    Action->DecalLight = Actor->GetDecalLight();
    Action->WaterClass = Actor->GetWaterClass();
    Action->bWaterGroup = bInWaterGroup;
    Action->ObserverLocations = MoveTemp(ValidObservers);
    Action->MaxRenderDistanceCm = V3DStreamingPolicy::GetMaxRenderDistanceCm(Actor);
    if (bInWaterGroup)
    {
        Action->GroupName = NAME_None;
        Action->WaterNodeMap = Actor->GetWaterNodeMapRef();
        Action->LoadedWaterNodes = Actor->GetLoadedWaterNodesRef();
        Action->WaterActorMap = Actor->GetWaterActorMapRef();
    }
    else
    {
        Action->GroupName = InMeshActor->GetGroupName();
        float MaxWorldRadius = static_cast<float>(FMath::Min(Action->MaxRenderDistanceCm, V3DHISMChunkPolicy::ChunkSizeCm));
        for (const FName MeshName : InMeshActor->GetReferencedMeshNames())
        {
            const FModelMeshData* MeshData = Actor->GetAllMeshMapRef().Find(MeshName);
            if (!MeshData) return nullptr;
            Action->MeshMap.Add(MeshName, *MeshData);
            MaxWorldRadius = FMath::Max(MaxWorldRadius, float(V3DStreamingPolicy::LoadRadius(
                MeshData->Size, InMeshActor->GetMaxNodeScale()
                    * Actor->GetActorScale3D().GetAbs().GetMax(), InDistance, Action->MaxRenderDistanceCm)));
        }

        // Snapshot construction and full-cell node copying happen on the planning worker.
        Action->PlanningWorldRadius = MaxWorldRadius * FMath::Clamp(InUnloadDistanceMultiplier, 1.0f, 2.0f);
    }
    Action->Distance = InDistance;
    Action->UnloadDistanceMultiplier = FMath::Clamp(InUnloadDistanceMultiplier, 1.0f, 2.0f);
    Action->ChunkSize = InChunkSize;
    Action->StaticMeshConfig = StaticMeshConfig;
    if (UGameManagerSubSystem* GameManager = UGameManagerSubSystem::GetSubSystem(WorldContextObject))
    {
        Action->MaterialReferenceGuard = GameManager->AcquireMaterialDefaultReferenceGuard();
        if (const UGameSettings* Settings = GameManager->GetGameSettings()) Action->FrameTimeBudgetMs = Settings->GetStreamingFrameTimeBudgetMs();
    }
    Action->FrameTimeBudgetMs = FMath::Clamp(Action->FrameTimeBudgetMs, 0.25f, 4.0f);
    Action->bRenderOnly = bInRenderOnly;
    Action->AddToRoot();
    return Action;
}


void UWorldSceneStreamAction::CancelAndRelease()
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::CancelAndRelease")))
    {
        return;
    }

    AbortAndRelease();
}

void UWorldSceneStreamAction::AbortAndRelease(UStaticMesh* OrphanedMesh)
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::AbortAndRelease")))
    {
        return;
    }

    bAbortRequested = true;
    // Water actions own a partial spawn/unload result until completion. Preserve that result
    // for a live retry; during teardown destroy it now so newly spawned water cannot be orphaned.
    if (bWaterGroup && TotalOperationCount > 0)
    {
        FWorldSceneStreamResult WaterState;
        WaterState.WaterNodeMap = MoveTemp(WaterNodeMap);
        WaterState.LoadedWaterNodes = MoveTemp(LoadedWaterNodes);
        WaterState.WaterActorMap = MoveTemp(WaterActorMap);
        if (!IsValid(OwnerActor)
            || !OwnerActor->PreserveAbortedWaterState(this, MoveTemp(WaterState)))
            for (auto& Pair : WaterState.WaterActorMap)
                if (IsValid(Pair.Value)) Pair.Value->Destroy();
    }
    bPreparationInFlight = false;
    if (PreparationCancellation.IsValid()) PreparationCancellation->Increment();
    PreparationCancellation.Reset();
    ++PreparationSerial;

    UWorld* World = nullptr;
    if (IsValid(OwnerActor))
    {
        World = OwnerActor->GetWorld();
    }
    else if (IsValid(WorldContextObject))
    {
        World = WorldContextObject->GetWorld();
    }

    if (World)
    {
        World->GetTimerManager().ClearTimer(ProcessTimerHandle);
    }

    Progress.Clear();
    Completed.Clear();
    if (IsValid(GeneratedMeshWorldContext)) GeneratedMeshWorldContext->CancelBuild();

    // Planning rows and actor references are no longer needed by a cancelled terminal callback.
    // Release them immediately even if an admitted read/native build still needs its own pins.
    NodeMap.Empty();
    WaterNodeMap.Empty();
    MeshMap.Empty();
    LoadedWaterNodes.Empty();
    WaterActorMap.Empty();
    PendingUnavailableRegions.Empty();
    PreparedInstances.Empty();
    PreparedInstanceOffset = 0;
    bInstancePreparationInFlight = false;
    PendingLoadNodes.Empty();
    PendingUnloadNodes.Empty();
    PendingUnloadNodeSet.Empty();
    PendingLoadWaterNodes.Empty();
    PendingUnloadWaterNodes.Empty();
    bRetryMeshLoadPending = false;
    MeshLoadRecovery.Reset();
    MeshActor = nullptr;
    ObserverLocations.Empty();
    CurrentRenderObservers.Empty();

    // Do not release the facade/action while its .dat read or mesh finalizer is still active.
    // SetStaticMesh receives the terminal callback and completes deferred cleanup.
    if (bStaticMeshLoadInFlight && OrphanedMesh == nullptr)
    {
        OwnerActor = nullptr;
        WorldContextObject = nullptr;
        return;
    }

    bStaticMeshLoadInFlight = false;
    if (IsValid(OrphanedMesh) && !OrphanedMesh->IsAsset())
    {
        OrphanedMesh->ClearFlags(RF_Public | RF_Standalone);
    }

    CurrentUnavailableRegionIndex = 0;
    TotalOperationCount = 0;
    TotalSkippedOperationCount = 0;

    bWaitingForMeshCallback = false;
    TreeWaitStartedAt = 0.0;
    bForcedTreeBuild = false;
    CurrentRenderObservers.Empty();
    ObserverLocations.Empty();
    Asset = nullptr;
    OwnerActor = nullptr;
    MeshActor = nullptr;
    WorldContextObject = nullptr;
    MaterialReferenceGuard = nullptr;
    if (IsValid(GeneratedMeshWorldContext))
    {
        GeneratedMeshWorldContext->ReleaseWorldPin();
    }
    GeneratedMeshWorldContext = nullptr;
    DecalLight = nullptr;
    WaterClass = nullptr;
    StaticMeshConfig = FglTFRuntimeStaticMeshConfig();
    CurrentLoadingNode = NAME_None;
    CurrentLoadingMesh = NAME_None;
    bIsLoading = false;
    bRenderOnly = false;
    const bool bDidUnloadWork = (CurrentUnloadIndex > 0) || (CurrentUnloadWaterIndex > 0) || bAbortRequested;
    if (IsRooted())
    {
        RemoveFromRoot();
    }
    if (bDidUnloadWork)
    {
        FV3DStreamingBudget::NotifyUnloaded();
    }
}

void UWorldSceneStreamAction::Activate()
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::Activate"))) return;
    if (bActivated || bAbortRequested) return;
    bActivated = true;

    bAbortRequested = false;
    bGroupFailed = false;
    bStaticMeshLoadInFlight = false;
    if (!IsValid(OwnerActor) || !IsValid(WorldContextObject)
        || (!bWaterGroup && !IsValid(MeshActor)))
    {
        AbortAndRelease();
        return;
    }

    StartStreamPlanAsync();
}

void UWorldSceneStreamAction::StartStreamPlanAsync()
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::StartStreamPlanAsync"))) return;
    if (bAbortRequested || bPreparationInFlight || !IsValid(OwnerActor)
        || (!bWaterGroup && !IsValid(MeshActor)))
    {
        AbortAndRelease();
        return;
    }

    FWorldSceneStreamPlan Plan;
    Plan.NodeMap = MoveTemp(NodeMap);
    Plan.WaterNodeMap = MoveTemp(WaterNodeMap);
    Plan.MeshMap = MoveTemp(MeshMap);
    Plan.LoadedWaterNodes = MoveTemp(LoadedWaterNodes);

    const auto Definitions = IsValid(MeshActor) ? MeshActor->CaptureDefinitions()
        : TSharedPtr<const FInstancedMeshGroupInitData, ESPMode::ThreadSafe>();
    const auto LoadedMeshNodes = IsValid(MeshActor) ? MeshActor->CaptureLoadedNodes()
        : TSharedPtr<const TSet<FName>, ESPMode::ThreadSafe>();
    const float PlanningRadius = PlanningWorldRadius;
    const FTransform OwnerTransform = OwnerActor->GetActorTransform();
    const TArray<FVector> PlanningObserverLocations = ObserverLocations;
    const float PlanningDistance = Distance;
    const double PlanningMaxDistanceCm = MaxRenderDistanceCm;
    const float PlanningUnloadMultiplier = UnloadDistanceMultiplier;
    const bool bPlanningRenderOnly = bRenderOnly;
    const uint32 Serial = ++PreparationSerial;
    PreparationCancellation = MakeShared<FThreadSafeCounter, ESPMode::ThreadSafe>();
    const auto Cancellation = PreparationCancellation;
    bPreparationInFlight = true;
    if (!Definitions.IsValid() && Plan.NodeMap.IsEmpty() && Plan.WaterNodeMap.IsEmpty())
    {
        // No I/O/UObject work exists for this group. Do not spend a worker dispatch and a
        // whole frame occupying a planning slot just to return an empty plan.
        ApplyPreparedPlan(MoveTemp(Plan), Serial);
        return;
    }
    TWeakObjectPtr<UWorldSceneStreamAction> WeakThis(this);

    const bool bQueued = FSafeFileIO::RunTrackedWorker(
        [WeakThis, Serial, Plan = MoveTemp(Plan), Definitions, LoadedMeshNodes, PlanningRadius,
            OwnerTransform, PlanningObserverLocations, PlanningDistance, PlanningMaxDistanceCm, PlanningUnloadMultiplier, bPlanningRenderOnly, Cancellation]() mutable
        {
            if (Cancellation->GetValue() != 0) return;
            const TSet<FName> EmptyLoaded;
            const TSet<FName>& Loaded = LoadedMeshNodes.IsValid() ? *LoadedMeshNodes : EmptyLoaded;
            if (Definitions.IsValid())
            {
                AInstancedMeshActor::BuildNativeNodeSnapshot(*Definitions, Loaded, PlanningObserverLocations,
                    OwnerTransform, PlanningRadius, Plan.NodeMap, PlanningMaxDistanceCm);
            }
            Plan.OriginalNodeWorkCount = Plan.NodeMap.Num() + Plan.WaterNodeMap.Num();
            BuildNativeStreamPlan(Plan, Loaded, OwnerTransform, PlanningObserverLocations,
                PlanningDistance, PlanningMaxDistanceCm, PlanningUnloadMultiplier, bPlanningRenderOnly, Cancellation);
            if (Cancellation->GetValue() != 0) return;
            // A time-sliced unload previously rebuilt all remaining names on every frame,
            // turning large departures into quadratic hashing/allocation work. Build this
            // membership table once, off the game thread; the game thread retires names
            // as they are unloaded and releases the table when unloading completes.
            Plan.PendingUnloadNodeSet.Reserve(Plan.PendingUnloadNodes.Num());
            for (int32 Index = 0; Index < Plan.PendingUnloadNodes.Num(); ++Index)
            {
                if ((Index & 255) == 0 && Cancellation->GetValue() != 0) return;
                Plan.PendingUnloadNodeSet.Add(Plan.PendingUnloadNodes[Index]);
            }
            FSafeFileIO::DispatchTrackedGameThread(
                [WeakThis, Serial, Plan = MoveTemp(Plan)]() mutable
                {
                    UWorldSceneStreamAction* Action = WeakThis.Get();
                    if (!IsValid(Action)) return;
                    Action->ApplyPreparedPlan(MoveTemp(Plan), Serial);
                });
        });

    if (!bQueued)
    {
        bPreparationInFlight = false;
        AbortAndRelease();
    }
}

void UWorldSceneStreamAction::ApplyPreparedPlan(FWorldSceneStreamPlan&& Plan, const uint32 Serial)
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::ApplyPreparedPlan"))) return;
    if (Serial != PreparationSerial || bAbortRequested || !bPreparationInFlight) return;
    if (!IsValid(OwnerActor) || !IsValid(OwnerActor->GetWorld())
        || (!bWaterGroup && !IsValid(MeshActor)))
    {
        // A planning worker can finish after its actor/world has gone away. This action is rooted
        // until its terminal path runs, so silently discarding the current plan leaks the root.
        AbortAndRelease();
        return;
    }
    const TStrongObjectPtr<UWorldSceneStreamAction> ActionPin(this);
    bPreparationInFlight = false;

    NodeMap = MoveTemp(Plan.NodeMap);
    WaterNodeMap = MoveTemp(Plan.WaterNodeMap);
    MeshMap = MoveTemp(Plan.MeshMap);
    LoadedWaterNodes = MoveTemp(Plan.LoadedWaterNodes);
    PendingLoadNodes = MoveTemp(Plan.PendingLoadNodes);
    PendingUnloadNodes = MoveTemp(Plan.PendingUnloadNodes);
    PendingUnloadNodeSet = MoveTemp(Plan.PendingUnloadNodeSet);
    PendingLoadWaterNodes = MoveTemp(Plan.PendingLoadWaterNodes);
    PendingUnloadWaterNodes = MoveTemp(Plan.PendingUnloadWaterNodes);

    for (const FName InvalidWaterName : Plan.InvalidWaterNodes)
    {
        if (TObjectPtr<AWaterActor>* WaterPtr = WaterActorMap.Find(InvalidWaterName))
        {
            if (IsValid(WaterPtr->Get())) WaterPtr->Get()->Destroy();
        }
        if (bAbortRequested || !IsValid(OwnerActor)) return;
        WaterActorMap.Remove(InvalidWaterName);
    }

    PendingUnavailableRegions = MoveTemp(Plan.UnavailableRegions);
    CurrentUnavailableRegionIndex = 0;

    ChunkSize = FMath::Max(1, FMath::Min(
        FMath::Max(1, NodeMap.Num() + WaterNodeMap.Num()), ChunkSize));
    CurrentLoadIndex = 0;
    CurrentUnloadIndex = 0;
    CurrentLoadWaterIndex = 0;
    CurrentUnloadWaterIndex = 0;
    const int32 PendingOperationCount = PendingLoadNodes.Num() + PendingUnloadNodes.Num()
        + PendingLoadWaterNodes.Num() + PendingUnloadWaterNodes.Num();
    TotalOperationCount = Plan.OriginalNodeWorkCount;
    TotalSkippedOperationCount = FMath::Max(0, TotalOperationCount - PendingOperationCount);
    bIsLoading = false;
    BroadcastProgress();
    ProcessChunk();
}

void UWorldSceneStreamAction::ReleaseActionReferences()
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::ReleaseActionReferences")))
    {
        return;
    }

    bPreparationInFlight = false;
    if (PreparationCancellation.IsValid()) PreparationCancellation->Increment();
    PreparationCancellation.Reset();
    ++PreparationSerial;
    UWorld* World = IsValid(OwnerActor) ? OwnerActor->GetWorld() : (IsValid(WorldContextObject) ? WorldContextObject->GetWorld() : nullptr);
    if (World)
    {
        World->GetTimerManager().ClearTimer(ProcessTimerHandle);
    }

    bWaitingForMeshCallback = false;
    TreeWaitStartedAt = 0.0;
    bForcedTreeBuild = false;
    CurrentRenderObservers.Empty();
    ObserverLocations.Empty();
    Asset = nullptr;
    OwnerActor = nullptr;
    MeshActor = nullptr;
    WorldContextObject = nullptr;
    MaterialReferenceGuard = nullptr;
    if (IsValid(GeneratedMeshWorldContext))
    {
        GeneratedMeshWorldContext->ReleaseWorldPin();
    }
    GeneratedMeshWorldContext = nullptr;
    PendingUnavailableRegions.Empty();
    CurrentUnavailableRegionIndex = 0;
    bRetryMeshLoadPending = false;
    MeshLoadRecovery.Reset();
    PreparedInstances.Empty();
    PreparedInstanceOffset = 0;
    bInstancePreparationInFlight = false;
    PendingLoadNodes.Empty();
    PendingUnloadNodes.Empty();
    PendingUnloadNodeSet.Empty();
    PendingLoadWaterNodes.Empty();
    PendingUnloadWaterNodes.Empty();
    TotalOperationCount = 0;
    TotalSkippedOperationCount = 0;
    NodeMap.Empty();
    WaterNodeMap.Empty();
    MeshMap.Empty();
    LoadedWaterNodes.Empty();
    WaterActorMap.Empty();
    DecalLight = nullptr;
    WaterClass = nullptr;
    StaticMeshConfig = FglTFRuntimeStaticMeshConfig();
    Progress.Clear();
    Completed.Clear();
    CurrentLoadingNode = NAME_None;
    CurrentLoadingMesh = NAME_None;
    bIsLoading = false;
    bStaticMeshLoadInFlight = false;
    bAbortRequested = true;
    bRenderOnly = false;
    if (IsRooted())
    {
        RemoveFromRoot();
    }
}

void UWorldSceneStreamAction::StartInstanceBatchPreparation()
{
    check(IsInGameThread());
    if (bInstancePreparationInFlight || bAbortRequested || !IsValid(MeshActor)) return;
    // At most 2048 detached rows per active group; never duplicate a million-transform scene.
    const int32 Count = FMath::Min(2048, PendingLoadNodes.Num() - CurrentLoadIndex);
    if (Count <= 0) return;
    TArray<FWorldPreparedInstance> Rows; Rows.SetNum(Count);
    for (int32 Index = 0; Index < Count; ++Index)
    {
        FWorldPreparedInstance& Row = Rows[Index];
        Row.NodeName = PendingLoadNodes[CurrentLoadIndex + Index];
        const FModelNodeData* Node = NodeMap.Find(Row.NodeName);
        const FModelMeshData* Mesh = Node ? MeshMap.Find(Node->MeshName) : nullptr;
        if (Mesh)
        {
            Row.LocalTransform = Node->Transform;
            Row.bValid = true;
            Row.bHasDynamicAttachments = !Mesh->Data.Colliders.IsEmpty() || !Mesh->Data.Lights.IsEmpty();
        }
    }
    const FTransform ActorTransform = MeshActor->GetActorTransform();
    const int32 Begin = CurrentLoadIndex;
    const uint32 Serial = PreparationSerial;
    const auto Cancellation = PreparationCancellation;
    TWeakObjectPtr<UWorldSceneStreamAction> WeakThis(this);
    bInstancePreparationInFlight = true;
    const double ClusterCellSizeCm = FMath::Clamp(MaxRenderDistanceCm, 10000.0, 200000.0);
    const bool bQueued = FSafeFileIO::RunTrackedWorker(
        [Rows = MoveTemp(Rows), ActorTransform, ClusterCellSizeCm, Begin, Serial, Cancellation, WeakThis]() mutable
        {
            if (Cancellation.IsValid() && Cancellation->GetValue() != 0) return;
            // A bounded four-lane job; each lane writes disjoint rows, and reads only native data.
            const int32 Lanes = Rows.Num() >= 256 ? 4 : 1;
            ParallelFor(Lanes, [&](int32 Lane)
            {
                for (int32 Index = Lane; Index < Rows.Num(); Index += Lanes)
                {
                    if (Cancellation.IsValid() && Cancellation->GetValue() != 0) return;
                    auto& Row = Rows[Index];
                    Row.bValid &= !ActorTransform.ContainsNaN() && !Row.LocalTransform.ContainsNaN()
                        && Row.LocalTransform.GetRotation().IsNormalized();
                    if (Row.bValid)
                    {
                        const FVector WorldPos = ActorTransform.TransformPosition(Row.LocalTransform.GetLocation());
                        Row.WorldChunk = V3DHISMChunkPolicy::Key(WorldPos, ClusterCellSizeCm);
                    }
                }
            });
            if (Cancellation.IsValid() && Cancellation->GetValue() != 0) return;
            FSafeFileIO::DispatchTrackedGameThread([Rows = MoveTemp(Rows), ActorTransform, Begin, Serial, WeakThis]() mutable
            {
                auto* Action = WeakThis.Get();
                if (!IsValid(Action) || Action->bAbortRequested || Action->PreparationSerial != Serial) return;
                Action->bInstancePreparationInFlight = false;
                if (Action->CurrentLoadIndex != Begin || !IsValid(Action->OwnerActor) || !IsValid(Action->MeshActor))
                { Action->AbortAndRelease(); return; }
                Action->PreparedInstances = MoveTemp(Rows); Action->PreparedInstanceOffset = 0;
                Action->PreparedActorTransform = ActorTransform;
                if (UWorld* World = Action->OwnerActor->GetWorld())
                    Action->ProcessTimerHandle = World->GetTimerManager().SetTimerForNextTick(
                        FTimerDelegate::CreateUObject(Action, &UWorldSceneStreamAction::ProcessChunk));
                else Action->AbortAndRelease();
            });
        });
    if (!bQueued) { bInstancePreparationInFlight = false; AbortAndRelease(); }
}

int32 UWorldSceneStreamAction::ApplyInstanceBatch(int32 MaxCount)
{
    check(IsInGameThread());
    int32 Count = FMath::Min(MaxCount, PreparedInstances.Num() - PreparedInstanceOffset);
    // A shared mesh group may contain aliases with different collision/light definitions.
    // Finish a cheap prefix alone or limit a mixed batch to 16 before invoking component callbacks.
    for (int32 Offset = 0; Offset < Count; ++Offset)
    {
        if (PreparedInstances[PreparedInstanceOffset + Offset].bHasDynamicAttachments)
        {
            Count = FMath::Min(Count, FMath::Max(16, Offset));
            break;
        }
    }
    if (Count <= 0 || !IsValid(MeshActor) || bAbortRequested) return 0;
    if (!PendingLoadNodes.IsValidIndex(CurrentLoadIndex)
        || PreparedInstances[PreparedInstanceOffset].NodeName != PendingLoadNodes[CurrentLoadIndex])
    { PreparedInstances.Reset(); PreparedInstanceOffset = 0; return 0; }
    TArray<FWorldPreparedInstance> Visible; Visible.Reserve(Count);
    const FTransform ActorTransform = MeshActor->GetActorTransform();
    const bool bOwnerMoved = !ActorTransform.Equals(PreparedActorTransform);
    for (int32 Index = 0; Index < Count; ++Index)
    {
        auto Row = PreparedInstances[PreparedInstanceOffset + Index];
        if (!Row.bValid) { FailGroup(TEXT("InstancePreparation"), TEXT("Invalid instance transform"), Row.NodeName); return 0; }
        if (MeshActor->IsNodeLoaded(Row.NodeName)) continue;
        if (bOwnerMoved)
        {
            const double ClusterCellSizeCm = FMath::Clamp(MaxRenderDistanceCm, 10000.0, 200000.0);
            const FVector WorldPos = ActorTransform.TransformPosition(Row.LocalTransform.GetLocation());
            Row.WorldChunk = V3DHISMChunkPolicy::Key(WorldPos, ClusterCellSizeCm);
        }
        Visible.Add(MoveTemp(Row));
    }
    TArray<FName> Added;
    const bool bAdded = MeshActor->AddNodeInstances(Visible, Added);
    for (const FName Name : Added)
    {
        if (bAbortRequested || !IsValid(OwnerActor) || !IsValid(MeshActor)) return 0;
        const FModelNodeData* Node = NodeMap.Find(Name);
        if (!Node)
        {
            FailGroup(TEXT("InstancePreparation"), TEXT("Prepared node is missing from the active plan"), Name);
            return 0;
        }
        if (const auto* MeshData = MeshMap.Find(Node->MeshName)) SpawnStreamComponents(Name, *Node, MeshData->Data);
        if (bAbortRequested || !IsValid(OwnerActor) || !IsValid(MeshActor)) return 0;
        if (UWorld* World = OwnerActor->GetWorld())
            if (auto* Gate = World->GetSubsystem<UStreamingMovementGateSubsystem>())
                Gate->SetModelRegionAvailable(MeshActor.Get(), Name, FBox(ForceInit), true);
    }
    // The final gate update can also re-enter streaming. A cancelled/failed partial
    // batch owns no remaining cursor state; do not advance offsets into cleared arrays.
    if (bAbortRequested || !IsValid(OwnerActor) || !IsValid(MeshActor)) return 0;
    if (!bAdded) { FailGroup(TEXT("AddInstances"), TEXT("Batch registration failed; completed pages retained")); return 0; }
    CurrentLoadIndex += Count; PreparedInstanceOffset += Count;
    if (PreparedInstanceOffset == PreparedInstances.Num()) { PreparedInstances.Reset(); PreparedInstanceOffset = 0; }
    return Count;
}

void UWorldSceneStreamAction::ProcessChunk()
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::ProcessChunk"))) return;
    if (bAbortRequested || !IsValid(OwnerActor) || !IsValid(OwnerActor->GetWorld()))
    { AbortAndRelease(); return; }
    // Progress/spawn/overlap callbacks may clear both the root and the owning scene's
    // reference. Keep this action alive until the current synchronous stack unwinds.
    const TStrongObjectPtr<UWorldSceneStreamAction> ActionPin(this);
    const double SliceStartSeconds = FPlatformTime::Seconds();
    const double SliceBudgetSeconds = FMath::Min(
        static_cast<double>(FMath::Clamp(FrameTimeBudgetMs, 0.25f, 1.5f)) * 0.001,
        FV3DStreamingBudget::RemainingSceneSeconds());
    if (SliceBudgetSeconds <= 0.0)
    {
        if (UWorld* World = OwnerActor->GetWorld())
            ProcessTimerHandle = World->GetTimerManager().SetTimerForNextTick(
                FTimerDelegate::CreateUObject(this, &UWorldSceneStreamAction::ProcessChunk));
        return;
    }
    ON_SCOPE_EXIT { FV3DStreamingBudget::ChargeSceneSeconds(FPlatformTime::Seconds() - SliceStartSeconds); };
    RefreshRenderRangeSnapshot();
    int32 OperationsThisSlice = 0;
    bool bProgressChanged = false;
    const auto HasSliceBudget = [&]()
    {
        return !bAbortRequested && IsValid(OwnerActor) && IsValid(OwnerActor->GetWorld())
            && OperationsThisSlice < ChunkSize
            && (OperationsThisSlice == 0 || (FPlatformTime::Seconds() - SliceStartSeconds) < SliceBudgetSeconds);
    };
    // Large chunks also have many gate regions. Register these within the same frame budget
    // instead of an unbounded game-thread loop in ApplyPreparedPlan.
    while (CurrentUnavailableRegionIndex < PendingUnavailableRegions.Num() && HasSliceBudget())
    {
        const auto& Region = PendingUnavailableRegions[CurrentUnavailableRegionIndex++];
        if (UWorld* World = OwnerActor->GetWorld())
            if (auto* Gate = World->GetSubsystem<UStreamingMovementGateSubsystem>())
                Gate->SetModelRegionAvailable(MeshActor.Get(), Region.NodeName, Region.WorldBounds, false);
        ++OperationsThisSlice;
    }
    const bool bHasPendingLoads = CurrentLoadIndex < PendingLoadNodes.Num() || CurrentLoadWaterIndex < PendingLoadWaterNodes.Num();
    const int32 UnloadQuota = bHasPendingLoads ? FMath::Max(1, ChunkSize / 2) : ChunkSize;
    int32 UnloadsThisSlice = 0;
    while (CurrentUnloadWaterIndex < PendingUnloadWaterNodes.Num() && UnloadsThisSlice < UnloadQuota && HasSliceBudget())
    { ProcessUnloadWaterNode(PendingUnloadWaterNodes[CurrentUnloadWaterIndex++]); ++OperationsThisSlice; ++UnloadsThisSlice; bProgressChanged = true; }
    while (CurrentUnloadIndex < PendingUnloadNodes.Num() && UnloadsThisSlice < UnloadQuota && HasSliceBudget())
    {
        const FName UnloadNode = PendingUnloadNodes[CurrentUnloadIndex];
        // A whole-page unload can retire names that still occur later in the sorted
        // queue. Skip retired names even if a callback has since reloaded that name.
        if (!PendingUnloadNodeSet.Contains(UnloadNode)
            || (IsValid(MeshActor) && !MeshActor->IsNodeLoaded(UnloadNode)))
        {
            PendingUnloadNodeSet.Remove(UnloadNode);
            ++CurrentUnloadIndex;
            ++OperationsThisSlice;
            bProgressChanged = true;
            continue;
        }
        if (IsValid(MeshActor) && !MeshActor->CanMutateNode(UnloadNode)) break;
        TArray<FName> WholePageRemoved;
        if (IsValid(MeshActor) && MeshActor->UnloadWholeClusterPageForNode(UnloadNode, PendingUnloadNodeSet, WholePageRemoved))
        {
            // Retire page membership before destruction callbacks can add new nodes.
            // An already-unloaded/reloaded name must never authorize a later page removal.
            for (const FName RemovedName : WholePageRemoved) PendingUnloadNodeSet.Remove(RemovedName);
            for (const FName RemovedName : WholePageRemoved)
            {
                FinalizeNodeUnload(RemovedName);
            }
            ++CurrentUnloadIndex; ++OperationsThisSlice; ++UnloadsThisSlice; bProgressChanged = true;
            continue;
        }
        ++CurrentUnloadIndex;
        PendingUnloadNodeSet.Remove(UnloadNode);
        ProcessUnloadNode(UnloadNode); ++OperationsThisSlice; ++UnloadsThisSlice; bProgressChanged = true;
    }
    // A fallback starts on a later slice, after the previous native callback has unwound
    // and released its world pin. Never submit a second build from inside that callback.
    if (bRetryMeshLoadPending && HasSliceBudget())
    {
        bRetryMeshLoadPending = false;
        if (!bGroupFailed && IsNodeWithinCurrentRenderRange(CurrentLoadingNode))
            LoadStaticMeshAsync(CurrentLoadingMesh);
        else
        {
            OwnerActor->RequestStreamingRefresh();
            ResetLoadState();
        }
        ++OperationsThisSlice;
    }
    while (CurrentUnavailableRegionIndex >= PendingUnavailableRegions.Num()
        && !bIsLoading && CurrentLoadIndex < PendingLoadNodes.Num() && HasSliceBudget())
    {
        if (IsValid(MeshActor) && IsValid(MeshActor->GetMeshComponent())
            && IsValid(MeshActor->GetMeshComponent()->GetStaticMesh()))
        {
            if (bInstancePreparationInFlight) break;
            if (PreparedInstanceOffset >= PreparedInstances.Num())
            {
                StartInstanceBatchPreparation();
                break;
            }
            const int32 Applied = ApplyInstanceBatch(FMath::Min(256, FMath::Max(1, ChunkSize - OperationsThisSlice)));
            OperationsThisSlice += Applied; bProgressChanged |= Applied > 0;
            if (Applied == 0 || bGroupFailed) break;
            continue;
        }
        const FName TargetNode = PendingLoadNodes[CurrentLoadIndex++]; ++OperationsThisSlice; bProgressChanged = true;
        if (IsValid(MeshActor) && MeshActor->IsNodeLoaded(TargetNode)) continue;
        if (ProcessLoadNode(TargetNode)) break;
    }
    while (!bIsLoading && CurrentLoadWaterIndex < PendingLoadWaterNodes.Num() && HasSliceBudget())
    { ProcessLoadWaterNode(PendingLoadWaterNodes[CurrentLoadWaterIndex++]); ++OperationsThisSlice; bProgressChanged = true; }
    while (CurrentUnloadWaterIndex < PendingUnloadWaterNodes.Num() && HasSliceBudget())
    { ProcessUnloadWaterNode(PendingUnloadWaterNodes[CurrentUnloadWaterIndex++]); ++OperationsThisSlice; bProgressChanged = true; }
    while (CurrentUnloadIndex < PendingUnloadNodes.Num() && HasSliceBudget())
    {
        const FName UnloadNode = PendingUnloadNodes[CurrentUnloadIndex];
        if (!PendingUnloadNodeSet.Contains(UnloadNode)) { ++CurrentUnloadIndex; continue; }
        if (IsValid(MeshActor) && !MeshActor->CanMutateNode(UnloadNode)) break;
        ++CurrentUnloadIndex;
        PendingUnloadNodeSet.Remove(UnloadNode);
        ProcessUnloadNode(UnloadNode); ++OperationsThisSlice; bProgressChanged = true;
    }
    // Native component callbacks may have cancelled us before the progress callback.
    // Do not flush mesh work, advance ownership, or broadcast completion for a dead scene.
    if (bAbortRequested || !IsValid(OwnerActor) || !IsValid(OwnerActor->GetWorld()))
    { AbortAndRelease(); return; }
    if (CurrentUnloadIndex >= PendingUnloadNodes.Num()) PendingUnloadNodeSet.Empty();
    const bool bNodeWorkFinished = CurrentLoadIndex >= PendingLoadNodes.Num()
        && CurrentUnloadIndex >= PendingUnloadNodes.Num() && !bIsLoading;
    if (IsValid(MeshActor)) MeshActor->FlushInstanceRenderUpdates(bNodeWorkFinished);
    if (bProgressChanged) BroadcastProgress();
    // Blueprint progress handlers may cancel this action or tear down the owning scene. Never
    // dereference references or reschedule the action after a user callback invalidates them.
    if (bAbortRequested || !IsValid(OwnerActor) || !IsValid(OwnerActor->GetWorld()))
    { AbortAndRelease(); return; }
    const bool bAllStreamingOpsFinished =
        CurrentUnavailableRegionIndex >= PendingUnavailableRegions.Num()
        && CurrentLoadIndex >= PendingLoadNodes.Num() && CurrentUnloadIndex >= PendingUnloadNodes.Num()
        && CurrentLoadWaterIndex >= PendingLoadWaterNodes.Num() && CurrentUnloadWaterIndex >= PendingUnloadWaterNodes.Num() && !bIsLoading;
    bool bChunkTreesReady = !IsValid(MeshActor) || MeshActor->AreChunkTreesReady();
    if (bAllStreamingOpsFinished && !bChunkTreesReady && IsValid(MeshActor))
    {
        const double NowSeconds = FPlatformTime::Seconds();
        if (TreeWaitStartedAt <= 0.0)
        {
            TreeWaitStartedAt = NowSeconds;
        }
        else if (!bForcedTreeBuild && NowSeconds - TreeWaitStartedAt >= 3.0)
        {
            bForcedTreeBuild = true;
            MeshActor->ForceCompleteChunkTrees();
            bChunkTreesReady = MeshActor->AreChunkTreesReady();
        }
        else if (NowSeconds - TreeWaitStartedAt >= 6.0)
        {
            UE_LOG(LogTemp, Warning,
                TEXT("HISM cluster tree build timed out after 6s for group '%s'; completing stream pass to prevent 96%% startup stall."),
                *GroupName.ToString());
            bChunkTreesReady = true;
        }
    }
    if (bAllStreamingOpsFinished && bChunkTreesReady)
    {
        UWorld* World = OwnerActor->GetWorld();
        if (IsValid(World)) World->GetTimerManager().ClearTimer(ProcessTimerHandle);
        // Progress handlers can cancel. Publish progress before moving water ownership
        // into the completion value, so cancellation can still preserve/destroy every actor.
        Progress.Broadcast(GroupName, 1.0f);
        if (bAbortRequested || !IsValid(OwnerActor) || !IsValid(OwnerActor->GetWorld()))
        { AbortAndRelease(); return; }
        FWorldSceneStreamResult Result;
        Result.GroupName = GroupName;
        Result.bWaterGroup = bWaterGroup;
        Result.bGroupFailed = bGroupFailed;
        Result.bMeshPayloadUnavailable = bMeshPayloadUnavailable;
        Result.FailureStage = FailureStage;
        Result.FailureReason = FailureReason;
        Result.FailedNode = FailedNode;
        Result.FailedMesh = FailedMesh;
        Result.WaterNodeMap = MoveTemp(WaterNodeMap);
        Result.LoadedWaterNodes = MoveTemp(LoadedWaterNodes);
        Result.WaterActorMap = MoveTemp(WaterActorMap);
        Completed.Broadcast(Result);
        ReleaseActionReferences();
        return;
    }
    if (bInstancePreparationInFlight && CurrentUnloadIndex >= PendingUnloadNodes.Num()
        && CurrentUnloadWaterIndex >= PendingUnloadWaterNodes.Num()) return; // Worker callback resumes the action.
    if (bStaticMeshLoadInFlight && bIsLoading
        && CurrentUnloadIndex >= PendingUnloadNodes.Num()
        && CurrentUnloadWaterIndex >= PendingUnloadWaterNodes.Num())
    {
        bWaitingForMeshCallback = true;
        return;
    }
    if (UWorld* World = OwnerActor->GetWorld())
    {
        ProcessTimerHandle = World->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateUObject(this, &UWorldSceneStreamAction::ProcessChunk));
    }
}


void UWorldSceneStreamAction::ProcessLoadWaterNode(const FName Name)
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::ProcessLoadWaterNode")))
    {
        return;
    }

    if (bAbortRequested || LoadedWaterNodes.Contains(Name) || !IsValid(OwnerActor.Get()))
    {
        return;
    }

    const FWaterStreamNodeData* WaterInfo = WaterNodeMap.Find(Name);
    if (!WaterInfo) return;
    if (!IsWaterWithinCurrentRenderRange(*WaterInfo))
    {
        OwnerActor->RequestStreamingRefresh();
        return;
    }

    UWorld* World = OwnerActor->GetWorld();
    if (!World)
    {
        return;
    }

    FActorSpawnParameters Params;
    Params.Owner = OwnerActor.Get();
    Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

    // SpawnActor runs construction scripts and OnActorSpawned delegates synchronously.
    // Those callbacks may cancel this action and free WaterNodeMap/PendingLoadWaterNodes.
    // Keep only value snapshots across that boundary (including Name, passed by value).
    const FTransform WaterTransform = WaterInfo->Transform;
    const TStrongObjectPtr<UWorldSceneStreamAction> ActionPin(this);
    const TWeakObjectPtr<UWorld> WeakWorld(World);
    UClass* WaterSpawnClass = WaterClass ? WaterClass.Get() : AWaterActor::StaticClass();
    AWaterActor* WaterActor = World->SpawnActor<AWaterActor>(WaterSpawnClass, WaterTransform, Params);
    if (bAbortRequested || !IsValid(OwnerActor) || !WeakWorld.IsValid())
    {
        if (IsValid(WaterActor)) WaterActor->Destroy();
        return;
    }
    if (!IsValid(WaterActor) && WaterSpawnClass != AWaterActor::StaticClass())
    {
        UE_LOG(LogTemp, Warning,
            TEXT("Configured water actor class failed for streamed ;WATER node; retrying native AWaterActor. Class=%s Node=%s"),
            *GetNameSafe(WaterSpawnClass), *Name.ToString());
        WaterActor = World->SpawnActor<AWaterActor>(AWaterActor::StaticClass(), WaterTransform, Params);
        if (bAbortRequested || !IsValid(OwnerActor) || !WeakWorld.IsValid())
        {
            if (IsValid(WaterActor)) WaterActor->Destroy();
            return;
        }
    }
    if (IsValid(WaterActor) && !WaterActor->IsActorBeingDestroyed())
    {
        if (bRenderOnly)
        {
            WaterActor->SetActorEnableCollision(false);
        }
        if (bAbortRequested || !IsValid(OwnerActor))
        {
            if (IsValid(WaterActor)) WaterActor->Destroy();
            return;
        }
        // IsValid alone does not reject actors inside their synchronous Destroy path.
        if (!IsValid(WaterActor) || WaterActor->IsActorBeingDestroyed()) return;
        WaterActorMap.Emplace(Name, WaterActor);
        LoadedWaterNodes.Emplace(Name);
    }
}

void UWorldSceneStreamAction::ProcessUnloadWaterNode(const FName Name)
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::ProcessUnloadWaterNode")))
    {
        return;
    }

    // Detach bookkeeping before Destroy: its callbacks may request the same unload
    // recursively, or cancel the action and move the remaining water state to its owner.
    const TWeakObjectPtr<AWaterActor> Water = WaterActorMap.FindRef(Name).Get();
    WaterActorMap.Remove(Name);
    LoadedWaterNodes.Remove(Name);
    if (AWaterActor* LiveWater = Water.Get()) LiveWater->Destroy();
}

bool UWorldSceneStreamAction::ProcessLoadNode(const FName Name)
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::ProcessLoadNode")))
    {
        return false;
    }

    if (bAbortRequested)
    {
        return false;
    }

    if (FModelNodeData *Info = NodeMap.Find(Name))
    {
        if (IsValid(MeshActor) && MeshActor->IsNodeLoaded(Name))
        {
            return false;
        }

        if (Info->MeshName.IsNone() || Info->Transform.ContainsNaN() || !MeshMap.Contains(Info->MeshName))
        {
            NodeMap.Remove(Name);
            return false;
        }

        if (!IsNodeWithinCurrentRenderRange(Name))
        {
            OwnerActor->RequestStreamingRefresh();
            return false;
        }

        CurrentLoadingNode = Name;
        CurrentLoadingMesh = Info->MeshName;
        bIsLoading = true;

        UInstancedStaticMeshComponent* ISMC = IsValid(MeshActor)
            ? MeshActor->GetMeshComponent()
            : nullptr;
        if (IsValid(ISMC) && IsValid(ISMC->GetStaticMesh()))
        {
            AddTransform(Name);
            // No native load was submitted. Keep walking this chunk so one action can add many
            // instances of its already-loaded shared mesh in the same frame.
            return false;
        }

        LoadStaticMeshAsync(CurrentLoadingMesh);
        return true;
    }

    return false;
}

void UWorldSceneStreamAction::RefreshRenderRangeSnapshot()
{
    check(IsInGameThread());
    CurrentRenderObservers.Reset();
    if (!IsValid(OwnerActor)) return;
    if (UWorldSceneStreamingSubsystem* Streamer = UWorldSceneStreamingSubsystem::Get(OwnerActor.Get()))
        Streamer->GetStreamingObserverLocations(CurrentRenderObservers);
    if (CurrentRenderObservers.IsEmpty()) CurrentRenderObservers = ObserverLocations;
    CurrentRenderOwnerTransform = OwnerActor->GetActorTransform();
    CurrentMaxRenderDistanceCm = V3DStreamingPolicy::GetMaxRenderDistanceCm(OwnerActor.Get());
    if (IsValid(MeshActor) && IsValid(MeshActor->GetMeshComponent()) && IsValid(MeshActor->GetMeshComponent()->GetStaticMesh()))
    {
        const FModelMeshData* ActiveMeshData = MeshMap.Find(GroupName);
        if (ActiveMeshData && ActiveMeshData->Data.CullDistanceCm > 0.0f)
        {
            const int32 CullEnd = FMath::RoundToInt(FMath::Min(ActiveMeshData->Data.CullDistanceCm, CurrentMaxRenderDistanceCm));
            const int32 CullStart = FMath::RoundToInt(static_cast<float>(CullEnd) * 0.75f);
            MeshActor->SetInstanceCullDistances(CullStart, CullEnd);
        }
        else
        {
            // Disable HISM cluster-level hardware distance culling (0, 0): streaming residency is
            // governed strictly by MaxRenderDistanceCm and the 1% LOD screen-ratio unload rule.
            MeshActor->SetInstanceCullDistances(0, 0);
        }
    }
}

bool UWorldSceneStreamAction::IsNodeWithinCurrentRenderRange(const FName& Name) const
{
    check(IsInGameThread());
    const FModelNodeData* Node = NodeMap.Find(Name);
    const FModelMeshData* Mesh = Node ? MeshMap.Find(Node->MeshName) : nullptr;
    if (!Mesh || !IsValid(OwnerActor)) return false;
    const FTransform Transform = Node->Transform * CurrentRenderOwnerTransform;
    // The worker admitted this node using the aggregate bounds/radius of its entire cell.
    // Replacing that decision with this node's smaller radius rejects valid peers forever.
    // Only enforce the current hard render cap here; movement/settings invalidate the pass,
    // and the next worker evaluation updates cell residency using the complete group.
    for (const FVector& Observer : CurrentRenderObservers)
        if (V3DStreamingPolicy::BoundsInRenderRange(FVector::ZeroVector, Mesh->Size,
            Transform, Observer, CurrentMaxRenderDistanceCm)) return true;
    return false;
}

bool UWorldSceneStreamAction::IsWaterWithinCurrentRenderRange(const FWaterStreamNodeData& Water) const
{
    check(IsInGameThread());
    if (!IsValid(OwnerActor)) return false;
    const FVector Center = (Water.Transform * CurrentRenderOwnerTransform).GetLocation();
    const double Radius = CurrentMaxRenderDistanceCm
        + Water.StreamRadius * CurrentRenderOwnerTransform.GetScale3D().GetAbs().GetMax();
    for (const FVector& Observer : CurrentRenderObservers)
        if (FVector::DistSquared(Center, Observer) <= FMath::Square(Radius)) return true;
    return false;
}

void UWorldSceneStreamAction::ProcessUnloadNode(const FName Name)
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::ProcessUnloadNode")))
    {
        return;
    }

    if (bAbortRequested || !IsValid(OwnerActor.Get()) || !IsValid(MeshActor.Get()))
    {
        return;
    }

    FModelNodeData *Info = NodeMap.Find(Name);
    if (!Info)
        return;

    const FName MeshName = Info->MeshName;
    if (!MeshActor->RemoveNodeInstance(Name))
    {
        if (bAbortRequested || !IsValid(OwnerActor) || !IsValid(MeshActor)) return;
        FailGroup(TEXT("RemoveInstance"), TEXT("Instance removal was rejected; existing colliders were retained"), Name, MeshName);
        return;
    }
    FinalizeNodeUnload(Name);
}

void UWorldSceneStreamAction::FinalizeNodeUnload(const FName Name)
{
    if (bAbortRequested || !IsValid(OwnerActor) || !IsValid(MeshActor)) return;
    DestroyStreamComponents(Name);
    // Both single and whole-page removals invalidate collision until streaming restores it.
    // Component destruction may cancel the plan, so look up its node only after that callback.
    if (bRenderOnly || bAbortRequested || !IsValid(OwnerActor) || !IsValid(MeshActor)) return;
    const FModelNodeData* Node = NodeMap.Find(Name);
    if (!Node) return;
    if (const FModelMeshData* Mesh = MeshMap.Find(Node->MeshName))
    {
        const bool bHasBlockingCollision = Mesh->Data.bComplexCollision || Mesh->Data.bSimpleCollision || !Mesh->Data.Colliders.IsEmpty();
        if (!bHasBlockingCollision) return;
        const FTransform WorldTransform = Node->Transform * OwnerActor->GetActorTransform();
        const FVector LocalHalfExtent = (Mesh->Size * 0.5f).GetAbs();
        const FBox WorldBounds = FBox(-LocalHalfExtent, LocalHalfExtent).TransformBy(WorldTransform);
        if (WorldBounds.GetSize().GetMax() < 200.0) return;
        if (UWorld* World = OwnerActor->GetWorld())
        {
            if (UStreamingMovementGateSubsystem* Gate = World->GetSubsystem<UStreamingMovementGateSubsystem>())
            {
                Gate->SetModelRegionAvailable(MeshActor.Get(), Name,
                    WorldBounds.ExpandBy(50.0), false);
            }
        }
    }
}

void UWorldSceneStreamAction::SetStaticMesh(UStaticMesh *StaticMesh)
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::SetStaticMesh")))
    {
        return;
    }

    const TStrongObjectPtr<UWorldSceneStreamAction> ActionPin(this);
    bStaticMeshLoadInFlight = false;
    ON_SCOPE_EXIT
    {
        // Drop the strong world pin only after all callback-side component work is complete.
        if (IsValid(GeneratedMeshWorldContext))
        {
            GeneratedMeshWorldContext->ReleaseWorldPin();
        }
        if (bWaitingForMeshCallback)
        {
            bWaitingForMeshCallback = false;
            if (!bAbortRequested && IsValid(OwnerActor))
                if (UWorld* World = OwnerActor->GetWorld())
                    ProcessTimerHandle = World->GetTimerManager().SetTimerForNextTick(
                        FTimerDelegate::CreateUObject(this, &UWorldSceneStreamAction::ProcessChunk));
        }
    };
    if (bAbortRequested || !IsValid(OwnerActor) || !IsValid(MeshActor))
    {
        AbortAndRelease(StaticMesh);
        return;
    }
    // Async builds may finish after the camera or setting changed. A stale/cancelled request
    // must not consume a payload-failure attempt or restart an obsolete mesh build.
    RefreshRenderRangeSnapshot();
    if (bGroupFailed || !IsNodeWithinCurrentRenderRange(CurrentLoadingNode))
    {
        OwnerActor->RequestStreamingRefresh();
        ResetLoadState();
        return;
    }
    if (!IsValid(StaticMesh))
    {
        const bool bCanRecover = IsValid(Asset) && MeshLoadRecovery.IsInitialized()
            && !FSafeFileIO::IsShuttingDown() && !FV3DRuntimeSafety::IsCircuitOpen()
            && (!IsValid(GeneratedMeshWorldContext) || !GeneratedMeshWorldContext->IsBuildCancelled());
        if (bCanRecover && MeshLoadRecovery.AdvanceAfterFailure())
        {
            bRetryMeshLoadPending = true;
            UE_LOG(LogTemp, Warning,
                TEXT("Mesh load failed; retrying one authored LOD. Group=%s Node=%s Mesh=%s Index=%d"),
                *GroupName.ToString(), *CurrentLoadingNode.ToString(), *CurrentLoadingMesh.ToString(),
                MeshLoadRecovery.GetMeshIndex(0));
            return;
        }
        // The payload/finalizer already logged the detailed reason. Do not count it twice in
        // source quarantine; report only the exhausted pass to the scene's bounded recovery.
        FailGroup(TEXT("MeshLoad"), TEXT("No usable mesh after the available LOD requests; see V3DStreaming Stage/Reason"),
            NAME_None, NAME_None, bCanRecover);
        ResetLoadState();
        return;
    }
    if (MeshLoadRecovery.IsFallback())
        UE_LOG(LogTemp, Warning, TEXT("Recovered streamed mesh using one LOD. Group=%s Mesh=%s Index=%d"),
            *GroupName.ToString(), *CurrentLoadingMesh.ToString(), MeshLoadRecovery.GetMeshIndex(0));

    // Every instance in this group receives the same mesh object created from its streamed bundle.
    UInstancedStaticMeshComponent* ISMC = MeshActor->AssignStaticMesh(StaticMesh);
    if (bAbortRequested || !IsValid(OwnerActor) || !IsValid(MeshActor)) return;
    const FModelMeshData* ModelMeshData = MeshMap.Find(CurrentLoadingMesh);
    if (IsValid(ISMC))
    {
        ISMC->SetRenderCustomDepth(true);
        ISMC->SetCustomDepthStencilValue(1);
        if (ModelMeshData && ModelMeshData->Data.CullDistanceCm > 0.0f)
        {
            const int32 CullEnd = FMath::RoundToInt(FMath::Min(ModelMeshData->Data.CullDistanceCm, CurrentMaxRenderDistanceCm));
            const int32 CullStart = FMath::RoundToInt(static_cast<float>(CullEnd) * 0.75f);
            MeshActor->SetInstanceCullDistances(CullStart, CullEnd);
        }
        else
        {
            // Disable HISM cluster-level hardware distance culling (0, 0): streaming residency is
            // governed strictly by MaxRenderDistanceCm and the 1% LOD screen-ratio unload rule.
            MeshActor->SetInstanceCullDistances(0, 0);
        }
    }

    ConfigureGeneratedMeshCollision(
        ISMC,
        ModelMeshData ? &ModelMeshData->Data : nullptr,
        bRenderOnly);
    if (bAbortRequested || !IsValid(OwnerActor) || !IsValid(MeshActor)) return;

    if (IsValid(ISMC))
    {
        // AddInstance creates the per-instance body. Avoid a second explicit physics-state rebuild;
        // it can overlap Chaos scene insertion while the generated mesh is being finalized.
        AddTransform(CurrentLoadingNode);
        if (!bAbortRequested && IsValid(MeshActor)) MeshActor->FlushInstanceRenderUpdates();
    }
    else
    {
        FailGroup(TEXT("AssignMesh"), TEXT("Shared mesh assignment was rejected"));
        ResetLoadState();
    }
}

FORCEINLINE float CalculateLODScreenSize(int32 i, int32 N, bool bLastIsImpostor = false)
{
    if (N <= 1 || i <= 0) return 1.0f;
    if (N == 2)
    {
        return bLastIsImpostor ? 0.06f : 0.25f;
    }
    if (N == 3)
    {
        if (i == 1) return 0.45f;
        return bLastIsImpostor ? 0.06f : 0.16f;
    }
    // 4-LOD path: LOD0 (1.0) -> LOD1 (0.50) -> LOD2 (0.22) -> LOD3 / Impostor (0.10 / 0.06).
    if (i == 1) return 0.50f;
    if (i == 2) return 0.22f;
    return bLastIsImpostor ? 0.06f : 0.10f;
}

void UWorldSceneStreamAction::LoadStaticMeshAsync(const FName MeshName)
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::LoadStaticMeshAsync")))
    {
        return;
    }

    if (bAbortRequested || !IsValid(Asset))
    {
        AbortAndRelease();
        return;
    }

    UWorldBakedModelAsset* MeshSourceAsset = Asset.Get();
    if (!IsValid(MeshSourceAsset))
    {
        FailGroup(TEXT("MeshSource"), TEXT("Baked mesh source is no longer valid"));
        ResetLoadState();
        return;
    }

    FModelMeshData* Mesh = MeshMap.Find(MeshName);
    if (!Mesh)
    {
        FailGroup(TEXT("MeshMetadata"), TEXT("Requested mesh metadata is absent"));
        ResetLoadState();
        return;
    }

    const int32 RuntimeMeshCount = MeshSourceAsset->GetNumMeshes();
    TArray<int32> LocalIndices;
    LocalIndices.Reserve(4);

    const auto AddValidLOD = [this, &LocalIndices, RuntimeMeshCount, MeshName](
        const int32 MeshIndex,
        const TCHAR* LODLabel)
    {
        if (MeshIndex == INDEX_NONE)
        {
            return;
        }
        if (MeshIndex < 0 || MeshIndex >= RuntimeMeshCount)
        {
            UE_LOG(LogTemp, Warning,
                TEXT("Ignoring invalid runtime mesh index. Mesh=%s Node=%s LOD=%s Index=%d MeshCount=%d"),
                *MeshName.ToString(),
                *CurrentLoadingNode.ToString(),
                LODLabel,
                MeshIndex,
                RuntimeMeshCount);
            return;
        }
        LocalIndices.AddUnique(MeshIndex);
    };

    if (!MeshLoadRecovery.IsInitialized())
    {
        AddValidLOD(Mesh->LOD0, TEXT("LOD0"));
        AddValidLOD(Mesh->LOD1, TEXT("LOD1"));
        AddValidLOD(Mesh->LOD2, TEXT("LOD2"));
        AddValidLOD(Mesh->LOD3, TEXT("LOD3"));

        const bool bMultiLOD = CVarEnableRuntimeMultiLOD.GetValueOnGameThread() != 0;
        const int32 MaxLODs = bMultiLOD
            ? FMath::Clamp(CVarMaxRuntimeLODs.GetValueOnGameThread(), 1, 4)
            : 1;
        if (LocalIndices.Num() > MaxLODs)
        {
            // Keep highest-detail LOD0 and the coarsest authored LOD (impostor if present),
            // dropping redundant middle LODs to cut build CPU, VRAM upload, and transition stutter.
            TArray<int32, TInlineAllocator<4>> CompactIndices;
            CompactIndices.Add(LocalIndices[0]);
            if (MaxLODs == 2)
            {
                CompactIndices.Add(LocalIndices.Last());
            }
            else if (MaxLODs == 3)
            {
                CompactIndices.Add(LocalIndices[LocalIndices.Num() / 2]);
                CompactIndices.Add(LocalIndices.Last());
            }
            else
            {
                for (int32 Idx = 1; Idx < MaxLODs && Idx < LocalIndices.Num(); ++Idx)
                {
                    CompactIndices.Add(LocalIndices[Idx]);
                }
            }
            LocalIndices.Reset();
            LocalIndices.Append(CompactIndices.GetData(), CompactIndices.Num());
        }

        MeshLoadRecovery.Begin(LocalIndices.GetData(), LocalIndices.Num(), bMultiLOD && MaxLODs > 1);
    }
    LocalIndices.Reset();
    for (int32 Index = 0; Index < MeshLoadRecovery.GetRequestCount(); ++Index)
        LocalIndices.Add(MeshLoadRecovery.GetMeshIndex(Index));

    const int32 Count = LocalIndices.Num();
    if (Count <= 0)
    {
        UE_LOG(LogTemp, Warning,
            TEXT("Runtime mesh request skipped because no valid mesh index remains. Mesh=%s Node=%s MeshCount=%d"),
            *MeshName.ToString(),
            *CurrentLoadingNode.ToString(),
            RuntimeMeshCount);
        FailGroup(TEXT("MeshIndices"), TEXT("No valid runtime mesh index remains"),
            NAME_None, NAME_None, true);
        ResetLoadState();
        return;
    }

    const bool bLastIsImpostor = Count > 1
        && V3DImpostor::IsImpostorMeshName(MeshSourceAsset->GetMeshName(LocalIndices.Last()));
    TMap<int32, float> LODScreenSize;
    for (int32 Index = 0; Index < Count; ++Index)
    {
        LODScreenSize.Add(Index, CalculateLODScreenSize(Index, Count, bLastIsImpostor));
    }

    const bool bHasCustomColliders = Mesh->Data.Colliders.ContainsByPredicate([](const FModelCollider& C) { return C.Collider != EColliderType::None; });
    const bool bBuildComplexCollision = !bRenderOnly && Mesh->Data.bComplexCollision;
    // When explicit Colliders are authored on the mesh, let those shape components own simple collision
    // instead of also generating an overlapping bounding-box FKBoxElem on the StaticMesh.
    const bool bBuildSimpleCollision = !bRenderOnly && Mesh->Data.bSimpleCollision && !bHasCustomColliders;
    const bool bNeedsCollision = bBuildComplexCollision || bBuildSimpleCollision;

    if (bNeedsCollision && !IsValid(GeneratedMeshWorldContext))
    {
        UWorld* RuntimeWorld = IsValid(OwnerActor.Get()) ? OwnerActor->GetWorld() : nullptr;
        if (IsValid(RuntimeWorld) && RuntimeWorld->IsGameWorld())
        {
            UWorldGeneratedStaticMeshContext* MeshWorldContext =
                NewObject<UWorldGeneratedStaticMeshContext>(GetTransientPackage(), NAME_None, RF_Transient);
            if (IsValid(MeshWorldContext))
            {
                MeshWorldContext->Initialize(RuntimeWorld);
                GeneratedMeshWorldContext = MeshWorldContext;
            }
        }
    }

    UWorld* CollisionWorld = IsValid(GeneratedMeshWorldContext)
        ? GeneratedMeshWorldContext->GetWorld()
        : nullptr;
    if (bNeedsCollision && (!IsValid(CollisionWorld) || !CollisionWorld->IsGameWorld()))
    {
        UE_LOG(LogTemp, Error,
            TEXT("Runtime mesh collision build rejected because no active game-world outer is available. Mesh=%s Node=%s"),
            *MeshName.ToString(),
            *CurrentLoadingNode.ToString());
        FailGroup(TEXT("CollisionWorld"), TEXT("No active game-world outer for collision build"));
        ResetLoadState();
        return;
    }

    FglTFRuntimeStaticMeshConfig Config = StaticMeshConfig;
    // Visual-only world geometry is immutable and safe to share across every placement using the
    // same baked facade. Using the facade as Outer explicitly opts into the weak completed-mesh
    // cache + in-flight request coalescing. Collision meshes keep a world-scoped outer.
    Config.Outer = !bNeedsCollision
        ? static_cast<UObject*>(MeshSourceAsset)
        : static_cast<UObject*>(GeneratedMeshWorldContext.Get());
    Config.bBuildComplexCollision = bBuildComplexCollision;
    Config.bBuildSimpleCollision = bBuildSimpleCollision;
    // Avoid CPU copies and nav data for visual-only groups. Complex collision needs CPU vertex
    // access while it is built; simple collision does not require retaining the render vertices.
    Config.bBuildNavCollision = !bRenderOnly && bNeedsCollision && Config.bBuildNavCollision;
    const bool bIsRailMesh = USimulatorNodeTokenLibrary::HasEffectiveToken(CurrentLoadingNode.ToString(), FName(TEXT("RAIL")));
    Config.bAllowCPUAccess = (!bRenderOnly && bBuildComplexCollision) || bIsRailMesh;
    Config.bGenerateStaticMeshDescription = false;
    Config.CollisionComplexity = bBuildComplexCollision
        ? ECollisionTraceFlag::CTF_UseComplexAsSimple
        : ECollisionTraceFlag::CTF_UseDefault;
    Config.LODScreenSize = LODScreenSize;
    // Deterministically stagger LOD screen-size thresholds by +/-7% per mesh name so distinct
    // assets transition LODs across consecutive frames instead of bursting simultaneously.
    const uint32 MeshHash = GetTypeHash(MeshName);
    const float MeshStaggerAlpha = static_cast<float>(MeshHash & 0xFFu) / 255.0f;
    Config.LODScreenSizeMultiplier = FMath::Lerp(0.93f, 1.07f, MeshStaggerAlpha);

    const TArray<int32> RequestedIndices = LocalIndices;
    const FglTFRuntimeStaticMeshConfig RequestedConfig = Config;
    const bool bRequestedCollision =
        RequestedConfig.bBuildComplexCollision || RequestedConfig.bBuildSimpleCollision;
    if (bRequestedCollision && (!IsValid(GeneratedMeshWorldContext)
        || !GeneratedMeshWorldContext->PinWorldForBuild()))
    {
        FailGroup(TEXT("WorldPin"), TEXT("Collision world pin was rejected or cancelled"));
        ResetLoadState();
        return;
    }
    bStaticMeshLoadInFlight = true;
    FglTFRuntimeStaticMeshAsync Callback;
    Callback.BindDynamic(this, &UWorldSceneStreamAction::SetStaticMesh);
    if (RequestedIndices.Num() == 1)
        MeshSourceAsset->LoadStaticMeshAsync(RequestedIndices[0], Callback, RequestedConfig);
    else
        MeshSourceAsset->LoadStaticMeshLODsAsync(RequestedIndices, Callback, RequestedConfig);
}

void UWorldSceneStreamAction::AddTransform(const FName Name)
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::AddTransform")))
    {
        return;
    }

    if (bAbortRequested || !IsValid(OwnerActor.Get()) || !IsValid(MeshActor.Get()))
    {
        ResetLoadState();
        return;
    }

    if (!IsNodeWithinCurrentRenderRange(Name))
    {
        OwnerActor->RequestStreamingRefresh();
        ResetLoadState();
        return;
    }

    if (FModelNodeData *NodeInfo = NodeMap.Find(Name))
    {
        const FModelNodeData Node = *NodeInfo;
        const bool bAdded = !Node.Transform.ContainsNaN() && !Node.MeshName.IsNone()
            && MeshActor->AddNodeInstance(Name, Node.Transform);
        if (bAbortRequested || !IsValid(OwnerActor) || !IsValid(MeshActor)) return;
        if (!bAdded)
        {
            FailGroup(TEXT("AddInstance"), TEXT("Instance transform, mesh, or node placement was rejected"), Name, Node.MeshName);
            ResetLoadState();
            return;
        }
        if (const FModelMeshData *MeshData = MeshMap.Find(Node.MeshName))
        {
            SpawnStreamComponents(Name, Node, MeshData->Data);
        }
        if (bAbortRequested || !IsValid(OwnerActor) || !IsValid(MeshActor)) return;

        if (UWorld* World = OwnerActor->GetWorld())
        {
            if (UStreamingMovementGateSubsystem* Gate = World->GetSubsystem<UStreamingMovementGateSubsystem>())
                Gate->SetModelRegionAvailable(MeshActor.Get(), Name, FBox(ForceInit), true);
        }
    }
    ResetLoadState();
}

void UWorldSceneStreamAction::SpawnStreamComponents(const FName NodeName, const FModelNodeData &NodeInfo, const FMeshData &Data)
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::SpawnStreamComponents")))
    {
        return;
    }

    if (bAbortRequested || !IsValid(OwnerActor) || !IsValid(MeshActor) || MeshActor->HasDynamicComponents(NodeName))
    {
        return;
    }

    if (!IsValid(MeshActor->GetWorld())) return;
    // Registration can invoke overlap/lifecycle callbacks that cancel the action. Copy
    // only the attachment payload that survives those callbacks; never iterate mesh-map
    // storage while user code can clear it. Models with no attachments allocate nothing.
    const FTransform NodeTransform = NodeInfo.Transform;
    const TArray<FModelCollider> Colliders = !bRenderOnly && Data.bSimpleCollision
        ? Data.Colliders : TArray<FModelCollider>();
    const TArray<FLightData> Lights = Data.Lights;
    if (Colliders.IsEmpty() && Lights.IsEmpty()) return;
    const TWeakObjectPtr<AInstancedMeshActor> ComponentOwner = MeshActor.Get();
    const auto IsCurrent = [&]()
    {
        return !bAbortRequested && IsValid(OwnerActor) && ComponentOwner.IsValid()
            && MeshActor.Get() == ComponentOwner.Get() && !ComponentOwner->IsActorBeingDestroyed();
    };
    FComponentGroup Group;
    TArray<TStrongObjectPtr<UActorComponent>, TInlineAllocator<8>> ComponentPins;
    ComponentPins.Reserve(Colliders.Num() + Lights.Num());
    bool bStoredComponents = false;
    ON_SCOPE_EXIT
    {
        // Partially registered components must not outlive a cancelled stream pass.
        // Pins keep each component valid even if a callback explicitly requests GC.
        if (!bStoredComponents)
            for (const TStrongObjectPtr<UActorComponent>& Pin : ComponentPins)
                if (IsValid(Pin.Get()))
                {
                    if (AInstancedMeshActor* Owner = ComponentOwner.Get()) Owner->RemoveInstanceComponent(Pin.Get());
                    Pin->DestroyComponent();
                }
    };

    if (!Colliders.IsEmpty())
    {
        for (const FModelCollider &ColliderData : Colliders)
        {
            if (ColliderData.Collider == EColliderType::None)
            {
                continue;
            }

            UShapeComponent *NewShape = nullptr;
            FTransform ComponentLocalTransform = NodeTransform;
            // Collider centers in model JSON are expressed in the mesh node's local space.
            // Apply the offset through the node transform so rotation/scale remain consistent.
            ComponentLocalTransform.SetLocation(NodeTransform.TransformPosition(ColliderData.Center));
            // Chaos capsule/sphere/box shapes require non-negative scale; mirrored nodes are symmetric around their local center.
            const FVector AbsScale = ComponentLocalTransform.GetScale3D().GetAbs();
            ComponentLocalTransform.SetScale3D(FVector(
                FMath::Max(AbsScale.X, KINDA_SMALL_NUMBER),
                FMath::Max(AbsScale.Y, KINDA_SMALL_NUMBER),
                FMath::Max(AbsScale.Z, KINDA_SMALL_NUMBER)));

            if (ColliderData.Collider == EColliderType::Box)
            {
                UBoxComponent *BoxComp = NewObject<UBoxComponent>(MeshActor);
                if (BoxComp)
                {
                    const FVector SafeExtent(
                        FMath::Max(1.0, FMath::Abs(ColliderData.Size.X)),
                        FMath::Max(1.0, FMath::Abs(ColliderData.Size.Y)),
                        FMath::Max(1.0, FMath::Abs(ColliderData.Size.Z)));
                    BoxComp->InitBoxExtent(SafeExtent);
                    NewShape = BoxComp;
                }
            }
            else if (ColliderData.Collider == EColliderType::Sphere)
            {
                USphereComponent *SphereComp = NewObject<USphereComponent>(MeshActor);
                if (SphereComp)
                {
                    const float SafeRadius = FMath::Max(1.0f, static_cast<float>(FMath::Abs(ColliderData.Size.X)));
                    SphereComp->InitSphereRadius(SafeRadius);
                    NewShape = SphereComp;
                }
            }
            else if (ColliderData.Collider == EColliderType::Capsule)
            {
                UCapsuleComponent *CapsuleComp = NewObject<UCapsuleComponent>(MeshActor);
                if (CapsuleComp)
                {
                    const float SafeRadius = FMath::Max(1.0f, static_cast<float>(FMath::Abs(ColliderData.Size.X)));
                    const float RawHalfHeight = static_cast<float>(FMath::Max(FMath::Abs(ColliderData.Size.Z), FMath::Abs(ColliderData.Size.Y)));
                    const float SafeHalfHeight = FMath::Max(SafeRadius, RawHalfHeight);
                    CapsuleComp->InitCapsuleSize(SafeRadius, SafeHalfHeight);
                    NewShape = CapsuleComp;
                }
            }

            if (NewShape)
            {
                ComponentPins.Emplace(NewShape);
                MeshActor->AddInstanceComponent(NewShape);
                NewShape->SetMobility(EComponentMobility::Movable);
                NewShape->SetupAttachment(MeshActor->GetRootComponent());
                NewShape->SetRelativeTransform(ComponentLocalTransform);
                NewShape->SetCollisionProfileName(TEXT("BlockAll"));
                NewShape->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
                NewShape->SetCollisionObjectType(ECC_WorldStatic);
                NewShape->SetCollisionResponseToAllChannels(ECR_Block);
                NewShape->SetCanEverAffectNavigation(false);
                if (UWorldSurfaceSubsystem* Surfaces = UWorldSurfaceSubsystem::Get(OwnerActor.Get()))
                    if (UPhysicalMaterial* Physical = Surfaces->GetSimplePhysicalMaterial(MeshActor->GetMeshComponent()))
                        NewShape->SetPhysMaterialOverride(Physical);
                NewShape->RegisterComponent();
                if (!IsCurrent() || !IsValid(NewShape)) return;
                NewShape->UpdateBounds();
                Group.Colliders.Add(NewShape);
            }
        }
    }

    for (const FLightData &LightData : Lights)
    {
        if (LightData.Location.ContainsNaN() || LightData.Rotation.ContainsNaN()) continue;
        const FVector LightLocalLocation = NodeTransform.TransformPosition(LightData.Location);
        const FRotator LightLocalRotation = (NodeTransform.GetRotation() * LightData.Rotation.Quaternion()).Rotator();
        ULocalLightComponent* SpawnedLight = nullptr;
        if (LightData.Type == ELightType::Spot)
        {
            USpotLightComponent* SpotLight = NewObject<USpotLightComponent>(MeshActor);
            if (SpotLight)
            {
                SpotLight->SetSourceRadius(LightData.SourceRadius);
                SpotLight->SetSoftSourceRadius(LightData.SoftSourceRadius);
                SpotLight->SetSourceLength(LightData.Length);
                SpotLight->SetInnerConeAngle(FMath::Clamp(LightData.InnerConeAngle, 0.0f, 80.0f));
                SpotLight->SetOuterConeAngle(FMath::Clamp(FMath::Max(LightData.InnerConeAngle, LightData.OuterConeAngle), 1.0f, 80.0f));
                SpotLight->bCastVolumetricShadow = false;
                SpotLight->bAffectTranslucentLighting = false;
                SpotLight->MaxDrawDistance = FMath::Max(18000.0f, LightData.AttenuationRadius * 4.0f);
                SpotLight->MaxDistanceFadeRange = 3000.0f;
                SpawnedLight = SpotLight;
            }
        }
        else if (LightData.Type == ELightType::Rect)
        {
            URectLightComponent* RectLight = NewObject<URectLightComponent>(MeshActor);
            if (RectLight)
            {
                RectLight->SetSourceWidth(FMath::Max(1.0f, LightData.SourceWidth));
                RectLight->SetSourceHeight(FMath::Max(1.0f, LightData.SourceHeight));
                RectLight->SetBarnDoorAngle(FMath::Clamp(LightData.BarnDoorAngle, 0.0f, 88.0f));
                RectLight->SetBarnDoorLength(FMath::Max(0.0f, LightData.BarnDoorLength));
                RectLight->bCastVolumetricShadow = false;
                RectLight->bAffectTranslucentLighting = false;
                RectLight->MaxDrawDistance = FMath::Max(18000.0f, LightData.AttenuationRadius * 4.0f);
                RectLight->MaxDistanceFadeRange = 3000.0f;
                SpawnedLight = RectLight;
            }
        }
        else
        {
            UDynamicPointLightComponent* PointLight = NewObject<UDynamicPointLightComponent>(MeshActor);
            if (PointLight)
            {
                PointLight->SetSourceRadius(LightData.SourceRadius);
                PointLight->SetSoftSourceRadius(LightData.SoftSourceRadius);
                PointLight->SetSourceLength(LightData.Length);
                PointLight->SetLightDecal(DecalLight);
                SpawnedLight = PointLight;
            }
        }
        if (SpawnedLight)
        {
            ComponentPins.Emplace(SpawnedLight);
            MeshActor->AddInstanceComponent(SpawnedLight);
            SpawnedLight->AttachToComponent(MeshActor->GetRootComponent(), FAttachmentTransformRules::KeepRelativeTransform);
            SpawnedLight->SetRelativeLocation(LightLocalLocation);
            SpawnedLight->SetRelativeRotation(LightLocalRotation);
            SpawnedLight->SetLightColor(LightData.Color);
            SpawnedLight->SetAttenuationRadius(LightData.AttenuationRadius);
            SpawnedLight->SetIntensityUnits(LightData.Unit);
            SpawnedLight->SetIntensity(LightData.Intensity);
            SpawnedLight->RegisterComponent();
            if (!IsCurrent() || !IsValid(SpawnedLight)) return;
            Group.Lights.Add(SpawnedLight);
        }
    }

    if (Group.Colliders.Num() > 0 || Group.Lights.Num() > 0)
    {
        if (!IsCurrent()) return;
        MeshActor->StoreDynamicComponents(NodeName, MoveTemp(Group));
        bStoredComponents = true;
    }
}

void UWorldSceneStreamAction::DestroyStreamComponents(const FName NodeName)
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::DestroyStreamComponents")))
    {
        return;
    }

    if (IsValid(MeshActor))
    {
        MeshActor->DestroyDynamicComponents(NodeName);
    }
}

void UWorldSceneStreamAction::FailGroup(const TCHAR* Stage, const FString& Reason, const FName Node,
    const FName Mesh, const bool bPayloadUnavailable)
{
    check(IsInGameThread());
    if (!bGroupFailed)
    {
        bMeshPayloadUnavailable = bPayloadUnavailable;
        FailureStage = Stage;
        FailureReason = Reason.Left(2048);
        FailedNode = Node.IsNone() ? CurrentLoadingNode : Node;
        FailedMesh = Mesh.IsNone() ? CurrentLoadingMesh : Mesh;
    }
    bGroupFailed = true;
    if (PreparationCancellation.IsValid()) PreparationCancellation->Increment();
    ++PreparationSerial;
    bInstancePreparationInFlight = false;
    PreparedInstances.Reset(); PreparedInstanceOffset = 0;
    CurrentLoadIndex = PendingLoadNodes.Num();
    NodeMap.Empty();
    // An unload failure may happen while a mesh load is outstanding. Its native callback still
    // owns the action/world pins; FailGroup must not reset bStaticMeshLoadInFlight here.
}

void UWorldSceneStreamAction::ResetLoadState()
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::ResetLoadState")))
    {
        return;
    }

    bIsLoading = false;
    bStaticMeshLoadInFlight = false;
    bRetryMeshLoadPending = false;
    MeshLoadRecovery.Reset();
    CurrentLoadingNode = NAME_None;
    CurrentLoadingMesh = NAME_None;
    BroadcastProgress();
}

void UWorldSceneStreamAction::BroadcastProgress()
{
    if (!EnsureStreamActionGameThread(TEXT("UWorldSceneStreamAction::BroadcastProgress")))
    {
        return;
    }

    if (TotalOperationCount <= 0)
    {
        Progress.Broadcast(GroupName, 1.0f);
        return;
    }

    const int32 CompletedLoadNodes = FMath::Max(0, CurrentLoadIndex - (bIsLoading ? 1 : 0));
    const int32 CompletedOperations = FMath::Clamp(
        TotalSkippedOperationCount +
        CurrentUnloadIndex +
        CompletedLoadNodes +
        CurrentUnloadWaterIndex +
        CurrentLoadWaterIndex,
        0,
        TotalOperationCount);
    Progress.Broadcast(GroupName, FMath::Clamp(
        static_cast<float>(CompletedOperations) / static_cast<float>(TotalOperationCount),
        0.0f,
        1.0f));
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DSceneActionLifetimeTest,
    "V3DSimulator.Streaming.Memory.SceneActionLifetime",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FV3DSceneActionLifetimeTest::RunTest(const FString&)
{
    TStrongObjectPtr<UWorldSceneStreamAction> Action(NewObject<UWorldSceneStreamAction>());
    Action->AddToRoot();
    Action->bPreparationInFlight = true;
    Action->PreparationCancellation = MakeShared<FThreadSafeCounter, ESPMode::ThreadSafe>();
    const auto PlanningCancellation = Action->PreparationCancellation;
    Action->PreparationSerial = 1;
    FWorldSceneStreamPlan Plan;
    Action->ApplyPreparedPlan(MoveTemp(Plan), 1);
    TestFalse(TEXT("Planning completion after owner loss releases its root"), Action->IsRooted());
    TestFalse(TEXT("Invalid current plan no longer occupies a planning slot"), Action->bPreparationInFlight);
    TestTrue(TEXT("A lost owner cancels the detached planning token"), PlanningCancellation->GetValue() != 0);

    TStrongObjectPtr<UWorldSceneStreamAction> InFlight(NewObject<UWorldSceneStreamAction>());
    InFlight->AddToRoot();
    InFlight->bActivated = true;
    InFlight->bStaticMeshLoadInFlight = true;
    InFlight->GeneratedMeshWorldContext = NewObject<UWorldGeneratedStaticMeshContext>();
    InFlight->GeneratedMeshWorldContext->Initialize(nullptr);
    const auto Cancellation = InFlight->GeneratedMeshWorldContext->GetBuildCancellationToken();
    InFlight->NodeMap.Add(TEXT("DeferredNode"), FModelNodeData());
    InFlight->PendingLoadNodes.Add(TEXT("DeferredNode"));
    InFlight->Activate();
    TestTrue(TEXT("Duplicate activation preserves native build lifetime"), InFlight->bStaticMeshLoadInFlight);
    InFlight->CancelAndRelease();
    TestTrue(TEXT("Cancellation waits for the native callback"), InFlight->IsRooted());
    TestTrue(TEXT("Queued/read work observes detached cancellation"), Cancellation.IsValid() && Cancellation->GetValue() != 0);
    TestTrue(TEXT("Cancelled native wait releases scene rows immediately"), InFlight->NodeMap.IsEmpty() && InFlight->PendingLoadNodes.IsEmpty());
    TestFalse(TEXT("A cancelled context cannot start a later build"), InFlight->GeneratedMeshWorldContext->PinWorldForBuild());
    InFlight->Activate();
    TestTrue(TEXT("A cancelled action cannot be revived"), InFlight->bAbortRequested);
    InFlight->SetStaticMesh(nullptr);
    TestFalse(TEXT("Terminal callback releases the cancelled action"), InFlight->IsRooted());

    const auto Values = UWorld::InitializationValues().AllowAudioPlayback(false)
        .CreatePhysicsScene(false).CreateNavigation(false).CreateAISystem(false).ShouldSimulatePhysics(false);
    UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, NAME_None,
        nullptr, true, ERHIFeatureLevel::Num, &Values);
    if (!TestNotNull(TEXT("Water lifetime world"), World)) return false;
    ON_SCOPE_EXIT { World->DestroyWorld(false); };
    AStaticActor* Scene = World->SpawnActor<AStaticActor>();
    AWaterActor* Water = World->SpawnActor<AWaterActor>();
    if (!TestNotNull(TEXT("Scene"), Scene) || !TestNotNull(TEXT("Water"), Water)) return false;
    TStrongObjectPtr<UWorldSceneStreamAction> WaterAction(NewObject<UWorldSceneStreamAction>());
    WaterAction->OwnerActor = Scene;
    WaterAction->bWaterGroup = true;
    WaterAction->TotalOperationCount = 1;
    WaterAction->WaterNodeMap.Add(TEXT("Water"), FWaterStreamNodeData());
    WaterAction->LoadedWaterNodes.Add(TEXT("Water"));
    WaterAction->WaterActorMap.Add(TEXT("Water"), Water);
    Scene->ActiveStreamActions.Add(NAME_None, WaterAction.Get());
    WaterAction->CancelAndRelease();
    TestTrue(TEXT("Retry preserves partial water residency"),
        Scene->GetLoadedWaterNodesRef().Contains(TEXT("Water"))
        && Scene->GetWaterActorMapRef().FindRef(TEXT("Water")).Get() == Water);
    Scene->ReleaseRuntimeResourcesForWorldExit();
    TestTrue(TEXT("World exit destroys water retained by a cancelled pass"), Water->IsActorBeingDestroyed());
    return true;
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DSceneCellAdmissionTest,
    "V3DSimulator.Streaming.Regression.CellAdmission",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FV3DSceneCellAdmissionTest::RunTest(const FString&)
{
    FWorldSceneStreamPlan Plan;
    FModelMeshData Mesh;
    Mesh.LOD0 = 0;
    Mesh.Size = FVector(100.0);
    Mesh.Extent = Mesh.Size * 0.5;
    Plan.MeshMap.Add(TEXT("Mesh"), Mesh);
    FModelNodeData Anchor;
    Anchor.MeshName = TEXT("Mesh");
    Anchor.Transform.SetLocation(FVector(100, 100, 100));
    Anchor.bAlwaysLoaded = true;
    Plan.NodeMap.Add(TEXT("Anchor"), Anchor);
    FModelNodeData Peer = Anchor;
    Peer.bAlwaysLoaded = false;
    Peer.Transform.SetLocation(FVector(1000, 100, 100));
    Plan.NodeMap.Add(TEXT("Peer"), Peer);
    TArray<FVector> Observers;
    Observers.Add(FVector(300000, 100, 100));
    BuildNativeStreamPlan(Plan, TSet<FName>(), FTransform::Identity, Observers,
        19.0f, 819200.0, 1.1f, true, nullptr);
    TestTrue(TEXT("Worker admits the ordinary peer of a selected cell"),
        Plan.PendingLoadNodes.Contains(TEXT("Peer")));
    const FBox PeerCell = V3DHISMChunkPolicy::CellBounds(V3DHISMChunkPolicy::Key(Peer.Transform.GetLocation()));
    TestFalse(TEXT("Fixture would fail the old per-node callback radius check"),
        V3DHISMChunkPolicy::InRange(PeerCell, Observers, V3DHISMChunkPolicy::ChunkSizeCm * 1.1));

    const auto Values = UWorld::InitializationValues().AllowAudioPlayback(false)
        .CreatePhysicsScene(false).CreateNavigation(false).CreateAISystem(false).ShouldSimulatePhysics(false);
    UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, NAME_None,
        nullptr, true, ERHIFeatureLevel::Num, &Values);
    if (!TestNotNull(TEXT("Cell admission world"), World)) return false;
    ON_SCOPE_EXIT { World->DestroyWorld(false); };
    AStaticActor* Scene = World->SpawnActor<AStaticActor>();
    if (!TestNotNull(TEXT("Cell admission owner"), Scene)) return false;
    TStrongObjectPtr<UWorldSceneStreamAction> Action(NewObject<UWorldSceneStreamAction>());
    Action->OwnerActor = Scene;
    Action->NodeMap = Plan.NodeMap;
    Action->MeshMap = Plan.MeshMap;
    Action->CurrentRenderObservers = Observers;
    Action->CurrentRenderOwnerTransform = FTransform::Identity;
    Action->CurrentMaxRenderDistanceCm = 819200.0;
    TestTrue(TEXT("Callback preserves the worker's whole-cell admission"),
        Action->IsNodeWithinCurrentRenderRange(TEXT("Peer")));
    Action->CurrentMaxRenderDistanceCm = 10000.0;
    TestFalse(TEXT("Reduced hard cap still rejects a stale asynchronous result"),
        Action->IsNodeWithinCurrentRenderRange(TEXT("Peer")));
    Action->CurrentRenderObservers.Add(Peer.Transform.GetLocation());
    TestTrue(TEXT("Any current observer can keep the node visible"),
        Action->IsNodeWithinCurrentRenderRange(TEXT("Peer")));
    Action->CurrentRenderObservers = Observers;
    Action->CurrentRenderOwnerTransform.SetLocation(Observers[0]);
    TestTrue(TEXT("Callback applies the current scene transform"),
        Action->IsNodeWithinCurrentRenderRange(TEXT("Peer")));
    return true;
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DSceneFailureDiagnosticTest,
    "V3DSimulator.Streaming.Regression.FailureDiagnosticLifetime",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FV3DSceneFailureDiagnosticTest::RunTest(const FString&)
{
    TStrongObjectPtr<UWorldSceneStreamAction> Action(NewObject<UWorldSceneStreamAction>());
    Action->CurrentLoadingNode = TEXT("Tree_01");
    Action->CurrentLoadingMesh = TEXT("Tree");
    Action->NodeMap.Add(Action->CurrentLoadingNode, FModelNodeData());
    Action->bStaticMeshLoadInFlight = true;
    Action->FailGroup(TEXT("RemoveInstance"), TEXT("injected removal failure"), TEXT("Tree_02"), TEXT("Tree"));
    TestTrue(TEXT("Failure does not release an outstanding native callback"), Action->bStaticMeshLoadInFlight);
    TestTrue(TEXT("Failed plan releases temporary placements"), Action->NodeMap.IsEmpty());
    Action->FailGroup(TEXT("MeshLoad"), TEXT("later error"));
    TestEqual(TEXT("The first failure is retained"), Action->FailureStage, FString(TEXT("RemoveInstance")));
    TestEqual(TEXT("The failing node survives per-node reset"), Action->FailedNode, FName(TEXT("Tree_02")));
    Action->ResetLoadState();
    TestTrue(TEXT("Load state is released"), Action->CurrentLoadingNode.IsNone());
    TestEqual(TEXT("Error details survive until completion"), Action->FailureReason, FString(TEXT("injected removal failure")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DSceneMeshFallbackTest,
    "V3DSimulator.Streaming.Regression.DeferredMeshLODFallback",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FV3DSceneMeshFallbackTest::RunTest(const FString&)
{
    const auto Values = UWorld::InitializationValues().AllowAudioPlayback(false)
        .CreatePhysicsScene(false).CreateNavigation(false).CreateAISystem(false).ShouldSimulatePhysics(false);
    UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, NAME_None,
        nullptr, true, ERHIFeatureLevel::Num, &Values);
    if (!TestNotNull(TEXT("Fallback world"), World)) return false;
    ON_SCOPE_EXIT { World->DestroyWorld(false); };
    AStaticActor* Scene = World->SpawnActor<AStaticActor>();
    AInstancedMeshActor* Group = World->SpawnActor<AInstancedMeshActor>();
    if (!TestNotNull(TEXT("Scene"), Scene) || !TestNotNull(TEXT("Group"), Group)) return false;
    const int Indices[] = {7, 2};
    const auto MakeAction = [&]()
    {
        auto* Action = NewObject<UWorldSceneStreamAction>();
        Action->OwnerActor = Scene;
        Action->MeshActor = Group;
        Action->WorldContextObject = Scene;
        Action->Asset = NewObject<UWorldBakedModelAsset>();
        Action->ObserverLocations.Add(FVector::ZeroVector);
        Action->CurrentLoadingNode = TEXT("Node");
        Action->CurrentLoadingMesh = TEXT("Mesh");
        FModelNodeData Node;
        Node.MeshName = Action->CurrentLoadingMesh;
        Action->NodeMap.Add(Action->CurrentLoadingNode, Node);
        FModelMeshData Mesh;
        Mesh.LOD0 = 7; Mesh.LOD1 = 2; Mesh.Size = FVector(100);
        Action->MeshMap.Add(Action->CurrentLoadingMesh, Mesh);
        Action->MeshLoadRecovery.Begin(Indices, 2, true);
        Action->bIsLoading = true;
        Action->bStaticMeshLoadInFlight = true;
        Action->bWaitingForMeshCallback = true;
        return Action;
    };
    TStrongObjectPtr<UWorldSceneStreamAction> Action(MakeAction());
    // Inject real terminal callback results without starting a glTFRuntime job in this fixture.
    Action->SetStaticMesh(nullptr);
    TestTrue(TEXT("Combined failure queues a later slice, not a reentrant native build"),
        Action->bRetryMeshLoadPending && Action->bIsLoading && !Action->bStaticMeshLoadInFlight);
    TestFalse(TEXT("A recoverable callback does not fail the whole group"), Action->bGroupFailed);
    TestEqual(TEXT("The first fallback keeps authored LOD0"), Action->MeshLoadRecovery.GetMeshIndex(0), 7);
    TestTrue(TEXT("Async completion wakes the action"), World->GetTimerManager().TimerExists(Action->ProcessTimerHandle));
    Action->bRetryMeshLoadPending = false;
    Action->bStaticMeshLoadInFlight = true;
    Action->SetStaticMesh(nullptr);
    TestEqual(TEXT("Failed LOD0 advances to the next authored LOD"), Action->MeshLoadRecovery.GetMeshIndex(0), 2);
    TestFalse(TEXT("Remaining LODs keep the group alive"), Action->bGroupFailed);
    Action->bRetryMeshLoadPending = false;
    Action->bStaticMeshLoadInFlight = true;
    Action->SetStaticMesh(nullptr);
    TestTrue(TEXT("Only an exhausted payload reports a terminal group attempt"),
        Action->bGroupFailed && Action->bMeshPayloadUnavailable && !Action->bRetryMeshLoadPending);
    TestEqual(TEXT("Failure retains the node identity"), Action->FailedNode, FName(TEXT("Node")));
    Action->CancelAndRelease();

    TStrongObjectPtr<UWorldSceneStreamAction> Cancelled(MakeAction());
    Cancelled->SetStaticMesh(nullptr);
    const FTimerHandle RetryTimer = Cancelled->ProcessTimerHandle;
    Cancelled->CancelAndRelease();
    TestFalse(TEXT("Cancellation removes the scheduled fallback"), World->GetTimerManager().TimerExists(RetryTimer));
    TestTrue(TEXT("Cancelled fallback releases its action state"),
        Cancelled->IsFinished() && !Cancelled->bRetryMeshLoadPending && !Cancelled->MeshLoadRecovery.IsInitialized());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DSceneWaterReentrancyTest,
    "V3DSimulator.Streaming.Memory.WaterSpawnCancellation",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FV3DSceneWaterReentrancyTest::RunTest(const FString&)
{
    const auto Values = UWorld::InitializationValues().AllowAudioPlayback(false)
        .CreatePhysicsScene(false).CreateNavigation(false).CreateAISystem(false).ShouldSimulatePhysics(false);
    UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, NAME_None,
        nullptr, true, ERHIFeatureLevel::Num, &Values);
    if (!TestNotNull(TEXT("Water cancellation world"), World)) return false;
    ON_SCOPE_EXIT { World->DestroyWorld(false); };
    AStaticActor* Scene = World->SpawnActor<AStaticActor>();
    if (!TestNotNull(TEXT("Water cancellation owner"), Scene)) return false;
    TStrongObjectPtr<UWorldSceneStreamAction> Action(NewObject<UWorldSceneStreamAction>());
    Action->OwnerActor = Scene;
    Action->bWaterGroup = true;
    Action->TotalOperationCount = 1;
    Action->CurrentRenderObservers.Add(FVector::ZeroVector);
    FWaterStreamNodeData WaterData;
    WaterData.Transform = FTransform::Identity;
    WaterData.StreamRadius = 100.0;
    Action->WaterNodeMap.Add(TEXT("CancelDuringSpawn"), WaterData);
    Action->PendingLoadWaterNodes.Add(TEXT("CancelDuringSpawn"));
    TStrongObjectPtr<AWaterActor> SpawnedWater;
    const FDelegateHandle SpawnHandle = World->AddOnActorSpawnedHandler(
        FOnActorSpawned::FDelegate::CreateLambda([&](AActor* Actor)
        {
            if (AWaterActor* Water = Cast<AWaterActor>(Actor))
            {
                SpawnedWater.Reset(Water);
                // This frees both the caller's node-name storage and the transform row
                // while SpawnActor is still on the stack: a genuine reentrancy boundary.
                Action->CancelAndRelease();
            }
        }));
    Action->ProcessLoadWaterNode(Action->PendingLoadWaterNodes[0]);
    World->RemoveOnActorSpawnedHandler(SpawnHandle);
    TestTrue(TEXT("Spawn callback cancelled the action"), Action->IsFinished());
    TestNotNull(TEXT("Spawn callback was reached"), SpawnedWater.Get());
    TestTrue(TEXT("Cancelled spawn cannot orphan its new water actor"),
        SpawnedWater.Get() && SpawnedWater->IsActorBeingDestroyed());
    TestTrue(TEXT("Cancelled action cannot reacquire water state"),
        Action->WaterActorMap.IsEmpty() && Action->LoadedWaterNodes.IsEmpty());

    TStrongObjectPtr<UWorldSceneStreamAction> DestroyedSpawn(NewObject<UWorldSceneStreamAction>());
    DestroyedSpawn->OwnerActor = Scene;
    DestroyedSpawn->bWaterGroup = true;
    DestroyedSpawn->CurrentRenderObservers.Add(FVector::ZeroVector);
    DestroyedSpawn->WaterNodeMap.Add(TEXT("DestroyedDuringSpawn"), WaterData);
    bool bDestroyedFromSpawnCallback = false;
    const FDelegateHandle DestroyHandle = World->AddOnActorSpawnedHandler(
        FOnActorSpawned::FDelegate::CreateLambda([&](AActor* Actor)
        {
            if (AWaterActor* Water = Cast<AWaterActor>(Actor))
            {
                bDestroyedFromSpawnCallback = true;
                Water->Destroy();
            }
        }));
    DestroyedSpawn->ProcessLoadWaterNode(TEXT("DestroyedDuringSpawn"));
    World->RemoveOnActorSpawnedHandler(DestroyHandle);
    TestTrue(TEXT("Water was destroyed inside its spawn callback"), bDestroyedFromSpawnCallback);
    TestTrue(TEXT("A destroying actor cannot become resident water"),
        DestroyedSpawn->WaterActorMap.IsEmpty() && DestroyedSpawn->LoadedWaterNodes.IsEmpty());
    DestroyedSpawn->CancelAndRelease();
    return true;
}

#endif
