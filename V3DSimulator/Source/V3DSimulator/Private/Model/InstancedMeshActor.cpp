// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file InstancedMeshActor.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Manages one UHierarchicalInstancedStaticMeshComponent per unique StaticMesh,
 * batching instance transforms by 1024-grid chunks to minimize draw calls and HISM tree churn.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Model/InstancedMeshActor.h"
#include "System/WorldSurfaceSubsystem.h"
#include "Simulator/NodeTokenLibrary.h"
#include "World/RailTrackSubsystem.h"
#include "System/V3DStreamingBudget.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Components/DecalComponent.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Model/V3DHISMChunkPolicy.h"
#include "Components/LightComponent.h"
#include "Components/SceneComponent.h"
#include "Components/ShapeComponent.h"
#include "Engine/StaticMesh.h"
#include "Model/V3DMeshRendering.h"
#include "UObject/StrongObjectPtr.h"

namespace V3DAsyncTreeBuildPolicy
{
    enum class EResult { Complete, Waiting, Requested };

    template <typename ComponentType>
    inline EResult Advance(ComponentType& Component, const bool bAllowBuild)
    {
        if (Component.IsTreeFullyBuilt()) return EResult::Complete;
        if (Component.IsAsyncBuilding() || !bAllowBuild) return EResult::Waiting;
        Component.BuildTreeIfOutdated(true, false);
        return Component.IsTreeFullyBuilt() ? EResult::Complete : EResult::Requested;
    }
}

AInstancedMeshActor::AInstancedMeshActor()
{
    Tags.AddUnique(TEXT("WeatherStaticRoof"));
    PrimaryActorTick.bCanEverTick = false;
    SetReplicates(false);

    Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
    Root->SetMobility(EComponentMobility::Movable);
    SetRootComponent(Root);

    MeshComponent = CreateDefaultSubobject<UHierarchicalInstancedStaticMeshComponent>(TEXT("InstancedMesh"));
    MeshComponent->SetupAttachment(Root);
    MeshComponent->SetMobility(EComponentMobility::Movable);
    MeshComponent->bAutoRebuildTreeOnInstanceChanges = false;
    MeshComponent->bEnableDensityScaling = false;
    MeshComponent->SetForcedLodModel(0);
    V3DMeshRendering::ConfigureWorldMesh(MeshComponent);
    // Start hidden until the first 1024-grid chunk batch registers instances.
    MeshComponent->SetVisibility(false);
    MeshComponent->SetHiddenInGame(true);
    MeshComponent->SetGenerateOverlapEvents(false);
    MeshComponent->SetCanEverAffectNavigation(false);
    MeshComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    MeshComponent->SetCollisionResponseToAllChannels(ECR_Ignore);
}

bool AInstancedMeshActor::InitializeGroup(
    const FName InGroupName,
    FInstancedMeshGroupInitData&& InData)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("InitializeGroup must run on the game thread"))
        || InGroupName.IsNone() || !InData.IsValid())
    {
        return false;
    }

    GroupName = InGroupName;
    NodeBounds = InData.NodeBounds;
    MaxNodeScale = InData.MaxNodeScale;
    GroupDefinitions = MakeShared<FInstancedMeshGroupInitData, ESPMode::ThreadSafe>(MoveTemp(InData));
    LoadedNodes = MakeShared<TSet<FName>, ESPMode::ThreadSafe>();
    ChunkNodes.Empty();
    InstanceIndexToNode.Empty();
    InstanceSlots.Empty();
    DynamicComponentMap.Empty();
    bTreeDirty = false;
    bRuntimeResourcesReleased = false;
    return true;
}

const TMap<FName, FModelNodeData>& AInstancedMeshActor::GetNodeMapRef() const
{
    static const TMap<FName, FModelNodeData> Empty;
    return GroupDefinitions.IsValid() ? GroupDefinitions->Nodes : Empty;
}

const TArray<FName>& AInstancedMeshActor::GetReferencedMeshNames() const
{
    static const TArray<FName> Empty;
    return GroupDefinitions.IsValid() ? GroupDefinitions->ReferencedMeshNames : Empty;
}

