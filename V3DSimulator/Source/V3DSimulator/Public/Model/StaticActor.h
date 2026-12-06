// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file StaticActor.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "HAL/ThreadSafeCounter.h"
#include "TimerManager.h"
#include "GameFramework/Actor.h"
#include "Model/ModelData.h"
#include "Model/WorldSceneStreamTypes.h"
#include "System/V3DStreamingEvaluation.h"
/** Native retry timing. A failed pass remains retryable even when the observer does not move. */
class FV3DStreamingRetrySchedule
{
public:
    void BeginAttempt() { bAttemptFailed = false; }

    void Fail(const double Now)
    {
        // A wave may contain many failed groups. Advance backoff once per attempt, not per node.
        if (bAttemptFailed) return;
        bAttemptFailed = true;
        RetryAfterSeconds = Now + NextDelaySeconds;
        NextDelaySeconds = NextDelaySeconds < 8.0 ? NextDelaySeconds * 2.0 : 8.0;
    }

    bool CanAttempt(const double Now) const { return Now >= RetryAfterSeconds; }
    bool HasFailedAttempt() const { return bAttemptFailed; }
    double GetRetryAfterSeconds() const { return RetryAfterSeconds; }
    void Reset() { *this = FV3DStreamingRetrySchedule(); }

private:
    double RetryAfterSeconds = 0.0;
    double NextDelaySeconds = 0.5;
    bool bAttemptFailed = false;
};
#include "System/V3DMeshLoadRecovery.h"
#include "glTFRuntimeParser.h"
#include "StaticActor.generated.h"

class AInstancedMeshActor;
class AWaterActor;
class FGWorldArchiveReader;
class UGameUpdateSubSystem;
class UMaterialInterface;
class USceneComponent;
class UWorldBakedModelAsset;
class UWorldSceneStreamAction;
struct FGWorldModelMetadata;
struct FGWorldModelManifest;

/**
 * Runtime representation of one Static model stored in the active .v3d.
 *
 * This actor has no filename-loading or source-build mode. Init accepts only a v3d:// UUID,
 * range-reads baked metadata, and schedules independently stored mesh/material/texture .dat
 * members as the player moves. Source GLBs are owned exclusively by UProjectSourceModelBuilder.
 */
UCLASS()
class V3DSIMULATOR_API AStaticActor : public AActor
{
    GENERATED_BODY()

public:
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Gravity")
    TObjectPtr<class UGravityFieldComponent> GravityField;

    AStaticActor();

    /** Assigns the immutable v3d:// model reference before FinishSpawning for WorldStream use. */
    void Init(const FString& ModelReference);

    /** Loads a placeable Static model. Uses the same immutable .v3d payload as WorldStream. */
    UFUNCTION(BlueprintCallable, Category="Static")
    bool LoadStatic(const FString& InModelReference, const FString& InObjectName);

    UFUNCTION(BlueprintPure, Category="Static")
    FString GetObjectName() const { return ObjectName; }

    UFUNCTION(BlueprintPure, Category="Static")
    FString GetBaseName() const { return BaseName; }

    UFUNCTION(BlueprintPure, Category="World|Streaming")
    bool GetIsLoaded() const { return bIsLoaded; }

    UFUNCTION(BlueprintPure, Category="World|Streaming")
    FString GetModelReference() const { return ModelReference; }

    UFUNCTION(BlueprintPure, Category="World|Streaming")
    float GetLoadingStatus() const { return LoadingStatus; }
    /** Game-thread startup diagnostic; reports final tree work separately from node progress. */
    FString DescribeStreamingState() const;

    /** Readiness may complete with unavailable groups; expose that degraded state explicitly. */
    UFUNCTION(BlueprintPure, Category="World|Streaming")
    int32 GetUnavailableMeshGroupCount() const;

    UWorldBakedModelAsset* GetBakedAsset() const { return BakedAsset.Get(); }
    void ReleaseRuntimeResourcesForWorldExit();
    void SetRenderOnlyStreaming(bool bRenderOnly);
    bool IsRenderOnlyStreaming() const { return bRenderOnlyStreaming; }
    /** Immediately starts a fresh internal node-stream evaluation when an observer/focus changes. */
    void RequestStreamingRefresh();
    /** Exact destination readiness check independent of the actor's per-frame evaluation cycle. */
    bool IsLocationStreamingReady(const FVector& WorldLocation) const;

    const TMap<FName, FModelMeshData>& GetAllMeshMapRef() const { return AllMeshMap; }
    const TMap<FName, FWaterStreamNodeData>& GetWaterNodeMapRef() const { return WaterNodeMap; }
    const TSet<FName>& GetLoadedWaterNodesRef() const { return LoadedWaterNodes; }
    const TMap<FName, TObjectPtr<AWaterActor>>& GetWaterActorMapRef() const { return WaterActorMap; }
    UMaterialInterface* GetDecalLight() const { return DecalLight.Get(); }
    TSubclassOf<AWaterActor> GetWaterClass() const { return WaterClass; }

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="World|Streaming", meta=(ClampMin="1"))
    int32 ChunkSize = 256;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="World|Streaming", meta=(ClampMin="1.0"))
    float StreamDistance = 19.0f;


    UPROPERTY(Transient, BlueprintReadOnly, Category="World|Rendering")
    TObjectPtr<UMaterialInterface> DecalLight;

    UPROPERTY(Transient, BlueprintReadOnly, Category="World|Rendering")
    TSubclassOf<AWaterActor> WaterClass;

    UFUNCTION()
    void OnStreamProgress(FName GroupName, float Progress);

    UFUNCTION()
    void OnStreamCompleted(const FWorldSceneStreamResult& Result);

