// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file InstancedMeshActor.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Model/InstancedMeshActor.h"
#include "System/WorldSurfaceSubsystem.h"
#include "Simulator/NodeTokenLibrary.h"
#include "World/RailTrackSubsystem.h"
#include "System/V3DStreamingBudget.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Model/V3DHISMChunkPolicy.h"
namespace V3DAsyncTreeBuildPolicy
{
    enum class EResult { Complete, Waiting, Requested };

    /**
     * One nonblocking step of the HISM completion contract. A request can be deferred or
     * invalidated by engine-side work. Only the observed completed tree releases ownership.
     * The template keeps this scheduling policy independently testable without mocking UE.
     */
    template <typename ComponentType>
    inline EResult Advance(ComponentType& Component, const bool bAllowBuild)
    {
        if (Component.IsTreeFullyBuilt()) return EResult::Complete;
        if (Component.IsAsyncBuilding() || !bAllowBuild) return EResult::Waiting;
        Component.BuildTreeIfOutdated(true, false);
        return Component.IsTreeFullyBuilt() ? EResult::Complete : EResult::Requested;
    }
}
#include "Components/LightComponent.h"
#include "Components/SceneComponent.h"
#include "Components/ShapeComponent.h"
#include "Engine/StaticMesh.h"
#include "Model/V3DMeshRendering.h"
#include "UObject/StrongObjectPtr.h"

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
    V3DMeshRendering::ConfigureWorldMesh(MeshComponent);
    // Template component never holds instances; hide it so it incurs zero visibility/occlusion work.
    MeshComponent->SetVisibility(false);
    MeshComponent->SetHiddenInGame(true);
    MeshComponent->bUseAsOccluder = false;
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
    InstanceSlots.Empty();
    DynamicComponentMap.Empty();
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
    // Only the game thread acquires new snapshots. Workers may still be reading an older
    // generation after cancellation, so do not mutate a set while they hold a reference.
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
    // Transform each chunk's bounds once, including while both ends of a teleport are visible.
    // Resident rows stay in the snapshot even if all observers have moved outside their chunk.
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

UHierarchicalInstancedStaticMeshComponent* AInstancedMeshActor::CreateChunkComponent(
    const FIntVector& Chunk, FName& OutPage, const int32 InitialReserve)
{
    check(IsInGameThread());
    if (!IsValid(Root) || !IsValid(MeshComponent)) return nullptr;
    OutPage = FName(*FString::Printf(TEXT("HISM_%d_%d_%d_%d"), Chunk.X, Chunk.Y, Chunk.Z, NextPageId++));
    auto* Component = NewObject<UHierarchicalInstancedStaticMeshComponent>(this, OutPage, RF_Transient);
    if (!IsValid(Component)) return nullptr;
    Component->bAutoRebuildTreeOnInstanceChanges = false;
    Component->bEnableDensityScaling = false;
    Component->SetForcedLodModel(0);
    // Deterministically stagger per-chunk bounds scale (1.00..1.08) so HISM screen-size LOD
    // transitions spread across consecutive frames without ever shrinking frustum-cull bounds.
    const uint32 ChunkHash = HashCombineFast(HashCombineFast(GetTypeHash(Chunk.X), GetTypeHash(Chunk.Y)), GetTypeHash(Chunk.Z));
    Component->SetBoundsScale(FMath::Lerp(1.00f, 1.08f, static_cast<float>(ChunkHash & 0xFFu) / 255.0f));
    Component->SetMobility(EComponentMobility::Movable);
    Component->SetupAttachment(Root);
    Component->SetGenerateOverlapEvents(false);
    Component->SetCullDistances(MeshComponent->InstanceStartCullDistance, MeshComponent->InstanceEndCullDistance);
    Component->SetCanEverAffectNavigation(MeshComponent->CanEverAffectNavigation());
    Component->SetStaticMesh(MeshComponent->GetStaticMesh());
    Component->SetCollisionProfileName(MeshComponent->GetCollisionProfileName());
    Component->SetCollisionEnabled(MeshComponent->GetCollisionEnabled());
    Component->SetCollisionObjectType(MeshComponent->GetCollisionObjectType());
    Component->SetCollisionResponseToChannels(MeshComponent->GetCollisionResponseToChannels());
    Component->SetRenderCustomDepth(MeshComponent->bRenderCustomDepth);
    Component->SetCustomDepthStencilValue(MeshComponent->CustomDepthStencilValue);
    if (UWorldSurfaceSubsystem* Surfaces = UWorldSurfaceSubsystem::Get(this))
        Surfaces->ApplyToStaticMesh(Component);
    V3DMeshRendering::ConfigureWorldMesh(Component);
    const int32 ReserveCount = FMath::Clamp(InitialReserve, 1, V3DHISMChunkPolicy::MaxInstancesPerComponent);
    Component->PreAllocateInstancesMemory(ReserveCount);
    AddInstanceComponent(Component);
    Component->RegisterComponent();
    ChunkComponents.Add(OutPage, Component);
    FChunkPage& Page = ChunkPages.Add(OutPage);
    Page.Chunk = Chunk;
    Page.Nodes.Reserve(ReserveCount);
    OpenChunkPages.Add(Chunk, OutPage);
    return Component;
}