void AInstancedMeshActor::PrepareLoadedNodesForWrite()
{
    if (!LoadedNodes.IsUnique())
        LoadedNodes = MakeShared<TSet<FName>, ESPMode::ThreadSafe>(*LoadedNodes);
}

void AInstancedMeshActor::BuildStreamNodeSnapshot(const FVector& Observer, const FTransform& OwnerTransform,
    const float Radius, TMap<FName, FModelNodeData>& OutNodes) const
{
    check(IsInGameThread());
    if (GroupDefinitions.IsValid() && LoadedNodes.IsValid()) BuildNativeNodeSnapshot(*GroupDefinitions, *LoadedNodes, Observer, OwnerTransform, Radius, OutNodes,
        V3DStreamingPolicy::GetMaxRenderDistanceCm(this));
    else OutNodes.Reset();
}

void AInstancedMeshActor::BuildNativeNodeSnapshot(const FInstancedMeshGroupInitData& Definitions,
    const TSet<FName>& Loaded, const FVector& Observer, const FTransform& OwnerTransform,
    const float Radius, TMap<FName, FModelNodeData>& OutNodes, const double MaxDistanceCm)
{
    BuildNativeNodeSnapshot(Definitions, Loaded, MakeArrayView(&Observer, 1),
        OwnerTransform, Radius, OutNodes, MaxDistanceCm);
}

void AInstancedMeshActor::BuildNativeNodeSnapshot(const FInstancedMeshGroupInitData& Definitions,
    const TSet<FName>& Loaded, TConstArrayView<FVector> Observers, const FTransform& OwnerTransform,
    const float Radius, TMap<FName, FModelNodeData>& OutNodes, const double MaxDistanceCm)
{
    OutNodes.Reset();
    if (!FMath::IsFinite(Radius) || Radius < 0.0f || Observers.IsEmpty()) return;
    OutNodes.Reserve(FMath::Min(Definitions.Nodes.Num(), Loaded.Num() + 256));
    for (const FName Name : Loaded)
        if (const FModelNodeData* Node = Definitions.Nodes.Find(Name)) OutNodes.Add(Name, *Node);

    if (OwnerTransform.ContainsNaN()) return;
    if (Definitions.StreamChunks.IsEmpty())
    {
        for (const FVector& Observer : Observers)
            if (!Observer.ContainsNaN()) { OutNodes = Definitions.Nodes; break; }
        return;
    }
    for (const auto& Pair : Definitions.StreamChunks)
    {
        const FBox Bounds = Pair.Value.LocalBounds.TransformBy(OwnerTransform);
        const double QueryRadius = Pair.Value.bHasAlwaysLoadedNodes
            ? FMath::Max(double(Radius), MaxDistanceCm) : double(Radius);
        if (!V3DHISMChunkPolicy::InRange(Bounds, Observers, QueryRadius)) continue;
        for (const FName Name : Pair.Value.Nodes)
            if (const FModelNodeData* Node = Definitions.Nodes.Find(Name)) OutNodes.Add(Name, *Node);
    }
}

void AInstancedMeshActor::GetLoadedNodeSnapshot(TSet<FName>& OutLoadedNodes) const
{
    check(IsInGameThread());
    if (LoadedNodes.IsValid()) OutLoadedNodes = *LoadedNodes;
    else OutLoadedNodes.Reset();
}

UInstancedStaticMeshComponent* AInstancedMeshActor::GetMeshComponent() const
{
    return MeshComponent.Get();
}

UInstancedStaticMeshComponent* AInstancedMeshActor::AssignStaticMesh(UStaticMesh* Mesh)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("AssignStaticMesh must run on the game thread"))
        || !IsValid(MeshComponent) || !IsValid(Mesh))
    {
        return nullptr;
    }

    UStaticMesh* ExistingMesh = MeshComponent->GetStaticMesh();
    if (IsValid(ExistingMesh) && ExistingMesh != Mesh && LoadedNodes.IsValid() && !LoadedNodes->IsEmpty())
    {
        return nullptr;
    }
    if (ExistingMesh != Mesh)
    {
        MeshComponent->EmptyOverrideMaterials();
        MeshComponent->SetPhysMaterialOverride(nullptr);
        MeshComponent->SetStaticMesh(Mesh);
        if (UWorldSurfaceSubsystem* Surfaces = UWorldSurfaceSubsystem::Get(this))
            Surfaces->ApplyToStaticMesh(MeshComponent);
    }
    CachedDecalMaterial = V3DMeshRendering::FindDecalMaterial(Mesh);
    V3DMeshRendering::ConfigureWorldMesh(MeshComponent);
    return MeshComponent;
}

