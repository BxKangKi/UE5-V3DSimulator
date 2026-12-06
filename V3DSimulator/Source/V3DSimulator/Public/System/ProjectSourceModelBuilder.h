// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file ProjectSourceModelBuilder.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "Templates/Atomic.h"
#include "Containers/Ticker.h"
#include "System/WorldArchive.h"
#include "UObject/Object.h"
#include "ProjectSourceModelBuilder.generated.h"

class UglTFRuntimeAsset;
class UProjectSourceModelBuilder;
class UMaterialInterface;
class USkeleton;
class UTexture2D;
class FglTFRuntimeParser;
struct FglTFRuntimeConfig;
struct FglTFRuntimeMeshLOD;
namespace V3DSourceModelImport { class FSession; }

/** Native completion signal for one source model build. Always emitted on the game thread. */
DECLARE_MULTICAST_DELEGATE_TwoParams(
    FProjectSourceModelBuildFinished,
    UProjectSourceModelBuilder*,
    bool);

/**
 * One-shot build worker for a single authoring model.
 *
 * This object is the gameplay owner of the authoring model decoder. It asks
 * glTFRuntime to decode the document once, copies the resulting render data into the stable
 * FGWorldBaked* structures, and releases the parser before publishing its result. It never
 * spawns an actor and it cannot be used by the runtime v3d:// resolver.
 *
 * The project build coordinator owns this UObject through a UPROPERTY while work is active. Parser creation
 * happens on a worker thread; every UObject and glTFRuntime decode/finalization call happens on
 * the game thread under FV3DRuntimeSafety's process-wide gate.
 */
UCLASS(Transient)
class V3DSIMULATOR_API UProjectSourceModelBuilder final : public UObject
{
    GENERATED_BODY()

public:
    /** Starts a new one-shot build. DefinitionJson must be the already validated JSON snapshot. */
    bool Start(const FModelDefinition& InDefinition, const FString& InDefinitionJson, bool bInAutoDetectLinkedInstances);

    /** Supplies the authoritative registry skeleton used for Character ref-pose conversion. */
    void SetCharacterSkeletonOverride(USkeleton* InSkeleton)
    {
        CharacterSkeletonOverride = InSkeleton;
    }

    /** Cancels queued work and releases the source parser at the next safe native boundary. */
    void Cancel();

    float GetProgress() const { return ProgressValue; }
    const FString& GetError() const { return FailureReason; }
    const FString& GetSourcePath() const { return Definition.GlbPath; }
    int32 GetBuildTextureResolution() const { return Definition.BuildTextureResolution; }
    int32 GetBuildTerrainTextureResolution() const { return Definition.BuildTerrainTextureResolution; }

    /** Moves the completed build payload out without duplicating vertex or texture arrays. */
    FGWorldBuildModel TakeBuildModel();

    FProjectSourceModelBuildFinished OnFinished;

    virtual void BeginDestroy() override;

private:
    friend class FV3DSourceStreamingMetadataTest;
    UPROPERTY(Transient)
    TObjectPtr<UglTFRuntimeAsset> SourceAsset;

    /** Strong reflected references supplied by GameManagerSubSystem before Character build starts. */

    UPROPERTY(Transient)
    TObjectPtr<USkeleton> CharacterSkeletonOverride;

    FModelDefinition Definition;
    FString DefinitionJson;
    FGWorldBuildModel CompletedModel;
    FGWorldBakedModel BakedData;
    /** Optional blob import metadata lives only until the stable baked payload is complete. */
    TSharedPtr<V3DSourceModelImport::FSession> ImportSession;
    TMap<TWeakObjectPtr<UMaterialInterface>, int32> MaterialIds;
    TMap<TWeakObjectPtr<UTexture2D>, int32> TextureIds;
    TArray<FString> SourceMeshNames;
    /** Source mesh -> compact baked mesh index; INDEX_NONE means the payload is an ;INST-only alias. */
    TArray<int32> SourceToBakedMeshIndex;
    /** Per source node runtime mesh index. ;INST rows point at their canonical base/LOD payload. */
    TMap<int32, int32> NodeToBakedMeshIndex;
    TMap<int32, FVector> SourceMeshSizes;
    TMap<int32, TSet<int32>> SkinMeshIndices;
    /** Loaded from project project.json (bAutoDetectLinkedInstances). */
    bool bAutoDetectLinkedInstances = false;
    /** Node index -> canonical master base name for linked-mesh auto-instanced nodes. */
    TMap<int32, FName> AutoLinkedInstanceMasterBaseByNode;

    int64 SourceFileSize = -1;
    FDateTime SourceTimestamp;
    uint64 RequestGeneration = 0;
    int32 CurrentMeshIndex = 0;
    float ProgressValue = 0.0f;
    FString FailureReason;
    bool bRunning = false;
    bool bCancelled = false;
    bool bCompletionSent = false;
    TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> WorkerCancellation;

    void BeginParserLoad(uint64 Generation);
    void CompleteParserLoad(
        uint64 Generation,
        const TSharedPtr<FglTFRuntimeParser>& Parser,
        const FglTFRuntimeConfig& Config,
        const FString& Error);
    void BeginDecodedCapture();
    FTSTicker::FDelegateHandle NextMeshTicker;
    FTSTicker::FDelegateHandle ParserRetryTicker;
    void CaptureNextMesh();
    void CaptureNextMeshUnderGate();
    void CaptureSkinsAndMetadata();
    bool CaptureMeshBounds(
        int32 MeshIndex,
        const FglTFRuntimeMeshLOD& RuntimeLOD,
        FString& OutError);
    bool BuildMetadata(FGWorldModelMetadata& OutMetadata, FString& OutError) const;
    void Complete(bool bSuccess, const FString& Error = FString());
    void ReleaseSourceAsset();
    void ScheduleNextMesh();
};