protected:
    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
    virtual void Destroyed() override;

private:
    friend class FV3DStaticStreamingSchedulingTest;
    friend class FV3DStaticStreamingRecoveryTest;
    friend class FV3DStaticMeshFailureIsolationTest;
    friend class FV3DSceneActionLifetimeTest;
    friend class UWorldSceneStreamAction;
    bool PreserveAbortedWaterState(const UWorldSceneStreamAction* Action, FWorldSceneStreamResult&& State);

    UPROPERTY(VisibleAnywhere)
    TObjectPtr<USceneComponent> Root;

    /** Lightweight .v3d facade. It contains node/range tables but no source bytes. */
    UPROPERTY(Transient)
    TObjectPtr<UWorldBakedModelAsset> BakedAsset;

    UPROPERTY(Transient)
    TMap<FName, TObjectPtr<UWorldSceneStreamAction>> ActiveStreamActions;

    UPROPERTY(Transient)
    TMap<FName, TObjectPtr<AInstancedMeshActor>> OwnedInstancedMeshActors;

    UPROPERTY(Transient)
    TMap<FName, FModelNodeData> AllNodeMap;

    UPROPERTY(Transient)
    TMap<FName, FModelMeshData> AllMeshMap;

    UPROPERTY(Transient)
    TMap<FName, FWaterStreamNodeData> WaterNodeMap;

    UPROPERTY(Transient)
    TSet<FName> LoadedWaterNodes;

    UPROPERTY(Transient)
    TMap<FName, TObjectPtr<AWaterActor>> WaterActorMap;

    /** Worker-prepared groups awaiting bounded game-thread actor construction. */
    TMap<FName, FInstancedMeshGroupInitData> PendingInstancedGroups;
    TArray<FName> PendingInstancedGroupNames;
    int32 PendingInstancedGroupIndex = 0;

    /** One streaming update is launched in bounded mesh-group batches to avoid a single-frame UObject burst. */
    TArray<FName> PendingStreamGroupNames;
    int32 PendingStreamGroupIndex = 0;
    bool bPendingWaterStream = false;

    UPROPERTY(Transient)
    FModelData ModelMetadata;

    TMap<FName, float> StreamGroupProgress;
    double StreamGroupProgressSum = 0.0;
    FString ModelReference;
    FString ObjectName;
    FString BaseName;
    uint64 MetadataRequestSerial = 0;
    /** Detached workers never inspect actor lifetime from their background thread. */
    TSharedPtr<FThreadSafeCounter, ESPMode::ThreadSafe> WorkCancellation;
    FTimerHandle StreamingBatchTimerHandle;
    bool bStreamingBatchQueued = false;
    int32 GameUpdateTickHandle = INDEX_NONE;
    float LoadingStatus = 0.0f;
    bool bIsLoaded = false;
    bool bAsyncLoading = false;
    double NextStreamingUpdateSeconds = 0.0;
    FV3DStreamingRetrySchedule StreamingRetry;
    /** Scoped to this metadata generation; healthy groups and other scene actors remain independent. */
    TMap<FName, FV3DMeshGroupRecovery> MeshGroupRecovery;
    bool IsMeshGroupUnavailable(FName GroupName) const;
    bool bReloadMetadataOnRetry = false;
    FV3DStreamingEvaluation StreamingEvaluation;
    bool bRenderOnlyStreaming = false;
    bool bHasModelMetadata = false;
    bool bIsDestroyed = false;
    bool bRuntimeResourcesReleased = false;

    void StartBuiltLoad();
    void RecordStreamingFailure();
    void RetryMetadataLoad();
    void LoadBuiltMetadataAsync(const FGuid& UUID);
    void OnBuiltMetadataLoaded(
        uint64 RequestSerial,
        const FString& ExpectedReference,
        const FGuid& UUID,
        const TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe>& Reader,
        bool bSuccess,
        FGWorldModelMetadata&& Metadata,
        FGWorldModelManifest&& Manifest,
        FString&& Error,
        const TArray<FString>& TerrainLayerNames);
    void CancelActiveStreamActions();
    void ReleaseStreamingResources();
    void RegisterGameUpdate();
    void UnregisterGameUpdate();
    void UpdateStreaming(float DeltaSeconds);
    void StartStreaming();
    FV3DStreamingEvaluationInputs GetStreamingEvaluationInputs() const;
    void SetStreamGroupProgress(FName GroupName, float Progress);
    void StartStreamingStep();
    void LaunchNextStreamingBatch();
    void QueueStreamingBatch();
    void FinishStreamingCycle();
    void BeginBuildInstancedMeshActors();
    void OnInstancedMeshGroupsPrepared(
        uint64 RequestSerial,
        const FString& ExpectedReference,
        TMap<FName, FInstancedMeshGroupInitData>&& Groups,
        int32 InvalidNodeCount);
    void BuildInstancedMeshActorsStep();
    void FinishBuildInstancedMeshActors();
    void PruneUnreferencedMeshMetadata();
    void ReleaseInstancedMeshActors();
    void WriteLogAsync(const FString& Message) const;
    FglTFRuntimeStaticMeshConfig BuildStreamingMeshConfig();
};