bool AInstancedMeshActor::CanMutateNode(const FName NodeName) const
{
    if (IsValid(MeshComponent) && MeshComponent->IsAsyncBuilding())
    {
        return false;
    }
    (void)NodeName;
    return true;
}

bool AInstancedMeshActor::AddNodeInstance(const FName NodeName, const FTransform& LocalTransform)
{
    check(IsInGameThread());
    FWorldPreparedInstance Row;
    Row.NodeName = NodeName;
    Row.LocalTransform = LocalTransform;
    Row.WorldChunk = V3DHISMChunkPolicy::Key(GetActorTransform().TransformPosition(LocalTransform.GetLocation()));
    Row.bValid = !LocalTransform.ContainsNaN() && LocalTransform.GetRotation().IsNormalized();
    TArray<FName> Added;
    return AddNodeInstances(MakeArrayView(&Row, 1), Added);
}

void AInstancedMeshActor::SetInstanceCullDistances(int32 Start, int32 End)
{
    check(IsInGameThread());
    if (!IsValid(MeshComponent)) return;
    Start = FMath::Max(0, Start);
    End = FMath::Max(Start, End);
    if (MeshComponent->InstanceStartCullDistance == Start && MeshComponent->InstanceEndCullDistance == End) return;
    MeshComponent->SetCullDistances(Start, End);
}

