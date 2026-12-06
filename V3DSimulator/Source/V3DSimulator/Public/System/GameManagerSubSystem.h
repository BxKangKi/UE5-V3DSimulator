// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file GameManagerSubSystem.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "Templates/Atomic.h"
#include "Engine/HitResult.h"
#include "GameFramework/Actor.h"
#include "Model/V3DMaterialAssetReferences.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "TimerManager.h"
#include "World/PlacementTypes.h"
#include "System/ProjectConfig.h"
#include "System/WorldArchive.h"
#include "GenericPlatform/GenericWindow.h"
#include "GameManagerSubSystem.generated.h"

struct FWorldRuntimeState;

class ADynamicActor;
class AVehiclePawn;
class AWeaponActor;
class UCameraComponent;
class UMaterialInterface;
class UMaterialDefaultRuntimeCache;
class UProceduralMeshComponent;
class USceneComponent;
class UWorldData;
class UPlayerData;
class UUserWidget;
class AWorldEnvManager;
class AStaticActor;
class UWorldSceneStreamingSubsystem;
class UProjectSourceModelBuilder;
class UGameSettings;
class UPostProcessComponent;
class AV3DSimulatorGameplayGameModeBase;
class UWorld;
class APlayerController;
struct FStreamableHandle;

UENUM(BlueprintType)
enum class EToolMode : uint8
{
    None = 0 UMETA(DisplayName="None"),
    PlaceStatic = 1 UMETA(DisplayName="Place Static"),
    PlaceVehicle = 2 UMETA(DisplayName="Place Vehicle"),
    Weapon = 3 UMETA(DisplayName="Weapon"),
    PlaceProp = 4 UMETA(DisplayName="Place Prop")
};

UENUM(BlueprintType)
enum class EPlayMode : uint8
{
    Creator UMETA(DisplayName="Creator Mode"),
    RealLife UMETA(DisplayName="Real Life Mode")
};

UENUM(BlueprintType)
enum class EToolbarItemKind : uint8
{
    None = 0 UMETA(DisplayName="None"),
    Static = 1 UMETA(DisplayName="Static"),
    Weapon = 2 UMETA(DisplayName="Weapon"),
    Vehicle = 3 UMETA(DisplayName="Vehicle"),
    Prop = 4 UMETA(DisplayName="Prop")
};

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FToolbarItem
{
    GENERATED_BODY()

    UPROPERTY(Transient)
    EToolbarItemKind Kind = EToolbarItemKind::None;

    UPROPERTY(Transient)
    FString DisplayName;

    UPROPERTY(Transient)
    FString ModelReference;

    UPROPERTY(Transient)
    int32 ModelIndex = INDEX_NONE;

    /** Optional icon image path relative to project resources/ (e.g. resources/icons/Item.png). */
    UPROPERTY(Transient)
    FString IconPath;

    UPROPERTY(Transient)
    bool bAvailable = false;
};

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FSurvivalInventorySlot
{
    GENERATED_BODY()

    UPROPERTY(Transient)
    FToolbarItem Item;

    UPROPERTY(Transient)
    int32 Count = 0;

    bool IsEmpty() const
    {
        return Count <= 0 || Item.Kind == EToolbarItemKind::None || Item.ModelReference.IsEmpty();
    }
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE(FGameStateChanged);
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FToolbarChanged);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FGameMessageChanged, const FString&, Message);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FItemListWindowChanged, bool, bOpen);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FProjectBuildProgress, float, Progress);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FProjectBuildCompleted, bool, bSuccess, const FString&, Message);

UCLASS(Blueprintable, BlueprintType)
class V3DSIMULATOR_API UGameManagerSubSystem : public UGameInstanceSubsystem
{
    GENERATED_BODY()

public:
    void RequestWorldStateSave() { SaveWorldDataDelayed(); }
    UGameManagerSubSystem();

    /** GC-visible copy of the active manager's Static actor class; used by the distance streamer. */
    UPROPERTY(Transient, BlueprintReadOnly, Category="Game|Classes")
    TSubclassOf<AStaticActor> StaticActorClass;

    /** Validated external folder actually used by startup. Empty means no valid selection. */
    UFUNCTION(BlueprintPure, Category="Game|World")
    FString GetSelectedWorldRootPath() const { return GetWorldRootPath(); }

    bool IsActiveGameMode(const AV3DSimulatorGameplayGameModeBase* GameMode) const;

    virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
    virtual void Initialize(FSubsystemCollectionBase& Collection) override;
    virtual void Deinitialize() override;

    static UGameManagerSubSystem* GetSubSystem(UWorld* InWorld);
    static UGameManagerSubSystem* GetSubSystem(AActor* InActor);
    static UGameManagerSubSystem* GetSubSystem(const UObject* WorldContextObject);
    UFUNCTION(BlueprintPure, Category="Game", meta=(WorldContext="WorldContextObject"))
    static UGameManagerSubSystem* FindGameManager(const UObject* WorldContextObject);

    /**
     * Returns the single resolved material set owned by the game system. The returned reference is
     * valid for the current game-thread call and remains GC-safe because every UObject is held by a
     * UPROPERTY on this subsystem. Missing/invalid assets produce an empty set rather than a crash.
     */
    const FV3DMaterialAssetReferences& GetMaterialDefaultReferences();

    /**
     * Returns the shared request-lifetime GC guard used by asynchronous glTFRuntime operations.
     * Call only on the game thread. The returned object may outlive the active world when a native
     * callback is still draining, but it never retains actors, worlds, parsers, or components.
     */
    UMaterialDefaultRuntimeCache* AcquireMaterialDefaultReferenceGuard();

    UFUNCTION(BlueprintPure, Category="Game|Assets")
    bool IsMaterialDefaultAssetReady() const { return bMaterialDefaultAssetResolved; }

    // Returns gameplay to the single MainWorld and asks MainGameMode to show world selection after travel.
    UFUNCTION(BlueprintCallable, Category="Game|Lifecycle", meta=(WorldContext="WorldContextObject"))
    static void OpenWorldSelectionScreen(const UObject* WorldContextObject, TSoftObjectPtr<UWorld> MainWorld);

    /** Native request path used by pause UI. True means this or an equivalent duplicate request owns travel. */
    static bool TryOpenWorldSelectionScreen(const UObject* WorldContextObject, TSoftObjectPtr<UWorld> MainWorld);

    /** Rolls back an accepted request when OpenLevel fails and the gameplay world remains active. */
    void CancelWorldSelectionMenuTravel();

    UFUNCTION(BlueprintCallable, Category="Game|Lifecycle")
    void StartGameplaySession(AV3DSimulatorGameplayGameModeBase* InGameMode);

