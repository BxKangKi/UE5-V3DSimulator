// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file InstancedMeshActor.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Model/ModelData.h"
#include "Model/WorldSceneStreamTypes.h"
#include "InstancedMeshActor.generated.h"

class UDecalComponent;
class UInstancedStaticMeshComponent;
class UHierarchicalInstancedStaticMeshComponent;
class UMaterialInterface;
class USceneComponent;
class UStaticMesh;

/**
 * One pre-created scene child actor for every unique GroupName.
 *
 * Node definitions are immutable after InitializeGroup(). Runtime instance slots and auxiliary
 * components are owned here, so concurrent stream actions never mutate another mesh group's state.
 */
UCLASS(NotBlueprintable, Transient)
class V3DSIMULATOR_API AInstancedMeshActor final : public AActor
{
    GENERATED_BODY()

public:
    AInstancedMeshActor();

    bool InitializeGroup(
        FName InGroupName,
        FInstancedMeshGroupInitData&& InData);

    FName GetGroupName() const { return GroupName; }
    double GetMaxNodeScale() const { return MaxNodeScale; }
    const FBox& GetNodeBounds() const { return NodeBounds; }
    bool HasAlwaysLoadedNodes() const
    {
        return GroupDefinitions.IsValid() && !GroupDefinitions->AlwaysLoadedNodeNames.IsEmpty();
    }
    const TMap<FName, FModelNodeData>& GetNodeMapRef() const;
    const TArray<FName>& GetReferencedMeshNames() const;
    /** Copies complete nearby 1024 m chunks and resident nodes for one stream pass. */
    void BuildStreamNodeSnapshot(
        const FVector& PlayerWorldLocation,
        const FTransform& OwnerWorldTransform,
        float WorldRadius,
        TMap<FName, FModelNodeData>& OutNodes) const;
    TSharedPtr<const FInstancedMeshGroupInitData, ESPMode::ThreadSafe> CaptureDefinitions() const { return GroupDefinitions; }
    /** Workers keep an immutable snapshot. A concurrent game-thread edit detaches the resident set. */
    TSharedPtr<const TSet<FName>, ESPMode::ThreadSafe> CaptureLoadedNodes() const { return LoadedNodes; }
    static void BuildNativeNodeSnapshot(const FInstancedMeshGroupInitData& Definitions,
        const TSet<FName>& Loaded, const FVector& Observer, const FTransform& OwnerTransform,
        float Radius, TMap<FName, FModelNodeData>& OutNodes,
        double MaxDistanceCm = 819200.0);
    static void BuildNativeNodeSnapshot(const FInstancedMeshGroupInitData& Definitions,
        const TSet<FName>& Loaded, TConstArrayView<FVector> Observers, const FTransform& OwnerTransform,
        float Radius, TMap<FName, FModelNodeData>& OutNodes, double MaxDistanceCm);
    bool HasLoadedNodes() const { return !LoadedNodes->IsEmpty(); }
    bool IsNodeLoaded(FName NodeName) const { return LoadedNodes->Contains(NodeName); }
    /** Game-thread snapshot used by pure worker-side stream planning. */
    void GetLoadedNodeSnapshot(TSet<FName>& OutLoadedNodes) const;
    UInstancedStaticMeshComponent* GetMeshComponent() const { return MeshComponent.Get(); }

    UInstancedStaticMeshComponent* AssignStaticMesh(UStaticMesh* Mesh);
    bool AddNodeInstance(FName NodeName, const FTransform& LocalTransform);
    /** Registers bounded arrays on GT; HISM tree construction remains asynchronous. */
    bool AddNodeInstances(TConstArrayView<FWorldPreparedInstance> Instances, TArray<FName>& OutAdded);
    void SetInstanceCullDistances(int32 Start, int32 End);
    bool RemoveNodeInstance(FName NodeName);
    /** Unloads an entire HISM cluster page in one shot instead of per-instance RemoveInstance churn. */
    bool UnloadWholeClusterPageForNode(FName NodeName, const TSet<FName>& PendingUnloadSet, TArray<FName>& OutRemovedNodes);
    /** Requests at most one async tree build per slice; retains deferred work until fully built. */
    bool FlushInstanceRenderUpdates(bool bFinalize = false);
    void ForceCompleteChunkTrees();
    bool CanMutateNode(FName NodeName) const;
    bool AreChunkTreesReady() const;

    bool HasDynamicComponents(FName NodeName) const;
    void StoreDynamicComponents(FName NodeName, FComponentGroup&& Group);
    void DestroyDynamicComponents(FName NodeName);

    void ReleaseRuntimeResources();

protected:
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
    virtual void Destroyed() override;

private:
    double MaxNodeScale = 1.0;
    FBox NodeBounds = FBox(ForceInit);
    UPROPERTY(VisibleAnywhere)
    TObjectPtr<USceneComponent> Root;

    /** Empty template holding the one shared mesh/material/collision configuration for all chunks. */
    UPROPERTY(VisibleAnywhere)
    TObjectPtr<UInstancedStaticMeshComponent> MeshComponent;

    // Native node tables contain no UObject references and remain alive through worker teardown.
    TSharedPtr<const FInstancedMeshGroupInitData, ESPMode::ThreadSafe> GroupDefinitions;
    TSharedPtr<TSet<FName>, ESPMode::ThreadSafe> LoadedNodes = MakeShared<TSet<FName>, ESPMode::ThreadSafe>();

    UPROPERTY(Transient)
    TMap<FName, FComponentGroup> DynamicComponentMap;

    FName GroupName = NAME_None;
    struct FInstanceSlot { FName Page; int32 Index = INDEX_NONE; bool bRegisteredRail = false; };
    struct FChunkPage { FIntVector Chunk; TArray<FName> Nodes; };
    UPROPERTY(Transient)
    TMap<FName, TObjectPtr<UHierarchicalInstancedStaticMeshComponent>> ChunkComponents;
    UPROPERTY(Transient)
    TObjectPtr<UMaterialInterface> CachedDecalMaterial = nullptr;
    UPROPERTY(Transient)
    TMap<FName, TObjectPtr<UDecalComponent>> DecalComponents;
    TMap<FName, FChunkPage> ChunkPages;
    TMap<FIntVector, FName> OpenChunkPages;
    TMap<FName, FInstanceSlot> InstanceSlots;
    TSet<FName> DirtyPages;
    int32 NextPageId = 0;
    UHierarchicalInstancedStaticMeshComponent* CreateChunkComponent(const FIntVector& Chunk, FName& OutPage, int32 InitialReserve = 16);
    void DestroyChunkComponent(FName Page);
    void DestroyAllDecalComponents();
    void PrepareLoadedNodesForWrite();
    void ForgetNode(FName NodeName);
    void ReleaseEmptyPages();
    bool bRuntimeResourcesReleased = false;
};