bool AInstancedMeshActor::AddNodeInstances(TConstArrayView<FWorldPreparedInstance> Instances, TArray<FName>& OutAdded)
{
    check(IsInGameThread());
    OutAdded.Reset();
    if (bRuntimeResourcesReleased || !LoadedNodes.IsValid() || !IsValid(MeshComponent)
        || !IsValid(MeshComponent->GetStaticMesh()) || MeshComponent->IsAsyncBuilding())
    {
        return false;
    }

    TSet<FName> Seen;
    TArray<const FWorldPreparedInstance*, TInlineAllocator<32>> Rows;
    Seen.Reserve(Instances.Num());
    Rows.Reserve(Instances.Num());
    OutAdded.Reserve(Instances.Num());
    for (const auto& Row : Instances)
    {
        if (!Row.bValid || Row.NodeName.IsNone() || Row.LocalTransform.ContainsNaN()
            || !Row.LocalTransform.GetRotation().IsNormalized() || !GetNodeMapRef().Contains(Row.NodeName))
        {
            return false;
        }
        if (LoadedNodes->Contains(Row.NodeName) || Seen.Contains(Row.NodeName)) continue;
        Seen.Add(Row.NodeName);
        Rows.Add(&Row);
    }
    if (Rows.IsEmpty()) return true;
    PrepareLoadedNodesForWrite();

    if (IsValid(CachedDecalMaterial))
    {
        UStaticMesh* SourceMesh = MeshComponent->GetStaticMesh();
        const FTransform ActorTransform = GetActorTransform();
        for (const FWorldPreparedInstance* Row : Rows)
        {
            const FTransform WorldInstTransform = Row->LocalTransform * ActorTransform;
            if (UDecalComponent* Decal = V3DMeshRendering::SpawnManagedDecal(
                    this, Root, CachedDecalMaterial.Get(), SourceMesh, WorldInstTransform, Row->NodeName))
            {
                DecalComponents.Add(Row->NodeName, Decal);
                LoadedNodes->Add(Row->NodeName);
                OutAdded.Add(Row->NodeName);
            }
        }
        return true;
    }

    // Batch-append all transforms into the single HISM component for this StaticMesh.
    TArray<FTransform> Transforms;
    Transforms.Reserve(Rows.Num());
    for (const FWorldPreparedInstance* Row : Rows)
    {
        Transforms.Add(Row->LocalTransform);
    }

    const int32 FirstIndex = MeshComponent->GetInstanceCount();
    MeshComponent->PreAllocateInstancesMemory(Transforms.Num());
    const TArray<int32> Indices = MeshComponent->AddInstances(Transforms, true, false, false);
    bool bComplete = Indices.Num() == Transforms.Num();
    for (int32 i = 0; bComplete && i < Indices.Num(); ++i)
    {
        bComplete = (Indices[i] == FirstIndex + i);
    }
    if (!bComplete)
    {
        for (int32 i = MeshComponent->GetInstanceCount() - 1; i >= FirstIndex; --i)
        {
            MeshComponent->RemoveInstance(i);
        }
        bTreeDirty = (MeshComponent->GetInstanceCount() > 0);
        return false;
    }

    if (MeshComponent->bHiddenInGame || !MeshComponent->IsVisible())
    {
        MeshComponent->SetHiddenInGame(false);
        MeshComponent->SetVisibility(true);
    }

    InstanceIndexToNode.Reserve(FirstIndex + Indices.Num());
    URailTrackSubsystem* RailTracks = URailTrackSubsystem::Get(this);
    const FTransform ActorTransform = GetActorTransform();
    for (int32 i = 0; i < Indices.Num(); ++i)
    {
        const FWorldPreparedInstance* Row = Rows[i];
        const FName Name = Row->NodeName;
        const FIntVector Chunk = Row->WorldChunk;

        InstanceIndexToNode.Add(Name);
        ChunkNodes.FindOrAdd(Chunk).Add(Name);
        FInstanceSlot& Slot = InstanceSlots.Add(Name, FInstanceSlot{Chunk, Indices[i], false});
        LoadedNodes->Add(Name);
        OutAdded.Add(Name);

        const bool bIsRailInstance = USimulatorNodeTokenLibrary::HasEffectiveToken(Name.ToString(), FName(TEXT("RAIL")));
        if (RailTracks && bIsRailInstance)
        {
            const FTransform WorldInstTransform = Row->LocalTransform * ActorTransform;
            Slot.bRegisteredRail = RailTracks->RegisterRailMeshInstance(
                this, Name, MeshComponent->GetStaticMesh(), WorldInstTransform) != INDEX_NONE;
        }
    }

    bTreeDirty = true;
    return true;
}

