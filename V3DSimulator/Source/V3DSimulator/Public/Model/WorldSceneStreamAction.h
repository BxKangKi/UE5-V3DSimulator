// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file WorldSceneStreamAction.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "System/WorldGeneratedStaticMeshContext.h"
#include "System/V3DMeshLoadRecovery.h"
#include "Model/ModelData.h"
#include "Model/WorldSceneStreamTypes.h"
#include "glTFRuntimeAsset.h"
#include "WorldSceneStreamAction.generated.h"

class AStaticActor;
class AInstancedMeshActor;
class UMaterialDefaultRuntimeCache;
class UStaticMesh;
class UInstancedStaticMeshComponent;
class UBoxComponent;
class UShapeComponent;
class ULightComponent;
class AWaterActor;
class UWorld;
class UWorldBakedModelAsset;
struct FWorldSceneStreamPlan;

struct FWorldSceneUnavailableRegion
{
    FName NodeName = NAME_None;
    FBox WorldBounds = FBox(ForceInit);
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(
    FWorldSceneStreamCompleted,
    const FWorldSceneStreamResult&, Result);

DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(
    FWorldSceneStreamProgress,
    FName, GroupName,
    float, Progress);

UCLASS()
class V3DSIMULATOR_API UWorldSceneStreamAction : public UObject
{
    GENERATED_BODY()

public:
    UPROPERTY(BlueprintAssignable)
    FWorldSceneStreamCompleted Completed;

    UPROPERTY(BlueprintAssignable)
    FWorldSceneStreamProgress Progress;

    UFUNCTION(BlueprintCallable, meta = (WorldContext = "WorldContextObject"))
    static UWorldSceneStreamAction *StreamAsync(
        UObject *WorldContextObject,
        AStaticActor *Actor,
        AInstancedMeshActor *InMeshActor,
        const FVector &InPlayerLocation,
        const FglTFRuntimeStaticMeshConfig &StaticMeshConfig,
        int32 InChunkSize = 256,
        bool bInRenderOnly = false,
        bool bInWaterGroup = false,
        float InUnloadDistanceMultiplier = 1.0f);

    /** Native multi-observer variant used while a destination is preloaded before teleport/spawn. */
    static UWorldSceneStreamAction* StreamAsyncForObservers(
        UObject* WorldContextObject,
        AStaticActor* Actor,
        AInstancedMeshActor* InMeshActor,
        const TArray<FVector>& InObserverLocations,
        const FglTFRuntimeStaticMeshConfig& StaticMeshConfig,
        int32 InChunkSize = 256,
        bool bInRenderOnly = false,
        bool bInWaterGroup = false,
        float InUnloadDistanceMultiplier = 1.0f);

    UFUNCTION(BlueprintCallable, Category="World Streaming")
    void Activate();

    void CancelAndRelease();
    bool IsFinished() const { return bAbortRequested; }

private:
    friend class FV3DSceneActionLifetimeTest;
    friend class FV3DSceneCellAdmissionTest;
    friend class FV3DSceneFailureDiagnosticTest;
    friend class FV3DSceneMeshFallbackTest;
    friend class FV3DSceneWaterReentrancyTest;

    UPROPERTY()
    TObjectPtr<UObject> WorldContextObject;

    /** Shared GC guard retained until all native glTFRuntime callbacks have drained. */
    UPROPERTY(Transient)
    TObjectPtr<UMaterialDefaultRuntimeCache> MaterialReferenceGuard;

    /** World-aware outer retained for every static mesh build owned by this action. */
    UPROPERTY(Transient)
    TObjectPtr<UWorldGeneratedStaticMeshContext> GeneratedMeshWorldContext;
    UPROPERTY()
    TMap<FName, FModelNodeData> NodeMap;
    UPROPERTY()
    TMap<FName, FWaterStreamNodeData> WaterNodeMap;
    UPROPERTY()
    TMap<FName, FModelMeshData> MeshMap;
    UPROPERTY()
    TSet<FName> LoadedWaterNodes;
    UPROPERTY()
    TSubclassOf<AWaterActor> WaterClass;

    UPROPERTY()
    TMap<FName, TObjectPtr<AWaterActor>> WaterActorMap;