    /** Client-side render/session initialization. GameMode exists only on authority, so clients use their PlayerController as lifetime owner. */
    void StartClientGameplaySession(APlayerController* InOwnerController);

    /** Stops the active session. A non-null requester may stop only the session it owns. */
    void StopGameplaySession(
        const EEndPlayReason::Type EndPlayReason,
        const AV3DSimulatorGameplayGameModeBase* RequestingGameMode = nullptr);
    void UpdateGameManager(float DeltaSeconds);
    void ApplyGameModeConfig(const AV3DSimulatorGameplayGameModeBase* InGameMode);

    UFUNCTION(BlueprintCallable, Category="Game|Settings")
    void SaveSettings();
    UFUNCTION(BlueprintCallable, Category="Game|Settings")
    void UpdateSettings();
    UFUNCTION(BlueprintCallable, Category="Game|Pause")
    void TogglePause();
    UFUNCTION(BlueprintCallable, Category="Game|Pause")
    void SetGamePaused(bool bPaused);

    /** Registers or replaces the loading widget. Missing UI is created automatically from the central registry. */
    UFUNCTION(BlueprintCallable, Category="Game|Loading")
    void SetLoadingWidget(UUserWidget* InWidget);

    bool HasLoadingWidget() const;

    UFUNCTION(BlueprintCallable, Category="Game|Loading")
    void SetWorldLoading(bool bLoading);
    UFUNCTION(BlueprintPure, Category="Game|Loading")
    bool IsWorldLoading() const { return bIsWorldLoading; }

    /**
     * Registers the active character. During initial world-state restoration this also completes the one-shot
     * saved-transform/PlayerStart handshake; later pawn replacements only update the reference.
     */
    void SetPlayerActor(AActor* Actor);
    /** Reasserts a saved initial view rotation after GameMode finishes possessing the first player. */
    void ApplyPendingInitialPlayerControlRotation(APlayerController* Controller);
    void SetCameraComponent(USceneComponent* InCamera);
    void SetGameSettings(UGameSettings* Settings) { GameSettings = Settings; }
    void SetWorldData(UWorldData* Data) { CurrentWorldData = Data; }
    /**
     * Stores a direct child key beneath WorldsRoot. Empty input deliberately clears the hand-off;
     * malformed input is rejected so URL/replication data can never become an arbitrary path.
     */
    UFUNCTION(BlueprintCallable, Category="Game|World")
    void SetCurrentWorldName(FString Name);
    /**
     * Canonical validator shared by menu travel, replicated state, and destination initialization.
     * Set bRequireExistingDirectory only at the point where a world is about to be opened.
     */
    static bool TryNormalizeWorldFolderName(
        const FString& Candidate,
        FString& OutNormalized,
        bool bRequireExistingDirectory = false);
    /** Accepts runtime location updates only from the registered primary player actor. */
    void SetPlayerLocation(const FVector& Location, const AActor* SourceActor);
    void SetPostProcess(UPostProcessComponent* InPostProcess) { PostProcess = InPostProcess; }
    template <typename T> T* GetPlayerActor() const { return Cast<T>(PlayerActor.Get()); }
    template <typename T> T* GetCameraComponent() const { return Cast<T>(CurrentCamera.Get()); }
    UFUNCTION(BlueprintPure, Category="SettingData")
    UGameSettings* GetGameSettings() const { return GameSettings.Get(); }
    FVector GetPlayerLocation() const;
    FVector GetCameraLocation() const { return IsValid(CurrentCamera.Get()) ? CurrentCamera->GetComponentLocation() : FVector::ZeroVector; }
    bool GetGamePaused() const { return bIsGamePaused; }
    UWorldData* GetWorldData() const { return CurrentWorldData.Get(); }
    FString GetRuntimeProjectJsonString() const;
    bool ApplyRuntimeProjectConfig(const TSharedPtr<FJsonObject>& ProjectJson, FString& OutError);

    /** Authority-side command helpers shared by console and the future chat command path. */
    bool SetWorldTimeSeconds(double Seconds);
    bool AddWorldTimeSeconds(double DeltaSeconds);
    bool SetWorldDay(double DayNumber);
    UFUNCTION(BlueprintPure, Category="Game|Player")
    UPlayerData* GetPlayerData() const { return ActivePlayerData.Get(); }
    FString GetActivePlayerId() const { return ActivePlayerId.IsEmpty() ? FString(TEXT("Player")) : ActivePlayerId; }
    /** Applies survival-mode (EPlayMode::RealLife) impact damage authoritatively and updates the player's HUD. */
    bool ApplyPlayerImpactDamage(AActor* TargetActor, float DamageAmount);
    /** Returns the active world's configured maximum player health (falls back to 100.0). */
    UFUNCTION(BlueprintPure, Category="Game|Player")
    float GetActivePlayerMaxHealth() const;
    UFUNCTION(BlueprintPure, Category="Game|Weapon")
    AWeaponActor* GetEquippedWeaponActor() const { return EquippedWeapon.Get(); }
    UFUNCTION(BlueprintPure, Category="Game|Level")
    bool AreCheatsEnabledForCurrentLevel() const { return bCurrentLevelCheatsEnabled; }
    /** Game rule: whether Creative (Creator) mode characters can transition into ragdoll. */
    UFUNCTION(BlueprintPure, Category="Game|Rules")
    bool IsCreativeRagdollEnabled() const { return bCreativeRagdollEnabled; }
    UFUNCTION(BlueprintCallable, Category="Game|Rules")
    bool SetCreativeRagdollEnabled(bool bEnabled);
    FString GetCurrentWorldName() const { return CurrentWorldName; }
    static void ToggleFullscreen();

    /** Restores fullscreen mode if OS/level travel dropped the window back to Windowed. */
    void RestoreFullscreenAfterMenuTravelIfNeeded(bool bClearAfterCheck = false);
    void SetLoadingStatus(float InValue) { LoadingStatus = FMath::Clamp(InValue, 0.0f, 1.0f); }
    UFUNCTION(BlueprintCallable, Category="Game|Loading")
    float GetLoadingStatus() const { return LoadingStatus; }
    UFUNCTION(BlueprintPure, Category="Game|Debug")
    FString GetDebugText();

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    void SelectPreviousStatic();

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    void SelectNextStatic();

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    void SelectStaticPlacementTool();

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    void SelectVehicleTool();

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    void SelectPreviousWeapon();

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    void SelectNextWeapon();

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    void EquipCurrentWeapon();

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    void UnequipCurrentWeapon();

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    void ToggleSnap();

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    void SetSnapEnabled(bool bEnabled);

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    void SetGridSize(float NewGridSize);

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    void ToggleFirstPerson();

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    bool SaveScene();

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    bool LoadSavedScene();