bool AInstancedMeshActor::UnloadWholeClusterPageForNode(
    const FName NodeName,
    const TSet<FName>& PendingUnloadSet,
    TArray<FName>& OutRemovedNodes)
{
    check(IsInGameThread());
    OutRemovedNodes.Reset();
    if (!IsValid(MeshComponent) || MeshComponent->IsAsyncBuilding()) return false;

    const FInstanceSlot* SlotPtr = InstanceSlots.Find(NodeName);
    if (!SlotPtr) return false;

    const FIntVector Chunk = SlotPtr->Chunk;
    TArray<FName>* NodesInChunk = ChunkNodes.Find(Chunk);
    if (!NodesInChunk || NodesInChunk->IsEmpty()) return false;

    // Only batch-remove the entire 1024-grid chunk when every node in this chunk is unloading.
    for (const FName& ChunkNode : *NodesInChunk)
    {
        if (!PendingUnloadSet.Contains(ChunkNode)) return false;
    }

    TArray<int32> IndicesToRemove;
    IndicesToRemove.Reserve(NodesInChunk->Num());
    for (const FName& ChunkNode : *NodesInChunk)
    {
        if (const FInstanceSlot* NodeSlot = InstanceSlots.Find(ChunkNode);
            NodeSlot && InstanceIndexToNode.IsValidIndex(NodeSlot->Index))
        {
            IndicesToRemove.Add(NodeSlot->Index);
        }
    }
    if (IndicesToRemove.IsEmpty()) return false;

    PrepareLoadedNodesForWrite();
    OutRemovedNodes = MoveTemp(*NodesInChunk);
    ChunkNodes.Remove(Chunk);

    if (IndicesToRemove.Num() == InstanceIndexToNode.Num())
    {
        // Entire mesh is unloading: O(1) ClearInstances instead of per-index swaps.
        MeshComponent->ClearInstances();
        InstanceIndexToNode.Reset();
        for (const FName RemovedNode : OutRemovedNodes) ForgetNode(RemovedNode);
        bTreeDirty = false;
        ReleaseEmptyPages();
        return true;
    }

    // Sort descending so RemoveInstances swaps with tail elements deterministically without shifting earlier indices.
    IndicesToRemove.Sort([](const int32 A, const int32 B) { return A > B; });
    const bool bSwap = MeshComponent->SupportsRemoveSwap();
    if (!MeshComponent->RemoveInstances(IndicesToRemove))
    {
        // Restore ChunkNodes if HISM refused mutation.
        ChunkNodes.Add(Chunk, MoveTemp(OutRemovedNodes));
        OutRemovedNodes.Reset();
        return false;
    }

    if (bSwap)
    {
        for (const int32 RemoveIdx : IndicesToRemove)
        {
            if (InstanceIndexToNode.IsValidIndex(RemoveIdx))
            {
                InstanceIndexToNode.RemoveAtSwap(RemoveIdx, 1, EAllowShrinking::No);
                if (InstanceIndexToNode.IsValidIndex(RemoveIdx))
                {
                    if (FInstanceSlot* Swapped = InstanceSlots.Find(InstanceIndexToNode[RemoveIdx]))
                    {
                        Swapped->Index = RemoveIdx;
                    }
                }
            }
        }
    }
    else
    {
        for (const int32 RemoveIdx : IndicesToRemove)
        {
            if (InstanceIndexToNode.IsValidIndex(RemoveIdx))
            {
                InstanceIndexToNode.RemoveAt(RemoveIdx, 1, EAllowShrinking::No);
            }
        }
        for (int32 i = 0; i < InstanceIndexToNode.Num(); ++i)
        {
            if (FInstanceSlot* Shifted = InstanceSlots.Find(InstanceIndexToNode[i]))
            {
                Shifted->Index = i;
            }
        }
    }

    for (const FName RemovedNode : OutRemovedNodes) ForgetNode(RemovedNode);
    bTreeDirty = (MeshComponent->GetInstanceCount() > 0);
    ReleaseEmptyPages();
    return true;
}

bool AInstancedMeshActor::RemoveNodeInstance(const FName NodeName)
{
    check(IsInGameThread());
    if (TObjectPtr<UDecalComponent>* DecalPtr = DecalComponents.Find(NodeName))
    {
        if (UDecalComponent* Decal = DecalPtr->Get(); IsValid(Decal))
        {
            RemoveInstanceComponent(Decal);
            Decal->DestroyComponent();
        }
        DecalComponents.Remove(NodeName);
        PrepareLoadedNodesForWrite();
        LoadedNodes->Remove(NodeName);
        ReleaseEmptyPages();
        return true;
    }

    const FInstanceSlot* SlotPtr = InstanceSlots.Find(NodeName);
    if (!SlotPtr || !IsValid(MeshComponent) || MeshComponent->IsAsyncBuilding()
        || !InstanceIndexToNode.IsValidIndex(SlotPtr->Index))
    {
        return false;
    }

    const FInstanceSlot Slot = *SlotPtr;
    const bool bSwap = MeshComponent->SupportsRemoveSwap();
    if (!MeshComponent->RemoveInstance(Slot.Index)) return false;

    if (bSwap)
    {
        InstanceIndexToNode.RemoveAtSwap(Slot.Index, 1, EAllowShrinking::No);
        if (InstanceIndexToNode.IsValidIndex(Slot.Index))
        {
            if (FInstanceSlot* Swapped = InstanceSlots.Find(InstanceIndexToNode[Slot.Index]))
            {
                Swapped->Index = Slot.Index;
            }
        }
    }
    else
    {
        InstanceIndexToNode.RemoveAt(Slot.Index, 1, EAllowShrinking::No);
        for (int32 i = Slot.Index; i < InstanceIndexToNode.Num(); ++i)
        {
            if (FInstanceSlot* Shifted = InstanceSlots.Find(InstanceIndexToNode[i]))
            {
                Shifted->Index = i;
            }
        }
    }

    if (TArray<FName>* NodesInChunk = ChunkNodes.Find(Slot.Chunk))
    {
        NodesInChunk->RemoveSingleSwap(NodeName, EAllowShrinking::No);
        if (NodesInChunk->IsEmpty())
        {
            ChunkNodes.Remove(Slot.Chunk);
        }
    }

    PrepareLoadedNodesForWrite();
    ForgetNode(NodeName);
    bTreeDirty = (MeshComponent->GetInstanceCount() > 0);
    ReleaseEmptyPages();
    return true;
}

