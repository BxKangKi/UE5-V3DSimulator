// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file WorldSceneStreamingSubsystem.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "Model/ModelData.h"
#include "System/V3DStreamingEvaluation.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "TimerManager.h"
#include "WorldSceneStreamingSubsystem.generated.h"

class AActor;
class ACharacterController;
class AStaticActor;

/**
 * A scene row copied from the small .v3d root directory.
 *
 * This is intentionally metadata-only: keeping these rows resident is cheap, while the large
 * decoded .dat ranges stay on disk until EnsureSceneActor decides that the player is close enough.
 */
struct FWorldSceneStreamRecord
{
    FGuid UUID;
    FString RuntimeReference;
    FModelData Bounds;
    bool bHasGravityField = false;
};

/** Immutable character selector. The runtime reference is a v3d:// UUID, never a file path. */
struct FWorldCharacterStreamRecord
{
    FGuid UUID;
    FString RuntimeReference;
    FString Name;
    FString DisplayName;
    bool bIsPlayer = true;
};

struct FWorldPlayerCharacterInfo
{
    FString Id;
    FString Name;
    FString DisplayName;
    bool bIsCurrent = false;
};

/**
 * Distance streamer for static scene models and the selected player character.
 *
 * All discovery comes from UModelDatabaseSubsystem's already-open .v3d directory. This class
 * never scans project authoring files, never opens a source GLB, and never maintains a second metadata cache.
 * A scene actor is created only inside its coarse archive bounds; AStaticActor then range-reads that
 * model's detailed metadata and requested decoded .dat members through the shared archive reader.
 */
UCLASS()
class V3DSIMULATOR_API UWorldSceneStreamingSubsystem final : public UGameInstanceSubsystem
{
    GENERATED_BODY()

public:
    static UWorldSceneStreamingSubsystem* Get(UObject* WorldContextObject);

    virtual void Deinitialize() override;

    void StartWorldStreaming(
        AActor* InOwnerActor,
        const FString& InWorldRoot,
        const FString& InInitialPlayerName,
        bool bInRenderOnlyStreaming = false);
    void StopWorldStreaming();

    bool AreInitialModelsReady() const;
    bool IsInitialWorldReady();
    bool IsPlayerLoaded() const;
    bool IsPlayerActivated() const { return bPlayerActivated; }
    /** Gates initial player character loading until Static meshes (Phase 1) and Dynamic actors (Phase 2) finish. */
    void SetAllowInitialPlayerLoad(bool bAllow);
    bool IsInitialPlayerLoadAllowed() const { return bAllowInitialPlayerLoad; }
    float GetLoadingStatus() const;
    /** Read-only diagnostics; does not start loads or change readiness. */
    FString DescribeStartupWait() const;

    /** Preloads a destination without moving the player; current and destination areas may coexist. */
    void SetPriorityStreamingFocus(const FVector& WorldLocation);
    void ClearPriorityStreamingFocus();
    bool IsLocationReady(const FVector& WorldLocation) const;

    /** Resolves the coarse built-world vertical range intersecting WorldLocation.XY. */
    bool GetVerticalBoundsAtXY(const FVector& WorldLocation, double& OutMinZ, double& OutMaxZ) const;

    /** Primary streaming observer. Priority preload focus wins while one is active. */
    FVector GetStreamingLocation() const;
    /** All active observers, with the priority preload target first and the live player retained. */
    void GetStreamingObserverLocations(TArray<FVector>& OutLocations) const;

    UFUNCTION(BlueprintCallable, Category="World|Streaming|Player")
    bool CycleNextPlayerCharacter(bool bIgnoreSwitchPolicy = false);

    UFUNCTION(BlueprintCallable, Category="World|Streaming|Player")
    bool SwitchToPlayerCharacter(const FString& Selector, bool bIgnoreSwitchPolicy = true);

    UFUNCTION(BlueprintPure, Category="World|Streaming|Player")
    bool IsPlayerSwitchingAllowed() const;

    UFUNCTION(BlueprintPure, Category="World|Streaming|Player")
    FString GetCurrentPlayerCharacterId() const;

    TArray<FWorldPlayerCharacterInfo> GetPlayableCharacters() const;

    /** Mutates game-thread-owned streaming state. Worker-thread calls are rejected. */
    void SetRenderOnlyStreaming(bool bInRenderOnlyStreaming);
    bool IsRenderOnlyStreaming() const;