    /** Called by the chunk streamer after a UUID-backed Static/Dynamic object is instantiated. */
    void TrackStreamedWorldObject(AActor* Actor);

    /** Creates Projects/<Name>/project.json and Projects/<Name>/resources/. */
    UFUNCTION(BlueprintCallable, Category="Game|Projects")
    bool CreateProject(const FString& ProjectName, EV3DSimulatorProjectType ProjectType);

    /** Scans Projects/<Project>/resources recursively and publishes either a World .v3d or Resources/<Project>.v3d. */
    UFUNCTION(BlueprintCallable, Category="Game|Projects")
    bool BuildProjectByName(const FString& ProjectName);

    /** Cancels an active project build and notifies BuildStatusWidget listeners. */
    UFUNCTION(BlueprintCallable, Category="Game|Projects")
    void CancelProjectBuild();

    UFUNCTION(BlueprintPure, Category="Game|Projects")
    static FString GetProjectsRootPath();

    /** Returns the top-level built resource-pack repository: V3DSimulator/Resources. */
    UFUNCTION(BlueprintPure, Category="Game|Projects")
    static FString GetResourcesRootPath();

    /** Returns valid Projects/<Folder>/project.json projects and ensures each resources/ folder exists. */
    UFUNCTION(BlueprintCallable, Category="Game|Projects")
    void GetProjectSummaries(TArray<FV3DSimulatorProjectSummary>& OutProjects) const;


    UFUNCTION(BlueprintCallable, Category="Game|Projects")
    bool GetProjectConfigurationByName(
        const FString& ProjectName,
        EV3DSimulatorProjectType& OutProjectType,
        bool& bOutAllowProjectAssets,
        FString& OutDisplayName) const;

    UFUNCTION(BlueprintCallable, Category="Game|Projects")
    bool SetProjectTypeByName(const FString& ProjectName, EV3DSimulatorProjectType ProjectType);

    UFUNCTION(BlueprintCallable, Category="Game|Projects")
    bool SetWorldProjectAssetsAllowedByName(const FString& ProjectName, bool bAllowed);

    /** Atomically builds the active project into .v3d (World) or .v3d (asset project). */
    UFUNCTION(BlueprintCallable, Category="Game|Project Build")
    void BuildActiveProjectArchive();

    /** Includes project validation/indexing before the source-model bake flag becomes true. */
    UFUNCTION(BlueprintPure, Category="Game|Project Build")
    bool IsProjectBuildInProgress() const
    {
        return ProjectBuild.bInProgress || ProjectBuild.bCommitInFlight || !ProjectBuild.Root.IsEmpty();
    }

    UFUNCTION(BlueprintPure, Category="Game|Project Build")
    float GetProjectBuildProgress() const { return ProjectBuild.Progress; }

    UFUNCTION(BlueprintPure, Category="Game|Project Build")
    int32 GetProjectBuildTotalModels() const { return ProjectBuild.TotalModels; }

    UFUNCTION(BlueprintPure, Category="Game|Project Build")
    int32 GetProjectBuildCompletedModels() const { return ProjectBuild.CompletedModels; }

    /** Updates the selected player runtime record and persists it to WorldName.dat. */
    UFUNCTION(BlueprintCallable, Category="Game|World Data")
    void SetSelectedPlayerForRuntime(const FString& PlayerId);

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    void RefreshAssetLists();

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    void SetCurrentToolMode(EToolMode NewMode);

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    bool SetCurrentStaticIndex(int32 NewIndex);

    UFUNCTION(BlueprintCallable, Category="Game|UI Actions")
    bool SetCurrentWeaponIndex(int32 NewIndex);

    /** Left mouse pressed. Executes the selected placement/equipment action once. */
    UFUNCTION(BlueprintCallable, Category="Game|Input")
    void InputPrimaryPressed();

    /** Secondary action endpoint retained for project input mappings. */
    UFUNCTION(BlueprintCallable, Category="Game|Input")
    void InputSecondaryAction();

    /** Returns true while right-click placement aiming is active for placing items. */
    UFUNCTION(BlueprintPure, Category="Game|Placement")
    bool IsPlacementAimActive() const { return bPlacementAimActive; }

    UFUNCTION(BlueprintCallable, Category="Game|Placement")
    void SetPlacementAimActive(bool bActive);

    UFUNCTION(BlueprintCallable, Category="Game|Placement")
    void TogglePlacementAim();

    UFUNCTION(BlueprintCallable, Category="Game|Input")
    void InputInteractAction();

    UFUNCTION(BlueprintCallable, Category="Game|Input")
    void InputToggleFirstPersonAction();

    UFUNCTION(BlueprintCallable, Category="Game|Input")
    void InputToolbarScrollAction(float ScrollValue);

    UFUNCTION(BlueprintCallable, Category="Game|Input")
    void InputToggleItemListAction();

    UFUNCTION(BlueprintCallable, Category="Game|Input")
    void InputToggleSnapModeAction();

    /** Optional vehicle input path. X = steering, Y = throttle. */
    UFUNCTION(BlueprintCallable, Category="Game|Input")
    void InputVehicleMoveAction(const FVector2D& MoveValue);

    UFUNCTION(BlueprintCallable, Category="Game|Input")
    void InputVehicleThrottleAction(float Throttle);

    UFUNCTION(BlueprintCallable, Category="Game|Input")
    void InputVehicleSteeringAction(float Steering);

    /** Blueprint aliases for the currently selected placement action. */
    UFUNCTION(BlueprintCallable, Category="Game|Placement")
    void SelectCurrentTraceLocation();

    UFUNCTION(BlueprintCallable, Category="Game|Placement")
    void ConfirmCurrentPendingLocation();

    UFUNCTION(BlueprintPure, Category="Game|Status")
    FString BuildStatusText() const;

    UFUNCTION(BlueprintPure, Category="Game|Status")
    FString BuildHUDText() const;

    UFUNCTION(BlueprintPure, Category="Game|Status")
    FString GetLastMessage() const { return LastSaveMessage; }

    UFUNCTION(BlueprintPure, Category="Game|Toolbar")
    int32 GetToolbarSlotCount() const { return 7; }

    UFUNCTION(BlueprintPure, Category="Game|Toolbar")
    int32 GetSelectedToolbarSlotIndex() const { return SelectedToolbarSlotIndex; }

    UFUNCTION(BlueprintPure, Category="Game|Toolbar")
    FToolbarItem GetToolbarItemAtSlot(int32 SlotIndex) const;

