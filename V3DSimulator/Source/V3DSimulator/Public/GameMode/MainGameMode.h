// Copyright © 2025 BxKangKi. Licensed under the MIT License.
// Copyright © 2025 Epic Games, Inc. All rights reserved.

/**
 * @file MainGameMode.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/GameModeBase.h"
#include "TimerManager.h"
#include "UI/WorldSelectionWidget.h"
#include "MainGameMode.generated.h"

struct FKey;
struct FV3DWorldLaunchProfile;
class UWorld;
class UMainWorldWidget;
class USettingsMenuWidget;
class UUserWidget;
class UGameViewportClient;
class SWidget;
class STextBlock;
class SProgressBar;
struct FStreamableHandle;

/**
 * Owns the MainWorld menu flow.
 *
 * Top-level menu widget classes come from UV3DSimulatorAssetRegistry and are created automatically.
 * Blueprint subclasses normally only provide layout/button wiring; Set*Widget remains an override path.
 */
UCLASS(Blueprintable, BlueprintType)
class V3DSIMULATOR_API AMainGameMode : public AGameModeBase
{
    GENERATED_BODY()

public:
    AMainGameMode();

    /** Optional explicit override. Missing widgets are auto-created from the central registry. */
    UFUNCTION(BlueprintCallable, Category="Main World|UI")
    void SetStartMenuWidget(UMainWorldWidget* InWidget);

    UFUNCTION(BlueprintCallable, Category="Main World|UI")
    void SetWorldSelectionWidget(UWorldSelectionWidget* InWidget);

    UFUNCTION(BlueprintCallable, Category="Main World|UI")
    void SetMultiplayerMenuWidget(UMainWorldWidget* InWidget);

    /** Register the same USettingsMenuWidget-derived WBP type used by the pause menu. */
    UFUNCTION(BlueprintCallable, Category="Main World|UI")
    void SetSettingsWidget(USettingsMenuWidget* InWidget);

    UFUNCTION(BlueprintCallable, Category="Main World|UI")
    void ShowSettingsMenu();

    UFUNCTION(BlueprintCallable, Category="Main World|UI")
    void ReturnFromSettings();

    /** Opens the world-selection widget from the start screen. */
    UFUNCTION(BlueprintCallable, Category="Main World|UI")
    void StartGame();

    /** Shows the start screen widget. Bind this through UMainWorldWidget when the world-selection Back button is clicked. */
    UFUNCTION(BlueprintCallable, Category="Main World|UI")
    void ReturnToMainMenuFromWorldSelection();

    /** Shows the already-registered main start-screen widget. */
    UFUNCTION(BlueprintCallable, Category="Main World|UI")
    void ShowStartMenu();

    /** Shows the already-registered world-selection widget for single-player world travel. */
    UFUNCTION(BlueprintCallable, Category="Main World|UI")
    void ShowWorldSelectionMenu();

    /** Shows the already-registered multiplayer menu widget. */
    UFUNCTION(BlueprintCallable, Category="Main World|UI")
    void ShowMultiplayerMenu();

    /** Re-scans available world folders and refreshes opened world-list widgets. */
    UFUNCTION(BlueprintCallable, Category="Main World|Data")
    void RefreshWorldFolderNameMap();

    /** Returns a map of world-folder names to display names for Blueprint world-list widgets. */
    UFUNCTION(BlueprintPure, Category="Main World|Data")
    TMap<FString, FString> GetFolderNameMap() const { return FolderNameMap; }

    /** Validates and resolves an exact world-folder key from the current index of .v3d files under V3Ds. */
    UFUNCTION(BlueprintCallable, Category="Main World|Data")
    bool TryResolveWorldFolderKey(const FString& WorldFolderKey, FString& OutFolderName) const;

    /** Opens the directly assigned single-player gameplay world after selecting an external world-data folder. */
    UFUNCTION(BlueprintCallable, Category="Main World|Navigation")
    void OpenSinglePlayerWorldByFolderName(const FString& WorldFolderName);

    UFUNCTION(BlueprintCallable, Category="Main World|Navigation")
    void HostMultiplayerWorldByFolderName(const FString& WorldFolderName);

    UFUNCTION(BlueprintCallable, Category="Main World|Navigation")
    void OpenClientConnectionWorld(const FString& InServerAddress);

    UFUNCTION(BlueprintCallable, Category="Main World|Navigation")
    void JoinMultiplayerServer(const FString& InServerAddress, const FString& OptionalWorldFolderName);

    UFUNCTION(BlueprintCallable, Category="Main World|Navigation")
    void SetPendingServerAddress(const FString& InServerAddress);

    UFUNCTION(BlueprintPure, Category="Main World|Navigation")
    FString GetPendingServerAddress() const { return PendingServerAddress; }

    /** Handles Escape / Back navigation regardless of which Slate child currently holds focus. */
    bool HandleEscapeOrBackInput(const FKey& Key);

    /** Cleans MainWorld UI before any menu-triggered map travel. */
    UFUNCTION(BlueprintCallable, Category="Main World|Navigation")
    void PrepareMenuForWorldTravel();

protected:
    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;


    UPROPERTY(EditDefaultsOnly, BlueprintReadWrite, Category="Main World|Navigation")
    FString DefaultServerAddress = TEXT("127.0.0.1:7777");