void AInstancedMeshActor::ForgetNode(const FName NodeName)
{
    FInstanceSlot Slot;
    if (InstanceSlots.RemoveAndCopyValue(NodeName, Slot) && Slot.bRegisteredRail)
    {
        if (URailTrackSubsystem* Rails = URailTrackSubsystem::Get(this))
            Rails->UnregisterRailNode(this, NodeName);
    }
    LoadedNodes->Remove(NodeName);
}

void AInstancedMeshActor::DestroyAllDecalComponents()
{
    for (TPair<FName, TObjectPtr<UDecalComponent>>& Pair : DecalComponents)
    {
        if (UDecalComponent* Decal = Pair.Value.Get(); IsValid(Decal))
        {
            RemoveInstanceComponent(Decal);
            Decal->DestroyComponent();
        }
    }
    DecalComponents.Empty();
}

void AInstancedMeshActor::ReleaseEmptyPages()
{
    if (!LoadedNodes->IsEmpty()) return;
    DestroyAllDecalComponents();
    CachedDecalMaterial = nullptr;
    LoadedNodes->Empty();
    ChunkNodes.Empty();
    InstanceIndexToNode.Empty();
    InstanceSlots.Empty();
    bTreeDirty = false;
    if (DynamicComponentMap.IsEmpty()) DynamicComponentMap.Empty();
    if (IsValid(MeshComponent))
    {
        if (!MeshComponent->IsAsyncBuilding())
        {
            MeshComponent->ClearInstances();
            MeshComponent->SetVisibility(false);
            MeshComponent->SetHiddenInGame(true);
            MeshComponent->SetStaticMesh(nullptr);
            MeshComponent->EmptyOverrideMaterials();
            MeshComponent->SetPhysMaterialOverride(nullptr);
        }
    }
    FV3DStreamingBudget::NotifyUnloaded();
}

bool AInstancedMeshActor::FlushInstanceRenderUpdates(const bool bFinalize)
{
    check(IsInGameThread());
    if (!IsValid(MeshComponent) || MeshComponent->GetInstanceCount() <= 0 || !IsValid(MeshComponent->GetStaticMesh()))
    {
        bTreeDirty = false;
        return true;
    }
    if (MeshComponent->IsTreeFullyBuilt())
    {
        bTreeDirty = false;
        return true;
    }
    if (MeshComponent->IsAsyncBuilding())
    {
        return false;
    }
    if (!bFinalize && !bTreeDirty)
    {
        return true;
    }
    const TStrongObjectPtr<UHierarchicalInstancedStaticMeshComponent> BuildPin(MeshComponent.Get());
    const auto Result = V3DAsyncTreeBuildPolicy::Advance(*BuildPin.Get(), true);
    if (Result == V3DAsyncTreeBuildPolicy::EResult::Complete)
    {
        bTreeDirty = false;
        return true;
    }
    return false;
}

void AInstancedMeshActor::ForceCompleteChunkTrees()
{
    check(IsInGameThread());
    if (!IsValid(MeshComponent) || MeshComponent->GetInstanceCount() <= 0 || !IsValid(MeshComponent->GetStaticMesh()))
    {
        bTreeDirty = false;
        return;
    }
    if (!MeshComponent->IsTreeFullyBuilt() && !MeshComponent->IsAsyncBuilding())
    {
        const TStrongObjectPtr<UHierarchicalInstancedStaticMeshComponent> BuildPin(MeshComponent.Get());
        BuildPin->BuildTreeIfOutdated(false, true);
    }
    if (IsValid(MeshComponent) && MeshComponent->IsTreeFullyBuilt())
    {
        bTreeDirty = false;
    }
}