    UFUNCTION(BlueprintPure, Category="Game|Toolbar")
    FToolbarItem GetSelectedToolbarItem() const;

    UFUNCTION(BlueprintCallable, Category="Game|Toolbar")
    bool SelectToolbarSlot(int32 SlotIndex);

    UFUNCTION(BlueprintCallable, Category="Game|Toolbar")
    void ScrollToolbarSelection(float ScrollValue);

    UFUNCTION(BlueprintCallable, Category="Game|Toolbar")
    bool SetToolbarSlotFromAvailableItem(int32 SlotIndex, int32 AvailableItemIndex);

    /** Swaps/moves items between two hotbar slots (works in both Creative and Survival). */
    UFUNCTION(BlueprintCallable, Category="Game|Toolbar")
    bool SwapToolbarSlots(int32 FromSlotIndex, int32 ToSlotIndex);

    /** Assigns a Creative catalog item directly to a target hotbar slot without closing inventory. */
    UFUNCTION(BlueprintCallable, Category="Game|Toolbar")
    bool AssignAvailableItemToToolbarSlot(int32 AvailableItemIndex, int32 TargetSlotIndex);

    /** Assigns a Survival inventory slot directly to a target hotbar slot without closing inventory. */
    UFUNCTION(BlueprintCallable, Category="Game|Inventory")
    bool AssignSurvivalInventoryItemToToolbarSlot(int32 SurvivalSlotIndex, int32 TargetSlotIndex);

    /** Swaps two slots inside the Survival inventory. */
    UFUNCTION(BlueprintCallable, Category="Game|Inventory")
    bool SwapSurvivalInventorySlots(int32 FromSurvivalSlot, int32 ToSurvivalSlot);

    /** Removes the item assigned to the specified hotbar slot and clears active preview/equipment if selected. */
    UFUNCTION(BlueprintCallable, Category="Toolbar")
    bool ClearToolbarSlot(int32 SlotIndex);

    /** Throws away / removes the item in the currently selected hotbar slot (bound to IA_ThrowAway / Q). */
    UFUNCTION(BlueprintCallable, Category="Toolbar")
    bool ThrowAwaySelectedToolbarItem();

    /** Throws away 1 item directly from a survival inventory slot (used by touch long-press). */
    UFUNCTION(BlueprintCallable, Category="Toolbar")
    bool ThrowAwaySurvivalInventorySlot(int32 SurvivalSlotIndex);

    UFUNCTION(BlueprintCallable, Category="Game|Toolbar")
    bool SelectAvailableItemForCurrentToolbarSlot(int32 AvailableItemIndex, bool bCloseItemList = true);

    UFUNCTION(BlueprintPure, Category="Game|Inventory")
    int32 GetAvailableItemCount() const { return AvailableItems.Num(); }

    UFUNCTION(BlueprintPure, Category="Game|Inventory")
    FToolbarItem GetAvailableItemAtIndex(int32 Index) const;

    /** Returns the cached UTexture2D icon for an item (triggering async V3D custom node decode if not yet loaded). */
    UFUNCTION(BlueprintCallable, Category="Game|Inventory")
    UTexture2D* GetItemIconTexture(const FToolbarItem& Item);

    /** Returns the number of fixed survival inventory slots (accessible in both Survival and Creative modes). */
    UFUNCTION(BlueprintPure, Category="Game|Inventory")
    int32 GetSurvivalInventorySlotCount() const;

    /** Returns the item stored at a survival inventory slot along with its stack count. */
    UFUNCTION(BlueprintPure, Category="Game|Inventory")
    FToolbarItem GetSurvivalInventoryItemAtSlot(int32 SlotIndex, int32& OutCount) const;

    /** Returns the total stack count of a model reference currently held in the survival inventory. */
    UFUNCTION(BlueprintPure, Category="Game|Inventory")
    int32 GetSurvivalItemCountForReference(const FString& ModelReference) const;

    /** Adds an item stack into the survival inventory (stacking up to 64 per slot). */
    UFUNCTION(BlueprintCallable, Category="Game|Inventory")
    bool AddItemToSurvivalInventory(const FToolbarItem& Item, int32 Count = 1);

    /** Removes up to Count items from the specified survival inventory slot. */
    UFUNCTION(BlueprintCallable, Category="Game|Inventory")
    bool RemoveItemFromSurvivalInventory(int32 SlotIndex, int32 Count = 1);

    /** Assigns an item from the survival inventory to the currently selected hotbar slot. */
    UFUNCTION(BlueprintCallable, Category="Game|Inventory")
    bool SelectSurvivalInventoryItemForCurrentToolbarSlot(int32 SurvivalSlotIndex, bool bCloseItemList = true);

    /** Called by ADroppedItemActor when the player auto-picks up a dropped world item. */
    UFUNCTION(BlueprintCallable, Category="Game|Inventory")
    bool PickupDroppedItem(const FToolbarItem& Item, int32 Count = 1);

    /** Called by AVehiclePawn when the local player boards or exits a vehicle to persist riding state. */
    void NotifyPlayerVehicleStateChanged(AVehiclePawn* Vehicle, bool bEntered);

    UFUNCTION(BlueprintCallable, Category="Game|Inventory")
    void ToggleItemListWindow();

    UFUNCTION(BlueprintCallable, Category="Game|Inventory")
    void SetItemListWindowOpen(bool bOpen);

    UFUNCTION(BlueprintPure, Category="Game|Inventory")
    bool IsItemListWindowOpen() const { return bItemListWindowOpen; }

    UFUNCTION(BlueprintCallable, Category="Game|Mode")
    void SetPlayMode(EPlayMode NewMode);

    UFUNCTION(BlueprintPure, Category="Game|Mode")
    EPlayMode GetPlayMode() const { return PlayMode; }

    UFUNCTION(BlueprintPure, Category="Game|Status")
    FString GetCurrentStaticName() const;

    UFUNCTION(BlueprintPure, Category="Game|Status")
    FString GetCurrentWeaponName() const;

    UFUNCTION(BlueprintPure, Category="Game|Assets")
    int32 GetStaticCount() const { return StaticReferences.Num(); }

    UFUNCTION(BlueprintPure, Category="Game|Assets")
    int32 GetWeaponCount() const { return WeaponReferences.Num(); }

    UFUNCTION(BlueprintPure, Category="Game|Assets")
    int32 GetCurrentStaticIndex() const { return CurrentStaticIndex; }

    UFUNCTION(BlueprintPure, Category="Game|Assets")
    int32 GetCurrentWeaponIndex() const { return CurrentWeaponIndex; }

    UFUNCTION(BlueprintPure, Category="Game|Assets")
    FString GetStaticNameAtIndex(int32 Index) const;