bool AInstancedMeshActor::CanMutateNode(const FName NodeName) const
{
    if (const FInstanceSlot* Slot = InstanceSlots.Find(NodeName))
        if (const auto* Component = ChunkComponents.Find(Slot->Page))
            return IsValid(Component->Get()) && !Component->Get()->IsAsyncBuilding();
    return true;
}

bool AInstancedMeshActor::AddNodeInstance(const FName NodeName, const FTransform& LocalTransform)
{
    check(IsInGameThread());
    FWorldPreparedInstance Row;
    Row.NodeName = NodeName; Row.LocalTransform = LocalTransform;
    Row.WorldChunk = V3DHISMChunkPolicy::Key(GetActorTransform().TransformPosition(LocalTransform.GetLocation()));
    Row.bValid = !LocalTransform.ContainsNaN() && LocalTransform.GetRotation().IsNormalized();
    TArray<FName> Added;
    return AddNodeInstances(MakeArrayView(&Row, 1), Added);
}

void AInstancedMeshActor::SetInstanceCullDistances(int32 Start, int32 End)
{
    check(IsInGameThread());
    if (!IsValid(MeshComponent)) return;
    Start = FMath::Max(0, Start); End = FMath::Max(Start, End);
    if (MeshComponent->InstanceStartCullDistance == Start && MeshComponent->InstanceEndCullDistance == End) return;
    MeshComponent->SetCullDistances(Start, End);
    for (const auto& Pair : ChunkComponents)
        if (IsValid(Pair.Value)) Pair.Value->SetCullDistances(Start, End);
}