    /** Applies UI-only input and shows the mouse cursor when menu widgets are opened. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadWrite, Category="Main World|Input")
    bool bApplyMenuInputMode = true;

    /** If MainWorld is still alive after this delay, restore the selection UI instead of leaving a blank/start screen. */
    UPROPERTY(EditDefaultsOnly, BlueprintReadWrite, Category="Main World|Navigation", meta=(ClampMin="1.0"))
    float GameplayTravelFailureTimeoutSeconds = 5.0f;

    /**
     * Minimum delay before accepting a world button after returning from gameplay. The guard also
     * remains active while the mouse/confirm key that initiated Exit is still held.
     */
    UPROPERTY(EditDefaultsOnly, BlueprintReadWrite, Category="Main World|Input", meta=(ClampMin="0.05", ClampMax="2.0"))
    float WorldSelectionReturnInputGuardSeconds = 0.20f;

private:
    /** Creates any missing top-level menu widgets directly from the central registry classes. */
    bool InitializeRegistryDrivenUI();
    bool EnsureSettingsMenuWidget();
    void TryInitializeStartScreen();
    void ShowStartupStatus(const FText& Message);
    void ClearStartupStatus();
    void BeginPreStartupShaderCompilation();
    void PollPreStartupShaderCompilation();
    void FinishPreStartupShaderCompilation(bool bTimedOut);
    void UpdateShaderPrecompileOverlay(float Progress, uint32 Completed, uint32 Total, uint32 Remaining, bool bLoadingMaterials);
    void ClearShaderPrecompileOverlay();
    void LogStartupReadiness(double ElapsedSeconds) const;
    void InitializeStartScreenAfterBlueprintBeginPlay();
    void HideAllMenuWidgets();
    void ApplyMenuInputMode(UUserWidget* FocusWidget) const;
    void StartValidatedSinglePlayerWorld(const FString& ResolvedFolderName);
    uint64 WorldLaunchValidationGeneration = 0;
    bool bWorldLaunchValidationPending = false;
    void RequestWorldFolderScan();
    void UpdateWorldFolderWidgets();
    uint64 WorldFolderScanGeneration = 0;
    bool bWorldFolderScanPending = false;
    void HandleGameplayTravelWatchdogExpired();
    void BeginWorldSelectionReturnInputGuard();
    void TryReleaseWorldSelectionReturnInputGuard();
    void CancelWorldSelectionReturnInputGuard();
    bool IsWorldSelectionActivationInputHeld() const;
    bool IsWorldSelectionReturnBlocked() const;
    const FV3DWorldLaunchProfile* FindWorldLaunchProfile(const FString& WorldFolderName) const;
    void ResolveWorldLaunch(
        const FString& WorldFolderName,
        bool bForHost,
        TSoftObjectPtr<UWorld>& OutWorld,
        FString& OutResolutionSource) const;

private:
    UPROPERTY(Transient)
    TObjectPtr<UMainWorldWidget> StartMenuWidget;

    UPROPERTY(Transient)
    TObjectPtr<UWorldSelectionWidget> WorldSelectionWidget;

    UPROPERTY(Transient)
    TObjectPtr<UMainWorldWidget> MultiplayerMenuWidget;

    UPROPERTY(Transient)
    TObjectPtr<USettingsMenuWidget> SettingsWidget;

    UPROPERTY(Transient)
    TMap<FString, FString> FolderNameMap;

    UPROPERTY(Transient)
    FString PendingServerAddress = TEXT("127.0.0.1:7777");

    /** Blocks stale Blueprint/back-button callbacks after a valid world button has already started travel. */
    UPROPERTY(Transient)
    bool bGameplayWorldTravelPending = false;

    UPROPERTY(Transient)
    FString PendingGameplayWorldFolderName;

    /** Blocks Construct-time callbacks and carried-over click/key releases after gameplay Exit. */
    UPROPERTY(Transient)
    bool bWorldSelectionReturnInputGuardActive = false;

    // Native Slate status remains visible if a cooked UMG class is missing. It is not a replacement menu.
    TSharedPtr<SWidget> StartupStatusWidget;
    TSharedPtr<STextBlock> StartupStatusText;
    TWeakObjectPtr<UGameViewportClient> StartupStatusViewport;
    FString LastStartScreenFailure;
    double StartScreenInitializationStartedAt = 0.0;
    double NextStartupLogTime = 0.0;
    bool bStartupEnding = false;
    bool bStartScreenInitialized = false;
    int32 StartScreenInitializationAttempts = 0;
    FTimerHandle StartScreenInitializationHandle;

    // Pre-startup shader/PSO compilation UI overlay & async material pre-warm state.
    TSharedPtr<SWidget> ShaderPrecompileWidget;
    TSharedPtr<STextBlock> ShaderPrecompileStatusText;
    TSharedPtr<SProgressBar> ShaderPrecompileProgressBar;
    TWeakObjectPtr<UGameViewportClient> ShaderPrecompileViewport;
    TSharedPtr<FStreamableHandle> ShaderPrewarmStreamHandle;
    FTimerHandle ShaderPrecompileTimerHandle;
    bool bShaderPrecompileActive = false;
    bool bShaderPrecompileFastModeSet = false;
    bool bShaderMaterialPrewarmDone = false;
    uint32 ShaderPrecompilePeakTotal = 0;
    uint32 ShaderPrecompileLastRemaining = 0;
    int32 ShaderPrecompileZeroConsecutivePolls = 0;
    double ShaderPrecompileStartedAt = 0.0;
    double ShaderPrecompileLastProgressAt = 0.0;

    FTimerHandle GameplayTravelWatchdogHandle;
    FTimerHandle WorldSelectionReturnInputGuardHandle;
};