    UFUNCTION(BlueprintPure, Category="Game|Assets")
    FString GetWeaponNameAtIndex(int32 Index) const;

    UFUNCTION(BlueprintPure, Category="Game|Assets")
    FString GetStaticReferenceAtIndex(int32 Index) const;

    UFUNCTION(BlueprintPure, Category="Game|Assets")
    FString GetWeaponReferenceAtIndex(int32 Index) const;

    UFUNCTION(BlueprintPure, Category="Game|Status")
    bool IsSnapEnabled() const { return bSnapToGrid; }

    UFUNCTION(BlueprintPure, Category="Game|Status")
    float GetGridSize() const { return GridSize; }

    UFUNCTION(BlueprintPure, Category="Game|Status")
    EToolMode GetCurrentToolMode() const { return CurrentMode; }

    UFUNCTION(BlueprintPure, Category="Game|Placement")
    FVector GetPreviewPlacementLocation() const { return LastPreviewLocation; }

    UFUNCTION(BlueprintPure, Category="Game|Placement")
    FVector GetCurrentCrosshairWorldLocation() const { return LastPreviewLocation; }

    UFUNCTION(BlueprintPure, Category="Game|Placement")
    bool HasCrosshairBlockingHit() const { return bLastTraceBlockingHit; }

    UFUNCTION(BlueprintPure, Category="Game|Placement")
    bool HasCrosshairPlacementLocation() const { return bLastTraceHasPlacementLocation; }

    UFUNCTION(BlueprintPure, Category="Game|Placement")
    bool IsCrosshairFreeSpacePlacement() const { return bLastTraceHasPlacementLocation && bLastTraceUsedFreeSpace; }

    UFUNCTION(BlueprintPure, Category="Game|Placement")
    AActor* GetCrosshairHitActor() const;

    /** Starts gameplay-owned model streaming and optional ocean actor creation. */
    UFUNCTION(BlueprintCallable, Category="Game|World")
    void InitializeWorldSystems(UWorldData* InWorldData, const FString& InWorldRoot, const FString& InInitialPlayerName);

    /** Stops world streaming and clears transient world actors created by this manager. */
    UFUNCTION(BlueprintCallable, Category="Game|World")
    void StopWorldSystems();

    /** Releases runtime main-world actors/assets that can otherwise survive a level transition through GameInstance subsystems. */
    UFUNCTION(BlueprintCallable, Category="Game|Lifecycle")
    void ReleaseMainWorldRuntimeMemory(bool bForceGarbageCollection = true);

    UFUNCTION(BlueprintPure, Category="Game|Lifecycle")
    bool HasPendingMainWorldRuntimePurge() const { return bPendingMainWorldRuntimePurge; }

    /** Requests that MainWorld opens directly on the world-selection widget after the next level travel. */
    UFUNCTION(BlueprintCallable, Category="Game|Lifecycle")
    void RequestWorldSelectionMenuOnNextMainWorld();

    /** Consumes and clears the pending MainWorld world-selection request. */
    UFUNCTION(BlueprintCallable, Category="Game|Lifecycle")
    bool ConsumeWorldSelectionMenuRequest();

    /** Clears the pending MainWorld world-selection request. */
    UFUNCTION(BlueprintCallable, Category="Game|Lifecycle")
    void ClearWorldSelectionMenuRequest();

    UFUNCTION(BlueprintPure, Category="Game|Lifecycle")
    bool ShouldOpenWorldSelectionMenuOnNextMainWorld() const { return bOpenWorldSelectionMenuOnNextMainWorld; }


    /** Returns the gameplay-owned world data object that drives time, sky, player position, and save data. */
    UFUNCTION(BlueprintPure, Category="Game|World")
    UWorldData* GetActiveWorldData() const { return ActiveWorldData.Get(); }

    /** Returns true when initial .v3d model ranges and the player replacement are ready. */
    UFUNCTION(BlueprintPure, Category="Game|World")
    bool AreWorldSystemsReady() const;

    /** Returns the loading percent reported by the built-world stream subsystem. */
    UFUNCTION(BlueprintPure, Category="Game|World")
    float GetWorldSystemsLoadingStatus() const;

    UPROPERTY(BlueprintAssignable, Category="Game|Events")
    FGameStateChanged OnStateChanged;

    UPROPERTY(BlueprintAssignable, Category="Game|Events")
    FGameMessageChanged OnMessageChanged;

    UPROPERTY(BlueprintAssignable, Category="Game|Events")
    FToolbarChanged OnToolbarChanged;

    UPROPERTY(BlueprintAssignable, Category="Game|Events")
    FItemListWindowChanged OnItemListWindowChanged;

    UPROPERTY(BlueprintAssignable, Category="Game|Project Build")
    FProjectBuildProgress OnProjectBuildProgress;

    UPROPERTY(BlueprintAssignable, Category="Game|Project Build")
    FProjectBuildCompleted OnProjectBuildCompleted;

protected:

private:
    UPROPERTY()
    TObjectPtr<AActor> PlayerActor;
    UPROPERTY()
    TObjectPtr<USceneComponent> CurrentCamera;
    UPROPERTY()
    TObjectPtr<UGameSettings> GameSettings;
    UPROPERTY()
    TObjectPtr<UPostProcessComponent> PostProcess;
    UPROPERTY()
    TObjectPtr<UWorldData> CurrentWorldData;
    bool bIsGamePaused = false;
    bool bIsWorldLoading = false;
    FString CurrentWorldName;
    FVector PlayerLocation = FVector::ZeroVector;
    float LoadingStatus = 0.0f;
    /** Wall-clock logging only: a slow shader/mesh build must not fake completion at a timeout. */
    double NextWorldLoadDiagnosticAt = 0.0;
    double SavedSceneInitialWaitStartedAt = 0.0;
    double WorldSystemsStallStartedAt = 0.0;
    int32 TotalSumFPS = 0;
    int32 TotalCountFPS = 0;
    FString GetHardwareInfoText(FString InString);
    FString GetFramerateInfoText(FString InString);


    UPROPERTY(Transient)
    TWeakObjectPtr<AV3DSimulatorGameplayGameModeBase> ConfigGameMode;

    /** Game-thread session owner: authority GameMode or client PlayerController. */
    TWeakObjectPtr<AActor> SessionOwner;

    /** Pending loads never retain an old world/actor. Pin the config class for client CDOs only. */
    TWeakObjectPtr<const AV3DSimulatorGameplayGameModeBase> GameplayPreloadConfig;
    UPROPERTY(Transient)
    TObjectPtr<UClass> GameplayPreloadConfigClass;
    TSharedPtr<FStreamableHandle> GameplayAssetPreloadHandle;
    TArray<FSoftObjectPath> GameplayPreloadPaths;
    uint64 GameplayAssetPreloadGeneration = 0;
    bool bGameplayAssetPreloadPending = false;
    bool bRuntimeAssetsPreloaded = false;
    bool bUsingBootstrapLoadingWidget = false;