bool AInstancedMeshActor::AddNodeInstances(TConstArrayView<FWorldPreparedInstance> Instances, TArray<FName>& OutAdded)
{
    check(IsInGameThread());
    OutAdded.Reset();
    if (bRuntimeResourcesReleased || !LoadedNodes.IsValid() || !IsValid(MeshComponent) || !IsValid(MeshComponent->GetStaticMesh())) return false;
    TSet<FName> Seen;
    TArray<const FWorldPreparedInstance*, TInlineAllocator<16>> Rows;
    // The batch size is known. One reservation avoids repeated hash-table/array
    // growth while registering a full HISM page; tiny batches keep row storage inline.
    Seen.Reserve(Instances.Num());
    Rows.Reserve(Instances.Num());
    OutAdded.Reserve(Instances.Num());
    // Reject invalid/duplicate input before mutating components or slot bookkeeping.
    for (const auto& Row : Instances)
    {
        if (!Row.bValid || Row.NodeName.IsNone() || Row.LocalTransform.ContainsNaN()
            || !Row.LocalTransform.GetRotation().IsNormalized() || !GetNodeMapRef().Contains(Row.NodeName)) return false;
        if (LoadedNodes->Contains(Row.NodeName) || Seen.Contains(Row.NodeName)) continue;
        Seen.Add(Row.NodeName); Rows.Add(&Row);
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

    int32 Offset = 0;
    while (Offset < Rows.Num())
    {
        const FIntVector Chunk = Rows[Offset]->WorldChunk;
        FName PageName = OpenChunkPages.FindRef(Chunk);
        auto* Component = ChunkComponents.FindRef(PageName).Get();
        if (!IsValid(Component) || Component->IsAsyncBuilding()
            || Component->GetInstanceCount() >= V3DHISMChunkPolicy::MaxInstancesPerComponent)
        {
            int32 RunCount = 1;
            while (Offset + RunCount < Rows.Num()
                && RunCount < V3DHISMChunkPolicy::MaxInstancesPerComponent
                && Rows[Offset + RunCount]->WorldChunk == Chunk)
            {
                ++RunCount;
            }
            Component = CreateChunkComponent(Chunk, PageName, RunCount);
        }
        if (!IsValid(Component)) return false;
        const int32 Capacity = V3DHISMChunkPolicy::MaxInstancesPerComponent - Component->GetInstanceCount();
        TArray<FTransform> Transforms;
        Transforms.Reserve(FMath::Min(Capacity, Rows.Num() - Offset));
        while (Transforms.Num() < Capacity && Offset + Transforms.Num() < Rows.Num()
            && Rows[Offset + Transforms.Num()]->WorldChunk == Chunk)
            Transforms.Add(Rows[Offset + Transforms.Num()]->LocalTransform);
        const int32 FirstIndex = Component->GetInstanceCount();
        const TArray<int32> Indices = Component->AddInstances(Transforms, true, false, false);
        bool bComplete = Indices.Num() == Transforms.Num();
        for (int32 Index = 0; bComplete && Index < Indices.Num(); ++Index) bComplete = Indices[Index] == FirstIndex + Index;
        if (!bComplete)
        {
            // HISM appends synchronously on GT. Roll back only this append, in reverse order.
            for (int32 Index = Component->GetInstanceCount() - 1; Index >= FirstIndex; --Index) Component->RemoveInstance(Index);
            if (FirstIndex == 0) DestroyChunkComponent(PageName);
            else DirtyPages.Add(PageName);
            return false;
        }
        FChunkPage* PagePtr = ChunkPages.Find(PageName);
        if (!PagePtr) return false;
        FChunkPage& Page = *PagePtr;
        URailTrackSubsystem* RailTracks = URailTrackSubsystem::Get(this);
        for (int32 Index = 0; Index < Indices.Num(); ++Index)
        {
            const FName Name = Rows[Offset + Index]->NodeName;
            Page.Nodes.Add(Name);
            FInstanceSlot& Slot = InstanceSlots.Add(Name, FInstanceSlot{PageName, Indices[Index]});
            LoadedNodes->Add(Name); OutAdded.Add(Name);
            if (RailTracks && USimulatorNodeTokenLibrary::HasEffectiveToken(Name.ToString(), FName(TEXT("RAIL"))))
            {
                const FTransform WorldInstTransform = Rows[Offset + Index]->LocalTransform * GetActorTransform();
                Slot.bRegisteredRail = RailTracks->RegisterRailMeshInstance(
                    this, Name, MeshComponent->GetStaticMesh(), WorldInstTransform) != INDEX_NONE;
            }
        }
        DirtyPages.Add(PageName);
        Offset += Transforms.Num();
    }
    return true;
}

void AInstancedMeshActor::DestroyChunkComponent(const FName PageName)
{
    if (auto* Component = ChunkComponents.FindRef(PageName).Get())
    {
        // A page never exceeds 256 instances; release cost is bounded even for huge chunks.
        // Teardown may race a tree task. Destroy/unregister without mutating that task's input.
        // Normal streaming only enters here after CanMutateNode permits the removal.
        if (!Component->IsAsyncBuilding())
        {
            Component->ClearInstances();
            Component->EmptyOverrideMaterials();
            Component->SetPhysMaterialOverride(nullptr);
            Component->SetStaticMesh(nullptr);
        }
        RemoveInstanceComponent(Component);
        Component->DestroyComponent();
    }
    if (const FChunkPage* Page = ChunkPages.Find(PageName))
        if (OpenChunkPages.FindRef(Page->Chunk) == PageName) OpenChunkPages.Remove(Page->Chunk);
    ChunkComponents.Remove(PageName);
    ChunkPages.Remove(PageName);
    DirtyPages.Remove(PageName);
}

bool AInstancedMeshActor::UnloadWholeClusterPageForNode(
    const FName NodeName,
    const TSet<FName>& PendingUnloadSet,
    TArray<FName>& OutRemovedNodes)
{
    check(IsInGameThread());
    OutRemovedNodes.Reset();
    const FInstanceSlot* SlotPtr = InstanceSlots.Find(NodeName);
    if (!SlotPtr) return false;
    const FName PageName = SlotPtr->Page;
    auto* Component = ChunkComponents.FindRef(PageName).Get();
    FChunkPage* Page = ChunkPages.Find(PageName);
    if (!IsValid(Component) || !Page || Component->IsAsyncBuilding()) return false;
    // Only destroy the entire HISM component when every node in this page is unloading.
    for (const FName& PageNode : Page->Nodes)
    {
        if (!PendingUnloadSet.Contains(PageNode)) return false;
    }
    PrepareLoadedNodesForWrite();
    OutRemovedNodes = MoveTemp(Page->Nodes);
    for (const FName RemovedNode : OutRemovedNodes) ForgetNode(RemovedNode);
    DestroyChunkComponent(PageName);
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
    if (!SlotPtr) return false;
    const FInstanceSlot Slot = *SlotPtr;
    auto* Component = ChunkComponents.FindRef(Slot.Page).Get();
    FChunkPage* Page = ChunkPages.Find(Slot.Page);
    if (!IsValid(Component) || !Page || Component->IsAsyncBuilding() || !Page->Nodes.IsValidIndex(Slot.Index)) return false;
    const bool bSwap = Component->SupportsRemoveSwap();
    if (!Component->RemoveInstance(Slot.Index)) return false;
    if (bSwap)
    {
        Page->Nodes.RemoveAtSwap(Slot.Index, 1, EAllowShrinking::No);
        if (Page->Nodes.IsValidIndex(Slot.Index))
            if (FInstanceSlot* Swapped = InstanceSlots.Find(Page->Nodes[Slot.Index])) Swapped->Index = Slot.Index;
    }
    else
    {
        Page->Nodes.RemoveAt(Slot.Index, 1, EAllowShrinking::No);
        for (int32 Index = Slot.Index; Index < Page->Nodes.Num(); ++Index)
            if (FInstanceSlot* Shifted = InstanceSlots.Find(Page->Nodes[Index])) Shifted->Index = Index;
    }
    PrepareLoadedNodesForWrite();
    ForgetNode(NodeName);
    if (Page->Nodes.IsEmpty()) DestroyChunkComponent(Slot.Page);
    else DirtyPages.Add(Slot.Page);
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
    InstanceSlots.Empty();
    ChunkComponents.Empty();
    ChunkPages.Empty();
    OpenChunkPages.Empty();
    DirtyPages.Empty();
    if (DynamicComponentMap.IsEmpty()) DynamicComponentMap.Empty();
    if (IsValid(MeshComponent))
    {
        MeshComponent->SetStaticMesh(nullptr);
        MeshComponent->EmptyOverrideMaterials();
        MeshComponent->SetPhysMaterialOverride(nullptr);
    }
    FV3DStreamingBudget::NotifyUnloaded();
}

bool AInstancedMeshActor::FlushInstanceRenderUpdates(const bool bFinalize)
{
    check(IsInGameThread());
    FName PageToBuild = NAME_None;
    for (auto It = DirtyPages.CreateIterator(); It; ++It)
    {
        auto* Component = ChunkComponents.FindRef(*It).Get();
        if (!IsValid(Component) || Component->GetInstanceCount() <= 0 || !IsValid(Component->GetStaticMesh()))
        {
            It.RemoveCurrent();
            continue;
        }
        if (Component->IsTreeFullyBuilt()) { It.RemoveCurrent(); continue; }
        if (Component->IsAsyncBuilding()) continue;
        if (!bFinalize && Component->GetInstanceCount() < V3DHISMChunkPolicy::MaxInstancesPerComponent) continue;
        PageToBuild = *It;
        break;
    }
    // Engine-side mesh compilation or bounds updates can invalidate an HISM cluster tree after
    // its page was already removed from DirtyPages. During finalization, rediscover any such
    // unbuilt component so AreChunkTreesReady() cannot wait forever with an empty DirtyPages set.
    if (bFinalize && PageToBuild.IsNone())
    {
        for (const auto& Pair : ChunkComponents)
        {
            auto* Component = Pair.Value.Get();
            if (!IsValid(Component) || Component->GetInstanceCount() <= 0 || !IsValid(Component->GetStaticMesh())) continue;
            if (Component->IsTreeFullyBuilt() || Component->IsAsyncBuilding()) continue;
            DirtyPages.Add(Pair.Key);
            PageToBuild = Pair.Key;
            break;
        }
    }
    if (!PageToBuild.IsNone())
    {
        const TWeakObjectPtr<UHierarchicalInstancedStaticMeshComponent> Component = ChunkComponents.FindRef(PageToBuild).Get();
        const TStrongObjectPtr<UHierarchicalInstancedStaticMeshComponent> BuildPin(Component.Get());
        if (BuildPin.IsValid())
        {
            const auto Result = V3DAsyncTreeBuildPolicy::Advance(*BuildPin.Get(), true);
            if (Result == V3DAsyncTreeBuildPolicy::EResult::Complete && Component.IsValid()
                && ChunkComponents.FindRef(PageToBuild).Get() == Component.Get()) DirtyPages.Remove(PageToBuild);
        }
    }
    return DirtyPages.IsEmpty();
}

void AInstancedMeshActor::ForceCompleteChunkTrees()
{
    check(IsInGameThread());
    TArray<FName, TInlineAllocator<8>> Keys;
    ChunkComponents.GetKeys(Keys);
    for (const FName PageKey : Keys)
    {
        auto* Component = ChunkComponents.FindRef(PageKey).Get();
        if (!IsValid(Component) || Component->GetInstanceCount() <= 0 || !IsValid(Component->GetStaticMesh()))
        {
            DirtyPages.Remove(PageKey);
            continue;
        }
        if (!Component->IsTreeFullyBuilt() && !Component->IsAsyncBuilding())
        {
            const TStrongObjectPtr<UHierarchicalInstancedStaticMeshComponent> BuildPin(Component);
            BuildPin->BuildTreeIfOutdated(false, true);
        }
        if (auto* PostBuildComponent = ChunkComponents.FindRef(PageKey).Get();
            IsValid(PostBuildComponent) && PostBuildComponent->IsTreeFullyBuilt())
        {
            DirtyPages.Remove(PageKey);
        }
    }
}

bool AInstancedMeshActor::AreChunkTreesReady() const
{
    for (const auto& Pair : ChunkComponents)
    {
        const auto* Component = Pair.Value.Get();
        if (!IsValid(Component) || Component->GetInstanceCount() <= 0 || !IsValid(Component->GetStaticMesh()))
            continue;
        if (!Component->IsTreeFullyBuilt()) return false;
    }
    return DirtyPages.IsEmpty();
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
    // Move the arrays, then remove before firing component callbacks. This avoids both
    // copying attachments and iterating map storage that recursive teardown can free.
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
        // DestroyComponent unregisters itself. Avoid a separate unregister callback
        // followed by dereferencing a component that that callback may have destroyed.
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
    TArray<FName> Pages;
    ChunkComponents.GetKeys(Pages);
    for (const FName Page : Pages) DestroyChunkComponent(Page);
    ChunkComponents.Empty();
    ChunkPages.Empty();
    DynamicComponentMap.Empty();
    OpenChunkPages.Empty();
    InstanceSlots.Empty();
    DirtyPages.Empty();
    if (IsValid(MeshComponent))
    {
        MeshComponent->ClearInstances();
        for (int32 Index = 0; Index < MeshComponent->GetNumMaterials(); ++Index)
        {
            MeshComponent->SetMaterial(Index, nullptr);
        }
        MeshComponent->SetStaticMesh(nullptr);
        MeshComponent->EmptyOverrideMaterials();
        MeshComponent->SetPhysMaterialOverride(nullptr);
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