    /** Re-applies the automatic streaming profile after ViewDistanceQuality changes. */
    void RefreshStreamingQuality();

    /** True only while this persistent GameInstance subsystem belongs to World. */
    bool IsActiveForWorld(const UWorld* World) const;

    /**
     * Reports a terminal startup rejection without exposing mutable streamer state.
     * GameManager uses this to stop its next-tick loading poll instead of waiting forever.
     */
    bool HasStartupFailed() const;

private:
    UPROPERTY()
    TObjectPtr<AActor> OwnerActor;

    /** Strong references exist only for scenes currently inside the streaming radius. */
    UPROPERTY()
    TMap<FString, TObjectPtr<AStaticActor>> ActiveSceneActors;

    TArray<FWorldSceneStreamRecord> SceneRecords;
    // One immutable view plan reused by startup bursts; no actor/UObject references on workers.
    FV3DStreamingEvaluation SceneEvaluation;
    TArray<int32> SceneLoadOrder;
    TMap<FString, int32> SceneRecordIndices;
    int32 SceneLoadCursor = 0;
    TArray<uint8> SceneUnloadRange;
    TArray<FWorldCharacterStreamRecord> CharacterRecords;
    TSet<FString> FailedCharacterReferences;

    FString WorldRoot;
    FString InitialPlayerName;
    FString DefaultPlayerCharacter;
    bool bAllowPlayerSwitching = true;
    FString CurrentCharacterReference;
    FString PendingCharacterReference;
    int32 CurrentCharacterIndex = INDEX_NONE;
    int32 PendingCharacterIndex = INDEX_NONE;

    uint64 StreamingGeneration = 0;
    // UObject construction and teardown can invoke Blueprint callbacks that re-enter streaming.
    bool bUpdatingStreaming = false;
    bool bStoppingStreaming = false;
    bool bActive = false;
    bool bStartupFailed = false;
    bool bInitialScenePassComplete = false;
    bool bInitialPlayerLoadStarted = false;
    bool bAllowInitialPlayerLoad = false;
    bool bInitialPlayerLoadComplete = false;
    bool bWaitingForPlayerLoad = false;
    bool bPendingPlayerIsInitialLoad = false;
    bool bPlayerActivated = false;
    bool bRenderOnlyStreaming = false;
    bool bInitialBurstUpdateQueued = false;
    bool bHasPriorityStreamingFocus = false;
    FVector PriorityStreamingFocus = FVector::ZeroVector;

    TWeakObjectPtr<ACharacterController> ActivePlayerCharacter;
    double PlayerActorWaitStartedAt = 0.0;
    double PlayerLoadStartedAt = 0.0;
    double PlayerLoadLastProgressAt = 0.0;
    float LastPlayerLoadProgress = -1.0f;

    /** UI-only monotonic smoothing; it never delays actual archive reads or readiness. */
    mutable float LastReportedLoadingStatus = 0.0f;
    mutable uint64 LastLoadingProgressFrame = ~uint64(0);

    FTimerHandle TimerHandle_UpdateStreaming;
    FTimerHandle TimerHandle_WaitPlayer;

    void UpdateStreaming();
    void QueueInitialStreamingBurst();
    void RunInitialStreamingBurst();
    void ScheduleStreamingUpdates();
    FVector GetPlayerLocation() const;
    AStaticActor* EnsureSceneActor(const FWorldSceneStreamRecord& Record);
    void DestroySceneActor(const FString& RuntimeReference);

    void BeginInitialPlayerStreamingIfNeeded();
    void WaitForPlayerActor();
    void WaitForPlayerLoad();
    void ScheduleWaitForPlayerActor();
    void ScheduleWaitForPlayerLoad();
    bool ResolveInitialCharacterIndex();
    int32 FindPlayableCharacterBySelector(const FString& Selector) const;
    int32 FindNextLoadableCharacterIndex(int32 StartIndex) const;
    void RequestCharacterAtIndex(int32 CharacterIndex, bool bIsInitialLoad);
    void HandlePlayerLoadFailure(const FString& Reason);
    void CompletePlayerStreamingWithExistingCharacter(const FString& Reason);
    void ActivatePlayerIfWorldReady();
    void PersistCurrentPlayerSelection();
    ACharacterController* GetPlayerCharacter() const;
    void DeactivatePlayerCharacter();

    void ClearTimers();
    void WriteLogAsync(const FString& Message) const;
};