    FVector GetSessionOwnerLocation() const;
    void EnsureRuntimeComponents();
    bool ResolveMaterialDefaultAsset();
    void ReleaseMaterialDefaultAsset();

    UPROPERTY(Transient)
    TObjectPtr<USceneComponent> Root;

    UPROPERTY(Transient)
    TObjectPtr<UProceduralMeshComponent> PlacementGridComponent;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInterface> PlacementGridMaterial;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInterface> PlacementGuideMaterial;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInstanceDynamic> PlacementPreviewMaterial;



    /**
     * The one shared strong-reference object for the active world. Async requests retain this guard
     * in addition to their plugin-required request-local maps, preventing GC races during native callbacks.
     */
    UPROPERTY(Transient)
    TObjectPtr<UMaterialDefaultRuntimeCache> MaterialDefaultRuntimeCache;

    bool bMaterialDefaultAssetResolved = false;
    bool bMaterialDefaultAssetResolving = false;

    UPROPERTY(Transient)
    float PlacementGridSpacing = 100.0f;

    UPROPERTY(Transient)
    float PlacementGridLineThickness = 0.55f;

    UPROPERTY(Transient)
    float PlacementGridMaxRadius = 300.0f;

    // The grid is intentionally minimal: only center axes plus small 1m ticks, fading by 3 cells.
    UPROPERTY(Transient)
    float PlacementGridStrongRadius = 100.0f;

    UPROPERTY(Transient)
    float PlacementGridFadeRadius = 300.0f;

    UPROPERTY(Transient)
    TSubclassOf<ADynamicActor> DynamicActorClass;

    UPROPERTY(Transient)
    TSubclassOf<AVehiclePawn> VehiclePawnClass;

    UPROPERTY(Transient)
    TSubclassOf<AWeaponActor> WeaponActorClass;

    // GameManager owns the world boot sequence so WorldEnvManager can stay rendering-only.
    UPROPERTY(Transient)
    TSubclassOf<AWorldEnvManager> WorldEnvManagerClass;

    UPROPERTY(Transient)
    TSubclassOf<AActor> WaterClass;

    UPROPERTY(Transient)
    TSubclassOf<AActor> RainWeatherActorClass;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInterface> WeatherSurfaceDecalMaterial;

    bool bHasCachedStreamingSettings = false;
    int32 CachedViewDistanceQuality = -1;
    int32 CachedMaxRenderDistanceMeters = -1;
    int32 CachedMaxTextureResolution = -1;
    float CachedObjectStreamingRadiusMeters = -1.0f;


    UPROPERTY(Transient)
    FTransform OceanTransform;

    TSharedPtr<FJsonObject> ActiveProjectJsonObject;

    UPROPERTY()
    TObjectPtr<UWorldData> ActiveWorldData;

    UPROPERTY()
    TObjectPtr<UPlayerData> ActivePlayerData;

    UPROPERTY()
    TObjectPtr<AWorldEnvManager> WorldEnvManagerActor;

    UPROPERTY()
    TObjectPtr<AActor> OceanActor;

    UPROPERTY()
    TObjectPtr<UWorldSceneStreamingSubsystem> StreamSubSystem;

    UPROPERTY()
    TObjectPtr<UUserWidget> LoadingWidgetInstance;

    bool bManagerStarted = false;
    bool bRuntimeWorldStateInitialized = false;
    bool bWorldLoadCompleted = false;
    uint64 WorldLoadGeneration = 0;
    FTimerHandle ScriptWorldLoadCompleteTimerHandle;
    TWeakObjectPtr<UWorld> ScriptLoadTimerWorld;
    int32 StablePlayableFrames = 0;
    uint64 LastPlayableFrame = 0;
    double ScriptLoadCheckStartedAt = 0.0;
    void CancelScriptLoadCheck();
    void CheckScriptLoadComplete(TWeakObjectPtr<UWorld> ExpectedWorld, uint64 ExpectedGeneration);
    bool IsScriptWorldPlayable(UWorld* World) const;
    FGuid PendingRestoreVehicleUUID;
    int32 VehicleRestoreRetryCount = 0;
    FTimerHandle VehicleRestoreRetryTimer;
    bool bSpawnedWorldEnvManager = false;
    bool bPendingMainWorldRuntimePurge = false;
    bool bOpenWorldSelectionMenuOnNextMainWorld = false;
    /** Separate from the destination-menu request so travel state cannot be applied twice. */
    bool bWorldSelectionMenuTravelInProgress = false;
    /** Distinguishes a real same-world duplicate from a stale GameInstance-level guard. */
    TWeakObjectPtr<UWorld> WorldSelectionTravelSourceWorld;
    /** Restored only when the travel watchdog proves that the old gameplay world never left. */
    FString WorldNameBeforeMenuTravel;
    bool bMenuTravelStatePrepared = false;
    bool bMenuTravelSaveCompleted = false;
    bool bWasFullscreenBeforeMenuTravel = false;
    EWindowMode::Type SavedWindowModeBeforeMenuTravel = EWindowMode::Windowed;
    bool bCurrentLevelCheatsEnabled = false;
    bool bCreativeRagdollEnabled = true;
    bool bPlacementAimActive = false;
    FString ActivePlayerId = TEXT("Player");
    FDelegateHandle PostLoadMapCleanupHandle;

    /** Identifies why an initial location is trustworthy; FVector::ZeroVector is a valid saved value. */
    enum class EInitialPlayerLocationSource : uint8
    {
        None,
        EntityArchive
    };

    EInitialPlayerLocationSource InitialPlayerLocationSource = EInitialPlayerLocationSource::None;
    FRotator LoadedInitialPlayerRotation = FRotator::ZeroRotator;
    bool bHasLoadedInitialPlayerRotation = false;
    bool bInitialPlayerDataLoadCompleted = false;
    bool bInitialPlayerTransformResolved = false;
    bool bInitialPlayerTransformRetryScheduled = false;
    int32 InitialPlayerTransformRetryCount = 0;
    float LastInitialSpawnProgressSample = -1.0f;
    FTimerHandle InitialPlayerTransformRetryTimer;
    TWeakObjectPtr<UWorld> InitialPlayerTransformRetryWorld;
    bool bPendingInitialControlRotation = false;
    bool bPendingInitialWorldDataSave = false;
    bool bPendingInitialPlayerDataSave = false;