bool AInstancedMeshActor::AreChunkTreesReady() const
{
    if (!IsValid(MeshComponent) || MeshComponent->GetInstanceCount() <= 0 || !IsValid(MeshComponent->GetStaticMesh()))
    {
        return true;
    }
    return MeshComponent->IsTreeFullyBuilt() && !bTreeDirty;
}

bool AInstancedMeshActor::HasDynamicComponents(const FName NodeName) const
{
    const FComponentGroup* Group = DynamicComponentMap.Find(NodeName);
    return Group && (!Group->Colliders.IsEmpty() || !Group->Lights.IsEmpty());
}

void AInstancedMeshActor::StoreDynamicComponents(const FName NodeName, FComponentGroup&& Group)
{
    check(IsInGameThread());
    if (!NodeName.IsNone())
    {
        DynamicComponentMap.Add(NodeName, MoveTemp(Group));
    }
}

void AInstancedMeshActor::DestroyDynamicComponents(const FName NodeName)
{
    check(IsInGameThread());
    FComponentGroup* Existing = DynamicComponentMap.Find(NodeName);
    if (!Existing) return;
    FComponentGroup Group = MoveTemp(*Existing);
    DynamicComponentMap.Remove(NodeName);
    TArray<TStrongObjectPtr<UActorComponent>, TInlineAllocator<8>> Components;
    Components.Reserve(Group.Colliders.Num() + Group.Lights.Num());
    for (UShapeComponent* Collider : Group.Colliders)
        if (IsValid(Collider)) Components.Emplace(Collider);
    for (ULightComponent* Light : Group.Lights)
        if (IsValid(Light)) Components.Emplace(Light);
    const TWeakObjectPtr<AInstancedMeshActor> WeakOwner(this);
    for (const TStrongObjectPtr<UActorComponent>& Pin : Components)
    {
        UActorComponent* Component = Pin.Get();
        if (!IsValid(Component)) continue;
        if (AInstancedMeshActor* OwnerActor = WeakOwner.Get()) OwnerActor->RemoveInstanceComponent(Component);
        Component->DestroyComponent();
    }
}

void AInstancedMeshActor::ReleaseRuntimeResources()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("InstancedMeshActor release must run on the game thread"))
        || bRuntimeResourcesReleased)
    {
        return;
    }
    bRuntimeResourcesReleased = true;
    if (URailTrackSubsystem* RailTracks = URailTrackSubsystem::Get(this))
    {
        RailTracks->UnregisterRailsForActor(this);
    }

    TArray<FName> DynamicNodes;
    DynamicComponentMap.GetKeys(DynamicNodes);
    for (const FName NodeName : DynamicNodes)
    {
        DestroyDynamicComponents(NodeName);
    }
    DestroyAllDecalComponents();
    CachedDecalMaterial = nullptr;
    ChunkNodes.Empty();
    InstanceIndexToNode.Empty();
    DynamicComponentMap.Empty();
    InstanceSlots.Empty();
    bTreeDirty = false;
    if (IsValid(MeshComponent))
    {
        if (!MeshComponent->IsAsyncBuilding())
        {
            MeshComponent->ClearInstances();
            for (int32 Index = 0; Index < MeshComponent->GetNumMaterials(); ++Index)
            {
                MeshComponent->SetMaterial(Index, nullptr);
            }
            MeshComponent->SetStaticMesh(nullptr);
            MeshComponent->EmptyOverrideMaterials();
            MeshComponent->SetPhysMaterialOverride(nullptr);
        }
        FV3DStreamingBudget::NotifyUnloaded();
    }
    GroupDefinitions.Reset();
    LoadedNodes = MakeShared<TSet<FName>, ESPMode::ThreadSafe>();
    GroupName = NAME_None;
}

void AInstancedMeshActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    ReleaseRuntimeResources();
    Super::EndPlay(EndPlayReason);
}

void AInstancedMeshActor::Destroyed()
{
    ReleaseRuntimeResources();
    Super::Destroyed();
}