    UPROPERTY()
    TObjectPtr<UMaterialInterface> DecalLight;
    UPROPERTY()
    TArray<FName> PendingLoadNodes;
    UPROPERTY()
    TArray<FName> PendingUnloadNodes;
    // Built once by the planning worker; names are retired as unload slices consume them.
    TSet<FName> PendingUnloadNodeSet;
    UPROPERTY()
    TArray<FName> PendingLoadWaterNodes;
    UPROPERTY()
    TArray<FName> PendingUnloadWaterNodes;
    UPROPERTY()
    TObjectPtr<UWorldBakedModelAsset> Asset;
    UPROPERTY()
    TObjectPtr<AStaticActor> OwnerActor;
    UPROPERTY()
    TObjectPtr<AInstancedMeshActor> MeshActor;
    // Actions are single-use; duplicate activation must never discard an active native build.
    bool bActivated = false;
    bool bIsLoading = false;
    bool bAbortRequested = false;
    bool bStaticMeshLoadInFlight = false;
    bool bWaitingForMeshCallback = false;
    double TreeWaitStartedAt = 0.0;
    bool bForcedTreeBuild = false;
    bool bPreparationInFlight = false;
    uint32 PreparationSerial = 0;
    TSharedPtr<FThreadSafeCounter, ESPMode::ThreadSafe> PreparationCancellation;

    bool bRenderOnly = false;
    FName GroupName = NAME_None;
    bool bWaterGroup = false;
    bool bGroupFailed = false;
    bool bMeshPayloadUnavailable = false;
    bool bRetryMeshLoadPending = false;
    FV3DMeshLoadRecovery MeshLoadRecovery;
    FString FailureStage;
    FString FailureReason;
    FName FailedNode;
    FName FailedMesh;
    FName CurrentLoadingNode;
    FName CurrentLoadingMesh;

    TArray<FWorldSceneUnavailableRegion> PendingUnavailableRegions;
    int32 CurrentUnavailableRegionIndex = 0;

    int32 CurrentLoadIndex;
    int32 CurrentUnloadIndex;
    int32 CurrentLoadWaterIndex = 0;
    int32 CurrentUnloadWaterIndex = 0;
    int32 ChunkSize;
    /** Game-thread work cap for one ProcessChunk pass; derived from render-distance quality. */
    float FrameTimeBudgetMs = 1.5f;
    /** All model/water nodes evaluated this pass, including no-op and sanitized nodes. */
    int32 TotalOperationCount = 0;
    /** Nodes that require no UObject work still advance as progress-only work over several ticks. */
    int32 TotalSkippedOperationCount = 0;
    int32 CurrentSkippedOperationIndex = 0;
    int32 SkippedProgressChunkSize = 1;

    FTimerHandle ProcessTimerHandle;
    FglTFRuntimeStaticMeshConfig StaticMeshConfig;
    TArray<FVector> ObserverLocations;
    TArray<FVector> CurrentRenderObservers;
    FTransform CurrentRenderOwnerTransform = FTransform::Identity;
    double CurrentMaxRenderDistanceCm = 819200.0;
    float Distance;
    float PlanningWorldRadius = 102400.0f;
    double MaxRenderDistanceCm = 819200.0;
    float UnloadDistanceMultiplier = 1.0f;

    UFUNCTION()
    void SetStaticMesh(UStaticMesh *StaticMesh);

    void ProcessChunk();
    void StartInstanceBatchPreparation();
    int32 ApplyInstanceBatch(int32 MaxCount);
    TArray<FWorldPreparedInstance> PreparedInstances;
    int32 PreparedInstanceOffset = 0;
    FTransform PreparedActorTransform = FTransform::Identity;
    bool bInstancePreparationInFlight = false;
    void StartStreamPlanAsync();
    void ApplyPreparedPlan(FWorldSceneStreamPlan&& Plan, uint32 Serial);
    void AbortAndRelease(UStaticMesh* OrphanedMesh = nullptr);
    void ResetLoadState();
    void FailGroup(const TCHAR* Stage, const FString& Reason, FName Node = NAME_None,
        FName Mesh = NAME_None, bool bPayloadUnavailable = false);
    void LoadStaticMeshAsync(FName Name);
    void AddTransform(FName Name);
    void ProcessUnloadNode(FName Name);
    bool ProcessLoadNode(FName Name);
    void RefreshRenderRangeSnapshot();
    bool IsNodeWithinCurrentRenderRange(const FName& Name) const;
    bool IsWaterWithinCurrentRenderRange(const FWaterStreamNodeData& Water) const;
    void ProcessUnloadWaterNode(FName Name);
    void ProcessLoadWaterNode(FName Name);

    void SpawnStreamComponents(FName NodeName, const FModelNodeData &NodeInfo, const FMeshData &Data);
    void DestroyStreamComponents(FName NodeName);
    void BroadcastProgress();
    void ReleaseActionReferences();
};