    // Runtime copy of the configured center-crosshair trace distance.
    UPROPERTY(Transient)
    float PlacementTraceDistance = 1000.0f;

    // Only this short distance is checked for blocking collision under the center crosshair.
    // If no blocking hit is found in this range, the cursor can still resolve to a free-space point.
    UPROPERTY(Transient)
    float CrosshairCollisionTraceDistance = 1000.0f;

    // Hard cap for free-space placement when the collision trace does not hit anything.
    // 1000 cm is 10 meters in Unreal units.
    UPROPERTY(Transient)
    float FreeSpacePlacementDistance = 1000.0f;

    // When true, a missed collision trace becomes a valid air placement point at FreeSpacePlacementDistance.
    UPROPERTY(Transient)
    bool bAllowFreeSpacePlacement = true;

    UPROPERTY(Transient)
    float GridSize = 100.0f;

    UPROPERTY(Transient)
    float SurfacePlacementOffset = 2.0f;

    UPROPERTY(Transient)
    float VehicleEnterDistance = 450.0f;

    /** Periodically saves runtime placed Static objects and vehicles. */
    UPROPERTY(Transient)
    bool bAutoSaveScene = true;

    UPROPERTY(Transient)
    float SceneAutoSaveIntervalSeconds = 60.0f;

    /** Saves entities one last time when this manager leaves the world. */
    UPROPERTY(Transient)
    bool bSaveSceneOnEndPlay = true;

    UPROPERTY(Transient)
    EPlayMode PlayMode = EPlayMode::Creator;

    UPROPERTY()
    TObjectPtr<AWeaponActor> EquippedWeapon;

    /** Non-owning tracking only; the UWorld owns actor lifetime. */
    UPROPERTY(Transient)
    TArray<TWeakObjectPtr<AStaticActor>> SpawnedStatics;

    UPROPERTY(Transient)
    TArray<TWeakObjectPtr<AVehiclePawn>> SpawnedVehicles;
    TArray<TWeakObjectPtr<ADynamicActor>> SpawnedProps;

    /** Opaque v3d:// keys copied from the verified archive directory; never source filenames. */
    TArray<FString> StaticReferences;
    TArray<FString> VehicleReferences;
    TArray<FString> WeaponReferences;
    TArray<FString> PropReferences;
    TArray<FToolbarItem> AvailableItems;
    TArray<FToolbarItem> ToolbarSlots;
    static constexpr int32 SurvivalInventorySlotCount = 28;
    TArray<FSurvivalInventorySlot> SurvivalInventorySlots;
    UPROPERTY(Transient)
    TMap<FString, TObjectPtr<UTexture2D>> CachedItemIcons;
    TSet<FString> PendingIconLoads;
    int32 SelectedToolbarSlotIndex = 0;
    int32 CurrentStaticIndex = 0;
    int32 CurrentWeaponIndex = 0;
    EToolMode CurrentMode = EToolMode::None;
    bool bSnapToGrid = false;
    bool bFirstPerson = false;
    bool bItemListWindowOpen = false;
    bool bToolbarInitialized = false;
    FVector LastPreviewLocation = FVector::ZeroVector;
    FString LastSaveMessage;
    /** True after the initial-radius .dat chunks have been validated and applied. */
    bool bSavedSceneLoaded = false;
    bool bSavedSceneLoadInProgress = false;
    /** Records an initial chunk validation failure without modifying its committed generation. */
    bool bSavedSceneLoadFailed = false;
    int32 SavedSceneReadinessAttemptCount = 0;
    int32 SavedSceneDataAttemptCount = 0;
    FVector LastTraceStart = FVector::ZeroVector;
    FVector LastTraceDirection = FVector::ForwardVector;
    FHitResult LastTraceHit;
    bool bLastTraceBlockingHit = false; // True only when the short collision trace actually hit a blocking object.
    bool bLastTraceHasPlacementLocation = false; // True when the crosshair resolved either to a hit surface or to a free-space point.
    bool bLastTraceUsedFreeSpace = false; // True when the last cursor point came from the 10m air fallback instead of collision.
    FVector CachedPlacementGridCenter = FVector::ZeroVector;
    float CachedPlacementGridRadius = 0.0f;
    bool bPlacementGridBuilt = false;
    TWeakObjectPtr<ADynamicActor> PlacementPreviewActor;
    TWeakObjectPtr<AActor> PlacementVehiclePreviewActor;
    FString PlacementPreviewModelReference;
    int32 PlacementPreviewStyledMeshCount = 0;

    struct FProjectBuildState
    {
        FString ConfigJson;
        FV3DProjectScripts Scripts;
        FV3DWorldSurfaceConfig SurfaceConfig;
        FString Root;
        FString Name;
        EV3DSimulatorProjectType Type = EV3DSimulatorProjectType::World;
        bool bInProgress = false;
        bool bCommitInFlight = false;
        bool bAutoDetectLinkedInstances = false;
        uint64 Generation = 0;
        TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> Cancellation;
        float Progress = 0.0f;
        int32 TotalModels = 0;
        int32 CompletedModels = 0;
        int32 FailedModels = 0;
        int32 NextModelIndex = 0;
        TArray<FModelDefinition> PendingModels;
        TArray<FGWorldBuildModel> CompletedModelsData;
        TArray<FSoundDefinition> PendingSounds;
        TMap<FGuid, FString> PendingSoundJson;

        void ClearPayload()
        {
            PendingModels.Reset();
            CompletedModelsData.Reset();
            PendingSounds.Reset();
            PendingSoundJson.Reset();
            ConfigJson.Reset();
            Scripts = FV3DProjectScripts();
            SurfaceConfig = FV3DWorldSurfaceConfig();
        }

        void Reset()
        {
            ClearPayload();
            Root.Reset();
            Name.Reset();
            Type = EV3DSimulatorProjectType::World;
            bInProgress = false;
            bCommitInFlight = false;
            bAutoDetectLinkedInstances = false;
            Cancellation.Reset();
            Progress = 0.0f;
            TotalModels = 0;
            CompletedModels = 0;
            FailedModels = 0;
            NextModelIndex = 0;
        }
    };

    FProjectBuildState ProjectBuild;
    bool bWorldStartupContinued = false;
    UPROPERTY(Transient)
    TObjectPtr<UProjectSourceModelBuilder> ActiveProjectBuildTask;

    FTimerHandle SceneAutoSaveTimerHandle;
    FTimerHandle WorldDataSaveTimerHandle;
    FTimerHandle SavedSceneLoadRetryTimerHandle;
    /** Polls the active source builder so one-model jobs expose decode progress. */
    FTimerHandle ProjectBuildProgressTimerHandle;

    void StartGameplaySessionInternal(AActor* InOwnerActor, const AV3DSimulatorGameplayGameModeBase* InConfigGameMode);
    void ContinueGameplaySessionAfterAssetPreload(AActor* InOwnerActor, const AV3DSimulatorGameplayGameModeBase* InConfigGameMode);
    void CompleteGameplayAssetPreload(uint64 ExpectedGeneration, TWeakObjectPtr<AActor> StartupOwner, TWeakObjectPtr<UWorld> StartupWorld);
    void CancelGameplayAssetPreload();
    void ClearTransientRuntimeReferences();
    void DestroyTrackedRuntimeActors();
    void CompactTrackedEntityReferences();
    void ResetWorldRuntimeReferences();
    void RequestRuntimeGarbageCollection(const TCHAR* Reason) const;
    void PrepareForMenuLevelTravelRequest();
    void FinalizeWorldSelectionTravelState();
    void RequestPostLoadRuntimeMemoryCleanup();
    void HandlePostLoadMapRuntimeCleanup(UWorld* LoadedWorld);
    void RunPostLoadRuntimeMemoryCleanup();
    /**
     * Verifies that a loaded gameplay world is owned by the proper gameplay GameMode.
     * It never spawns a replacement manager actor; authority startup belongs to GameMode and
     * clients use their local PlayerController after the replicated world key arrives.
     */
    void ValidatePostLoadGameplayLifecycle(UWorld* LoadedWorld);
    void RefreshBuiltModelLists();
    FString GetWorldRootPath() const;
    void ScheduleSavedSceneLoadRetry(const FString& Reason, bool bWaitingForWorldReadiness);
    bool TracePlacementLocation(FVector& OutLocation, FHitResult& OutHit);
    FVector ApplyGridSnap(const FVector& Location) const;
    bool ShouldShowPlacementGrid() const;
    void UpdatePlacementGrid();
    void RebuildPlacementGridMesh(const FVector& Center, float Radius);
    FString GetAssetDisplayName(const FString& ModelReference) const;
    void AutoSaveScene();
    void ClearPlacementGridMesh();
    void UpdatePlacementSilhouette();
    void ClearPlacementSilhouette();
    void ApplySilhouetteStyleToPreviewActor(ADynamicActor* PreviewActor);
    FString MakeObjectName(const FString& BaseName, EPlacedObjectKind Kind) const;
    int32 CountExistingBaseName(const FString& BaseName, EPlacedObjectKind Kind) const;
    void FacePlayerCharacterTowardAim(const FVector* OptionalWorldTarget = nullptr) const;
    void PlaceVehicle(const FVector& Location, const FString& ModelReference);
    void PlaceProp(const FVector& Location, const FString& ModelReference);
    bool ShouldShowModelInItemList(const FString& ModelReference) const;
    void TryEnterOrExitVehicle();
    void StartNextProjectBuildModel();
    void RefreshProjectBuildProgress();
    void HandleProjectBuildModelFinished(UProjectSourceModelBuilder* BuildTask, bool bSuccess);
    void FinishProjectBuild();
    void CompleteProjectArchiveBuild(bool bSuccess, const FString& ArchivePath, const FString& Error);
    /** Ends only the runtime-world initialization/loading transaction; the environment actor stays alive for diagnostics. */
    void FailWorldStartup(const FString& Message);
    void ContinueWorldStartupAfterDatabase();
    void ContinueWorldStartupAfterSaveOpen();
    void BuildAvailableItems();
    void InitializeToolbarSlotsIfNeeded();
    void ReconcileToolbarSlotsWithAvailableItems();
    void ApplySelectedToolbarItem(bool bBroadcastChange = true);
    FToolbarItem MakeToolbarItem(EToolbarItemKind Kind, const FString& DisplayName, const FString& ModelReference = FString(), int32 ModelIndex = INDEX_NONE) const;
    int32 FindAvailableItemIndexMatching(const FToolbarItem& Item) const;
    void EnsureSurvivalInventoryInitialized();
    bool IsValidItemModelReference(const FString& ModelReference) const;
    void SyncSurvivalInventoryToPlayerData();
    void LoadSurvivalInventoryFromPlayerData();
    void TryRestorePlayerVehicleBoarding();
    static void EnsurePlayerMovementLockedForLoading(AActor* PlayerActor);
    bool ResolveToolbarItemByReference(const FString& ModelReference, FToolbarItem& OutItem) const;
    void RequestItemIconLoadAsync(const FString& ModelReference);
    void PreloadAvailableItemIconsAsync();
    bool ShouldSpawnOcean() const;
    void SpawnOcean();
    /** Keeps the global ocean centered on the local camera in XY while preserving authored sea level Z. */
    void UpdateOceanFollow();
    void StartGameplayWorldStreaming(const FString& InWorldRoot, const FString& InInitialPlayerName);
    void InitializeRuntimeWorldState();
    void SpawnWorldEnvManager();
    bool CheckWorldSystemsLoaded();
    void LoadWorldData();
    void LoadPlayerData();
    bool SaveWorldData();
    void CommitPlayerStateBeforeSuspend();
    bool SavePlayerData();
    /** Refreshes the authoritative in-memory player record from the live primary Pawn immediately before persistence. */
    bool CaptureCurrentPlayerTransformForPersistence();
    FWorldRuntimeState BuildRuntimeStateSnapshot() const;
    void ResetInitialPlayerTransformState();
    void TryResolveInitialPlayerTransform();
    void ScheduleInitialPlayerTransformRetry();
    bool PrepareInitialPlayerSpawnArea(const FVector& WorldLocation);
    bool ResolveInitialGroundProbeRange(
        const FVector& DesiredLocation, double& OutBottomZ, double& OutTopZ) const;
    void ClearInitialPlayerSpawnFocus();
    bool FindNearestGroundSpawnLocation(
        AActor* Player, const FVector& DesiredLocation, FVector& OutLocation) const;
    void FlushPendingInitialTransformSaves();
    UMaterialInstanceDynamic* EnsurePlacementPreviewMaterial();
    static void EnsurePlayerMovementUnlocked(AActor* PlayerActor);
    void SaveWorldDataDelayed();
    void ApplyLevelSettings();
    void ApplyGameplaySettings();
    /** Logs and validates the actual server GameMode selected before gameplay runtime initialization begins. */
    bool ValidateResolvedGameMode() const;
    void LoadWorldAsync();
    void UpdateWorldTime(float DeltaSeconds);
    void ShowLoadingWidget(bool bUseNativeBootstrap = false);
    void HideLoadingWidget();
    void NotifyStateChanged();
    void NotifyToolbarChanged();
};
