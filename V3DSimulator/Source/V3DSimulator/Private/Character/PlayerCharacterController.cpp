// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file PlayerCharacterController.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Character/PlayerCharacterController.h"
#include "UnrealClient.h"
#include "Engine/World.h"
#include "Engine/GameInstance.h"
#include "Character/MouseLookPolicy.h"
#include "Character/CharacterControllerMovementComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "Character/CharacterController.h"
#include "Character/CharacterComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "EnhancedInputComponent.h"
#include "EnhancedInputSubsystems.h"
#include "Engine/AssetManager.h"
#include "Engine/LocalPlayer.h"
#include "Engine/StreamableManager.h"
#include "EngineUtils.h"
#include "InputAction.h"
#include "InputActionValue.h"
#include "InputMappingContext.h"
#include "InputCoreTypes.h"
#include "Model/WorldSceneStreamingSubsystem.h"
#include "Setting/GameSettings.h"
#include "UI/CreatorHUDWidget.h"
#include "UI/DebugHUDWidget.h"
#include "UI/LoadingHUDWidget.h"
#include "UI/PauseMenuWidget.h"
#include "UI/SettingsMenuWidget.h"
#include "UI/SurvivalHUDWidget.h"
#include "UI/TouchControlsWidget.h"
#include "Vehicle/VehiclePawn.h"
#include "System/GameManagerSubSystem.h"
#include "System/MultiplayerWorldSubSystem.h"
#include "System/V3DSimulatorGameInstance.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/SimulatorCommandSubsystem.h"
#include "UI/SimulatorChatWidget.h"
#include "HAL/PlatformTime.h"
#include "System/GameUpdateSubSystem.h"
#include "System/SimulatorFileServices.h"
#include "TimerManager.h"
#include "Blueprint/WidgetBlueprintLibrary.h"
#include "Engine/GameViewportClient.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWindow.h"
#include "Blueprint/UserWidget.h"
#include "Camera/CameraComponent.h"
#include "Weather/WeatherSubsystem.h"
#include "Components/Widget.h"
#include "Engine/Engine.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/Paths.h"
#include "Net/UnrealNetwork.h"
#include "World/PlayerData.h"
#include "World/WorldData.h"
#include "System/V3DRuntimeSafety.h"

namespace
{
    bool IsUsablePlayerWidgetClass(UClass* WidgetClass, UClass* RequiredBaseClass)
    {
        return FV3DRuntimeSafety::IsInstantiableClass(WidgetClass, RequiredBaseClass);
    }
}

bool APlayerCharacterController::ProcessConsoleExec(const TCHAR* Cmd, FOutputDevice& Ar, UObject* Executor)
{
    if (USimulatorCommandSubsystem::IsSimulatorCommand(Cmd))
    {
        const FString CommandLine(Cmd);
        if (GetNetMode() == NM_Client)
        {
            ServerExecuteSimulatorCommand(CommandLine);
            return true;
        }

        FString Message;
        if (UGameInstance* GameInstance = GetGameInstance())
        {
            if (USimulatorCommandSubsystem* Commands = GameInstance->GetSubsystem<USimulatorCommandSubsystem>())
            {
                Commands->ExecuteCommand(this, CommandLine, Message);
            }
        }

        if (!Message.IsEmpty())
        {
            Ar.Log(*Message);
            ClientMessage(Message);
            ClientSimulationCommandResult(Message);
        }
        return true;
    }

    return Super::ProcessConsoleExec(Cmd, Ar, Executor);
}

void APlayerCharacterController::ServerExecuteSimulatorCommand_Implementation(const FString& CommandLine)
{
    const double Now = FPlatformTime::Seconds();
    if (Now < NextSimulatorCommandAt) return;
    NextSimulatorCommandAt = Now + 0.1;
    if (CommandLine.Len() > 1024 || !USimulatorCommandSubsystem::IsSimulatorCommand(*CommandLine))
    { ClientSimulationCommandResult(TEXT("Invalid simulator command (maximum 1024 characters).")); return; }
    FString Message;
    if (UGameInstance* GameInstance = GetGameInstance())
    {
        if (USimulatorCommandSubsystem* Commands = GameInstance->GetSubsystem<USimulatorCommandSubsystem>())
        {
            Commands->ExecuteCommand(this, CommandLine, Message);
        }
    }

    if (!Message.IsEmpty())
    {
        ClientMessage(Message);
        ClientSimulationCommandResult(Message);
    }
}

bool APlayerCharacterController::SubmitChatCommand(const FString& CommandLine)
{
    if (!IsLocalController()) return false;
    const FString Trimmed = CommandLine.TrimStartAndEnd();
    if (Trimmed.IsEmpty()) return false;
    if (Trimmed.Len() > 1024) { ClientSimulationCommandResult(TEXT("Message exceeds 1024 characters.")); return true; }
    if (USimulatorCommandSubsystem::IsSimulatorCommand(*Trimmed))
    {
        ServerExecuteSimulatorCommand(Trimmed);
        return true;
    }
    // Plain chat message (works in Shipping builds without console/cheat dependencies).
    if (!Trimmed.StartsWith(TEXT("/")))
    {
        ClientMessage(Trimmed);
        return true;
    }
    return false;
}
void APlayerCharacterController::ClientSimulationCommandResult_Implementation(const FString& Message)
{
    if (bEnableSimulationChat && IsLocalController() && !IsValid(SimulationChat))
    {
        SimulationChat = CreateWidget<USimulatorChatWidget>(this, USimulatorChatWidget::StaticClass());
    }
    if (IsValid(SimulationChat))
    {
        SimulationChat->AppendMessage(Message);
    }
    OnSimulationCommandMessage.Broadcast(Message);
}
namespace
{
    bool IsActiveMenuWidget(const UUserWidget* Widget)
    {
        return IsValid(Widget)
            && Widget->IsInViewport()
            && Widget->GetVisibility() != ESlateVisibility::Collapsed
            && Widget->GetVisibility() != ESlateVisibility::Hidden;
    }

    void ApplyGameplayViewportCapture(UGameViewportClient* ViewportClient, const TSharedPtr<SViewport>& ViewportWidget)
    {
        if (!ViewportClient || !ViewportClient->Viewport)
        {
            return;
        }
        ViewportClient->Viewport->SetUserFocus(true);
        const bool bViewportHasSlateCapture = ViewportWidget.IsValid() && ViewportWidget->HasMouseCapture();
#if PLATFORM_MAC
        if (bViewportHasSlateCapture)
        {
            ViewportClient->Viewport->CaptureMouse(true);
            ViewportClient->Viewport->LockMouseToViewport(true);
        }
        else
        {
            ViewportClient->Viewport->LockMouseToViewport(false);
        }
#else
        const bool bAppActive = !FSlateApplication::IsInitialized() || FSlateApplication::Get().IsActive();
        if (bViewportHasSlateCapture || bAppActive)
        {
            ViewportClient->Viewport->CaptureMouse(true);
            ViewportClient->Viewport->LockMouseToViewport(true);
        }
        else
        {
            ViewportClient->Viewport->LockMouseToViewport(false);
        }
#endif
    }
}

void APlayerCharacterController::OpenSimulationChat()
{
    auto* Manager = UGameManagerSubSystem::GetSubSystem(this);
    if (!bEnableSimulationChat || !IsLocalController() || !Manager || Manager->IsWorldLoading()
        || Manager->GetGamePaused() || bUIInputMode || !GetPawn() || bMenuWorldTravelPending) return;
    if (!IsValid(SimulationChat)) SimulationChat = CreateWidget<USimulatorChatWidget>(this, USimulatorChatWidget::StaticClass());
    if (!SimulationChat) return;
    SimulationChat->SetInteractiveMode(true);
    ApplyVisibleCursorUIState(SimulationChat, true, false);
    SimulationChat->FocusInput();
}
void APlayerCharacterController::CloseSimulationChat()
{
    // Stamp pause debounce so the Escape key that closed chat never double-fires Input_PausePressed.
    LastPauseInputTime = FPlatformTime::Seconds();
    if (IsValid(SimulationChat))
    {
        SimulationChat->SetInteractiveMode(false);
        SimulationChat->SetVisibility(ESlateVisibility::Collapsed);
    }
    ApplyGameInputMode();
}

APlayerCharacterController::APlayerCharacterController() = default;

void APlayerCharacterController::ResolveCentralAssets()
{
    UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    if (!IsValid(Registry))
    {
        return;
    }

    InputMappingContext = Registry->PrimaryInputMappingContext.IsNull()
        ? nullptr : Registry->PrimaryInputMappingContext.LoadSynchronous();
    InputMappingPriority = Registry->PrimaryInputMappingPriority;

    AdditionalInputMappingContexts.Reset();
    AdditionalInputMappingContexts.Reserve(Registry->AdditionalInputMappingContexts.Num());
    for (const FV3DSimulatorInputMappingContextConfig& SoftConfig : Registry->AdditionalInputMappingContexts)
    {
        UInputMappingContext* Context = SoftConfig.MappingContext.IsNull()
            ? nullptr : SoftConfig.MappingContext.LoadSynchronous();
        if (!IsValid(Context))
        {
            continue;
        }

        FPlayerInputMappingContextConfig RuntimeConfig;
        RuntimeConfig.MappingContext = Context;
        RuntimeConfig.Priority = SoftConfig.Priority;
        AdditionalInputMappingContexts.Add(MoveTemp(RuntimeConfig));
    }

    const auto ResolveAction = [](const TSoftObjectPtr<UInputAction>& SoftAction) -> UInputAction*
    {
        return SoftAction.IsNull() ? nullptr : SoftAction.LoadSynchronous();
    };

    MoveAction = ResolveAction(Registry->MoveAction);
    LookAction = ResolveAction(Registry->LookAction);
    JumpAction = ResolveAction(Registry->JumpAction);
    SprintAction = ResolveAction(Registry->SprintAction);
    CrouchAction = ResolveAction(Registry->CrouchAction);
    InteractAction = ResolveAction(Registry->InteractAction);
    ToggleFirstPersonAction = ResolveAction(Registry->ToggleFirstPersonAction);
    ChangeCharacterAction = ResolveAction(Registry->ChangeCharacterAction);
    ToolbarScrollAction = ResolveAction(Registry->ToolbarScrollAction);
    ToggleItemListAction = ResolveAction(Registry->ToggleItemListAction);
    ThrowAwayAction = ResolveAction(Registry->ThrowAwayAction);
    SnapAction = ResolveAction(Registry->SnapAction);
    VehicleMoveAction = ResolveAction(Registry->VehicleMoveAction);
    VehicleThrottleAction = ResolveAction(Registry->VehicleThrottleAction);
    VehicleSteeringAction = ResolveAction(Registry->VehicleSteeringAction);
    VehicleStopAction = ResolveAction(Registry->VehicleStopAction);
    PauseAction = ResolveAction(Registry->PauseAction);
    DebugAction = ResolveAction(Registry->DebugAction);
    ChatAction = ResolveAction(Registry->ChatAction);


}


void APlayerCharacterController::InitializeRegistryDrivenUI()
{
    UWorld* World = GetWorld();
    if (bRegistryUIInitializationStarted || !IsLocalController() || !GetLocalPlayer()
        || !IsValid(World) || !World->GetGameViewport())
    {
        return;
    }

    bRegistryUIInitializationStarted = true;
    const uint64 Generation = ++RegistryUIPreloadGeneration;
    const TWeakObjectPtr<UWorld> StartupWorld(World);
    UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    TArray<FSoftObjectPath> Paths;
    if (IsValid(Registry))
    {
        Registry->EnsureMenuDefaults();
        for (const FSoftObjectPath& Path : {Registry->CreatorHUDWidgetClass.ToSoftObjectPath(),
                Registry->DebugWidgetClass.ToSoftObjectPath(), Registry->PauseMenuWidgetClass.ToSoftObjectPath(),
                Registry->LoadingWidgetClass.ToSoftObjectPath()})
            if (Path.IsValid()) Paths.AddUnique(Path);
    }
    const TWeakObjectPtr<APlayerCharacterController> WeakThis(this);
    if (!Paths.IsEmpty())
    {
        FScopedSimulatorLoadCheckpoint Checkpoint(TEXT("Queue gameplay UI packages"));
        RegistryUIPreloadHandle = UAssetManager::GetStreamableManager().RequestAsyncLoad(Paths,
            FStreamableDelegate::CreateLambda([WeakThis, StartupWorld, Generation]()
            {
                if (APlayerCharacterController* Controller = WeakThis.Get())
                    Controller->CompleteRegistryDrivenUIInitialization(Generation, StartupWorld);
            }));
        if (RegistryUIPreloadHandle.IsValid()) return;
        UE_LOG(LogTemp, Warning, TEXT("Startup UI preload could not be queued; using available classes and native HUD defaults."));
    }
    World->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this,
        [this, StartupWorld, Generation]()
        {
            CompleteRegistryDrivenUIInitialization(Generation, StartupWorld);
        }));
}

void APlayerCharacterController::CancelRegistryDrivenUIInitialization()
{
    ++RegistryUIPreloadGeneration;
    if (RegistryUIPreloadHandle.IsValid())
    {
        RegistryUIPreloadHandle->CancelHandle();
        RegistryUIPreloadHandle.Reset();
    }
}

void APlayerCharacterController::CompleteRegistryDrivenUIInitialization(
    const uint64 ExpectedGeneration, const TWeakObjectPtr<UWorld> StartupWorld)
{
    if (RegistryUIPreloadGeneration != ExpectedGeneration) return;
    if (IsActorBeingDestroyed() || !IsLocalController() || !GetLocalPlayer()
        || !StartupWorld.IsValid() || GetWorld() != StartupWorld.Get() || !GetWorld()->GetGameViewport())
    {
        CancelRegistryDrivenUIInitialization();
        return;
    }
    // Keep successfully loaded classes pinned until the widgets' UPROPERTY references adopt them.
    TSharedPtr<FStreamableHandle> CompletedHandle = MoveTemp(RegistryUIPreloadHandle);
    FScopedSimulatorLoadCheckpoint Checkpoint(TEXT("Create loaded gameplay UI"));
    UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    if (!IsValid(SubSystem)) SubSystem = UGameManagerSubSystem::GetSubSystem(this);
    if (!IsValid(Registry))
    {
        UE_LOG(LogTemp, Warning, TEXT("AssetRegistry unavailable; using native gameplay HUD defaults."));
    }

    const auto AddTopLevelWidget = [](UUserWidget* Widget, const int32 ZOrder)
    {
        if (IsValid(Widget) && !Widget->IsInViewport())
        {
            Widget->AddToPlayerScreen(ZOrder);
        }
    };

    // Native defaults keep every HUD available when a stale or missing Blueprint is configured.
    const auto ResolveWidgetClass = [](UClass* Candidate, UClass* NativeClass)
    {
        return IsUsablePlayerWidgetClass(Candidate, NativeClass) ? Candidate : NativeClass;
    };

    if (!IsValid(CreatorHUDWidget))
    {
        UClass* WidgetClass = ResolveWidgetClass(IsValid(Registry) ? Registry->CreatorHUDWidgetClass.Get() : nullptr, UCreatorHUDWidget::StaticClass());
        UCreatorHUDWidget* Widget = CreateWidget<UCreatorHUDWidget>(this, WidgetClass);
        SetCreatorHUDWidget(Widget);
        AddTopLevelWidget(Widget, 5);
    }

    // This HUD has no Blueprint dependency, including in projects with an older central registry.
    if (!IsValid(SurvivalHUDWidget))
    {
        SurvivalHUDWidget = CreateWidget<USurvivalHUDWidget>(this, USurvivalHUDWidget::StaticClass());
        AddTopLevelWidget(SurvivalHUDWidget, 10);
        RefreshSurvivalHUD();
    }
    if (!IsValid(TouchControlsWidget))
    {
        TouchControlsWidget = CreateWidget<UTouchControlsWidget>(this, UTouchControlsWidget::StaticClass());
        AddTopLevelWidget(TouchControlsWidget, 15);
        RefreshTouchControlsHUD();
    }

    if (!IsValid(DebugWidget) || !DebugWidget->IsA<UDebugHUDWidget>())
    {
        if (IsValid(DebugWidget)) DebugWidget->RemoveFromParent();
        UClass* WidgetClass = ResolveWidgetClass(IsValid(Registry) ? Registry->DebugWidgetClass.Get() : nullptr, UDebugHUDWidget::StaticClass());
        UDebugHUDWidget* Widget = CreateWidget<UDebugHUDWidget>(this, WidgetClass);
        SetDebugWidget(Widget);
        AddTopLevelWidget(Widget, 40);
    }

    if (!IsValid(PauseMenuWidget))
    {
        UClass* WidgetClass = ResolveWidgetClass(IsValid(Registry) ? Registry->PauseMenuWidgetClass.Get() : nullptr, UPauseMenuWidget::StaticClass());
        UPauseMenuWidget* Widget = CreateWidget<UPauseMenuWidget>(this, WidgetClass);
        SetPauseMenuWidget(Widget);
        AddTopLevelWidget(Widget, 50);
    }

    if (IsValid(SubSystem) && !SubSystem->HasLoadingWidget())
    {
        UClass* WidgetClass = ResolveWidgetClass(IsValid(Registry) ? Registry->LoadingWidgetClass.Get() : nullptr, ULoadingHUDWidget::StaticClass());
        ULoadingHUDWidget* Widget = CreateWidget<ULoadingHUDWidget>(this, WidgetClass);
        if (IsValid(Widget))
        {
            Widget->SetVisibility(ESlateVisibility::Collapsed);
            AddTopLevelWidget(Widget, 100);
            SubSystem->SetLoadingWidget(Widget);
        }
    }
}

void APlayerCharacterController::BeginPlay()
{
    Super::BeginPlay();
    CancelRegistryDrivenUIInitialization();
    bRegistryUIInitializationStarted = false;
    bMenuWorldTravelPending = false;
    bGameplayInputSuppressed = false;
    GetWorldTimerManager().ClearTimer(MenuWorldTravelWatchdogHandle);
    GetWorldTimerManager().ClearTimer(GameplayInputRecoveryHandle);

    // APlayerController ignore-input calls are stack based. Clear any stale state before the
    // loading/UI flow starts so repeated mode callbacks cannot leave keyboard and mouse look locked.
    ResetIgnoreMoveInput();
    ResetIgnoreLookInput();
    ResolveCentralAssets();
    if (!IsValid(SubSystem))
    {
        SubSystem = UGameManagerSubSystem::GetSubSystem(this);
    }
    InitializeRegistryDrivenUI();

    // Snapshot the initial state so the update hook can detect the first completed loading/pause
    // transition instead of repeatedly forcing input mode every frame.
    bPrevWorldLoading = IsValid(SubSystem) && SubSystem->IsWorldLoading();
    bPrevGamePaused = IsValid(SubSystem) && SubSystem->GetGamePaused();

    if (bApplyInputMappingContextsOnBeginPlay)
    {
        ApplyConfiguredInputMappingContexts();
    }

    // Authority/standalone runtime initialization is owned exclusively by SingleplayGameMode /
    // MultiplayGameMode. A network client has no GameMode instance, so only the client schedules a
    // next-tick render-session reconciliation after GameState/replicated world state can begin arriving.
    if (GetNetMode() == NM_Client)
    {
        GetWorldTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this, [this]()
        {
            if (IsValid(this) && !IsActorBeingDestroyed())
            {
                GetGameManager();
            }
        }));
    }

    if (bForceGameInputModeOnBeginPlay)
    {
        if (IsValid(SubSystem) && SubSystem->IsWorldLoading())
        {
            ApplyLoadingInputMode(nullptr);
        }
        else
        {
            ApplyGameInputMode();
        }

        GetWorldTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this, [this]()
        {
            if (IsValid(SubSystem) && SubSystem->IsWorldLoading())
            {
                ApplyLoadingInputMode(nullptr);
                return;
            }

            if (bUIInputMode || (IsValid(SubSystem) && SubSystem->GetGamePaused()))
            {
                return;
            }

            // Keep GameOnly input by default even while the Creator HUD is visible.
            ApplyGameInputMode();
        }));
    }

    if (UGameUpdateSubSystem* GameUpdate = UGameUpdateSubSystem::Get(this))
    {
        GameUpdateTickHandle = GameUpdate->RegisterUpdate(
            this,
            [WeakThis = TWeakObjectPtr<APlayerCharacterController>(this)](const float DeltaSeconds)
            {
                if (APlayerCharacterController* StrongThis = WeakThis.Get())
                {
                    StrongThis->UpdateFromGameUpdate(DeltaSeconds);
                }
            },
            1);
    }
}


void APlayerCharacterController::SetCreatorHUDWidget(UCreatorHUDWidget* InWidget)
{
    CreatorHUDWidget = InWidget;
}

void APlayerCharacterController::SetDebugWidget(UUserWidget* InWidget)
{
    DebugWidget = InWidget;
    if (IsValid(DebugWidget))
    {
        DebugWidget->SetVisibility(ESlateVisibility::Collapsed);
    }
    bIsDebug = false;
}

void APlayerCharacterController::SetPauseMenuWidget(UPauseMenuWidget* InWidget)
{
    PauseMenuWidget = InWidget;
    if (IsValid(PauseMenuWidget))
    {
        PauseMenuWidget->SetVisibility(ESlateVisibility::Collapsed);
    }
}

void APlayerCharacterController::SetSettingsMenuWidget(USettingsMenuWidget* InWidget)
{
    if (IsValid(SettingsMenuWidget))
    {
        SettingsMenuWidget->OnCloseRequested.RemoveDynamic(
            this, &APlayerCharacterController::ReturnToPauseMenuFromSettings);
    }

    SettingsMenuWidget = InWidget;
    if (IsValid(SettingsMenuWidget))
    {
        SettingsMenuWidget->OnCloseRequested.RemoveDynamic(
            this, &APlayerCharacterController::ReturnToPauseMenuFromSettings);
        SettingsMenuWidget->OnCloseRequested.AddDynamic(
            this, &APlayerCharacterController::ReturnToPauseMenuFromSettings);
        SettingsMenuWidget->SetVisibility(ESlateVisibility::Collapsed);
    }
}

void APlayerCharacterController::RemoveCreatorHUD()
{
    if (IsValid(CreatorHUDWidget))
    {
        CreatorHUDWidget->SetVisibility(ESlateVisibility::Collapsed);
    }
}

void APlayerCharacterController::SetupInputComponent()
{
    Super::SetupInputComponent();
    ResolveCentralAssets();
    if (bApplyInputMappingContextsOnBeginPlay)
    {
        ApplyConfiguredInputMappingContexts();
    }
    BindConfiguredInputActions();
    BindDirectMouseInputs();
    if (InputComponent)
    {
        if (bEnableSimulationChat)
        {
            InputComponent->BindKey(EKeys::Enter, IE_Pressed, this, &APlayerCharacterController::Input_ChatPressed);
        }
        FInputKeyBinding& EscapeBinding = InputComponent->BindKey(EKeys::Escape, IE_Pressed, this, &APlayerCharacterController::Input_PausePressed);
        EscapeBinding.bExecuteWhenPaused = true;
    }
}

void APlayerCharacterController::BeginPlayingState()
{
    Super::BeginPlayingState();
    if (bApplyInputMappingContextsOnBeginPlay)
    {
        ApplyConfiguredInputMappingContexts();
    }

    // BeginPlayingState runs after possession and input-component initialization. Reassert gameplay
    // focus here because a loading widget created during BeginPlay may have consumed keyboard focus.
    if (IsLocalController() && !bMenuWorldTravelPending)
    {
        if (!IsValid(SubSystem))
        {
            SubSystem = UGameManagerSubSystem::GetSubSystem(this);
        }

        if (!bUIInputMode && (!IsValid(SubSystem) || (!SubSystem->IsWorldLoading() && !SubSystem->GetGamePaused())))
        {
            ApplyGameInputMode();
        }
    }

    if (bLogInputSetup)
    {
        PrintInputSetupStatus();
    }
}

void APlayerCharacterController::OnPossess(APawn* InPawn)
{
    Super::OnPossess(InPawn);

    RegisterPrimaryCharacterPawn(InPawn);
    RefreshAuthoritativePlayerHealthDisplay();
    RefreshSurvivalHUD();

    // Ensure mapping contexts are active first without disturbing held keys, then refresh held movement state.
    if (bApplyInputMappingContextsOnBeginPlay)
    {
        ApplyConfiguredInputMappingContexts();
    }
    ClearLatchedMovementInput();

    if (!IsLocalController() || bMenuWorldTravelPending)
    {
        return;
    }

    if (UWorld* World = GetWorld())
    {
        GameplayInputRecoveryHandle = World->GetTimerManager().SetTimerForNextTick(
            FTimerDelegate::CreateWeakLambda(this, [this]()
            {
                if (!IsValid(SubSystem))
                {
                    SubSystem = UGameManagerSubSystem::GetSubSystem(this);
                }

                if (IsValid(SubSystem))
                {
                    SubSystem->ApplyPendingInitialPlayerControlRotation(this);
                }

                if (!bUIInputMode && (!IsValid(SubSystem) || (!SubSystem->IsWorldLoading() && !SubSystem->GetGamePaused())))
                {
                    if (bGameplayInputSuppressed || IsMoveInputIgnored() || IsLookInputIgnored() || !bAnyInputMappingContextApplied)
                    {
                        ApplyGameInputMode();
                    }
                    else
                    {
                        ReapplyHeldGameplayInput();
                    }
                }
            }));
    }
}

void APlayerCharacterController::OnUnPossess()
{
    Super::OnUnPossess();
    RefreshSurvivalHUD();
}

void APlayerCharacterController::AcknowledgePossession(APawn* InPawn)
{
    Super::AcknowledgePossession(InPawn);
    RegisterPrimaryCharacterPawn(InPawn);
    RefreshSurvivalHUD();
}

void APlayerCharacterController::RegisterPrimaryCharacterPawn(APawn* InPawn)
{
    if (!IsValid(SubSystem))
    {
        SubSystem = UGameManagerSubSystem::GetSubSystem(this);
    }

    UWorld* World = GetWorld();
    const bool bIsFirstPlayerController =
        World && World->GetFirstPlayerController() == this;
    if (bIsFirstPlayerController)
    {
        if (ACharacterController* PlayerCharacter = Cast<ACharacterController>(InPawn))
        {
            // Register only the primary character after possession has established ownership.
            // The next-tick callback below runs after FinishRestartPlayer's rotation override.
            if (IsValid(SubSystem))
            {
                SubSystem->SetPlayerActor(PlayerCharacter);
                USceneComponent* FollowCamera = PlayerCharacter->GetFollowCameraComponent();
                SubSystem->SetCameraComponent(FollowCamera);
                UGameInstance* const GameInstance = GetGameInstance();
                if (UWeatherSubsystem* Weather = GameInstance
                    ? GameInstance->GetSubsystem<UWeatherSubsystem>() : nullptr)
                {
                    Weather->SetWeatherCamera(FollowCamera);
                }
            }
        }
    }
}

void APlayerCharacterController::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    CancelRegistryDrivenUIInitialization();
    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(MenuWorldTravelWatchdogHandle);
        World->GetTimerManager().ClearTimer(GameplayInputRecoveryHandle);
    }

    if (UGameUpdateSubSystem* GameUpdate = UGameUpdateSubSystem::Get(this))
    {
        GameUpdate->UnregisterUpdate(GameUpdateTickHandle);
    }
    GameUpdateTickHandle = INDEX_NONE;

    if (IsValid(SettingsMenuWidget))
    {
        SettingsMenuWidget->OnCloseRequested.RemoveDynamic(this, &APlayerCharacterController::ReturnToPauseMenuFromSettings);
    }
    if (IsValid(SimulationChat)) SimulationChat->RemoveFromParent();
    SimulationChat = nullptr;
    if (IsValid(CreatorHUDWidget)) CreatorHUDWidget->RemoveFromParent();
    if (IsValid(SurvivalHUDWidget)) SurvivalHUDWidget->RemoveFromParent();
    if (IsValid(TouchControlsWidget))
    {
        TouchControlsWidget->ResetTransientTouchInputs(true);
        TouchControlsWidget->RemoveFromParent();
    }
    if (IsValid(DebugWidget)) DebugWidget->RemoveFromParent();
    if (IsValid(PauseMenuWidget)) PauseMenuWidget->RemoveFromParent();
    if (IsValid(SettingsMenuWidget)) SettingsMenuWidget->RemoveFromParent();
    CreatorHUDWidget = nullptr;
    SurvivalHUDWidget = nullptr;
    TouchControlsWidget = nullptr;
    DebugWidget = nullptr;
    PauseMenuWidget = nullptr;
    SettingsMenuWidget = nullptr;
    RuntimeInputMappingContext = nullptr;

    Super::EndPlay(EndPlayReason);
}


void APlayerCharacterController::UpdateFromGameUpdate(float DeltaSeconds)
{
    if (!IsValid(SubSystem))
    {
        SubSystem = UGameManagerSubSystem::GetSubSystem(this);
    }

    const bool bWorldLoadingNow = IsValid(SubSystem) && SubSystem->IsWorldLoading();
    const bool bGamePausedNow = IsValid(SubSystem) && SubSystem->GetGamePaused();

    // Recover when asynchronous world loading or pause ends, AND self-heal if an out-of-order
    // data/world load left gameplay input suppressed or UI mode active with no modal UI open.
    const bool bReturnedToGameplay =
        (bPrevWorldLoading && !bWorldLoadingNow) ||
        (bPrevGamePaused && !bGamePausedNow);
    const bool bStuckSuppressedInGameplay =
        !bWorldLoadingNow && !bGamePausedNow && !bMenuWorldTravelPending && IsLocalController()
        && IsValid(GetPawn()) && !HasActiveModalOrOverlayUI()
        && (bUIInputMode || bGameplayInputSuppressed || IsMoveInputIgnored() || IsLookInputIgnored());
    const bool bRecoveryPending = GetWorld() && GetWorld()->GetTimerManager().IsTimerActive(GameplayInputRecoveryHandle);
    if ((bReturnedToGameplay || (bStuckSuppressedInGameplay && !bRecoveryPending))
        && !bWorldLoadingNow && !bGamePausedNow && !bMenuWorldTravelPending)
    {
        ApplyGameInputMode();
    }

    bPrevWorldLoading = bWorldLoadingNow;
    bPrevGamePaused = bGamePausedNow;

    if (HasAuthority())
    {
        if (FMath::IsFinite(DeltaSeconds) && DeltaSeconds > 0.0f)
            HealthDisplayRefreshElapsed += DeltaSeconds;
        if (HealthDisplayRefreshElapsed >= 0.1f)
        {
            HealthDisplayRefreshElapsed = 0.0f;
            RefreshAuthoritativePlayerHealthDisplay();
        }
    }
    // Keep physically held movement keys responsive immediately after ragdoll recovery or
    // vehicle possession even if Enhanced Input skipped a Triggered frame during transition.
    if (!bUIInputMode && !bWorldLoadingNow && !bGamePausedNow && !bMenuWorldTravelPending
        && IsLocalController() && !bGameplayInputSuppressed && !IsMoveInputIgnored()
        && LastEnhancedMoveFrame != GFrameCounter)
    {
        ReapplyHeldGameplayInput();
    }

    RefreshSurvivalHUD();
    RefreshCreatorHUDVisibility();
    RefreshTouchControlsHUD();
    UpdateAutoFollowCamera(DeltaSeconds);
}

void APlayerCharacterController::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
    Super::GetLifetimeReplicatedProps(OutLifetimeProps);
    DOREPLIFETIME_CONDITION(APlayerCharacterController, PlayerHealthDisplayState, COND_OwnerOnly);
}

void APlayerCharacterController::RefreshAuthoritativePlayerHealthDisplay()
{
    if (!HasAuthority()) return;

    FPlayerHealthDisplayState NextState;
    const UGameManagerSubSystem* Manager = IsValid(SubSystem)
        ? SubSystem.Get() : UGameManagerSubSystem::FindGameManager(this);
    const UWorldData* WorldData = IsValid(Manager) ? Manager->GetWorldData() : nullptr;
    const UPlayerData* PlayerData = IsValid(Manager) ? Manager->GetPlayerData() : nullptr;
    if (IsValid(Manager) && IsValid(WorldData) && !Manager->IsWorldLoading())
    {
        NextState.bSurvivalMode = Manager->GetPlayMode() == EPlayMode::RealLife;
        const float MaximumHealth = (FMath::IsFinite(WorldData->Gameplay.PlayerMaxHealth) && WorldData->Gameplay.PlayerMaxHealth > 0.0f)
            ? WorldData->Gameplay.PlayerMaxHealth
            : 100.0f;

        // Look up the active player record ("Player" by default), falling back to WorldData->Player filename,
        // and defaulting to full MaximumHealth if no saved record exists yet so Survival HUD always appears.
        const FWorldPlayerRecord* Record = nullptr;
        if (IsValid(PlayerData))
        {
            Record = PlayerData->FindPlayer(Manager->GetActivePlayerId());
            if (!Record && !WorldData->Player.IsEmpty())
            {
                Record = PlayerData->FindPlayer(FPaths::GetCleanFilename(WorldData->Player));
            }
            if (!Record)
            {
                Record = PlayerData->FindPlayer(TEXT("Player"));
            }
        }

        const float ResolvedHealth = (Record && FMath::IsFinite(Record->Health))
            ? FMath::Clamp(Record->Health, 0.0f, MaximumHealth)
            : MaximumHealth;

        NextState.bHasState = true;
        NextState.MaximumHealth = MaximumHealth;
        NextState.CurrentHealth = ResolvedHealth;
    }

    if (PlayerHealthDisplayState.bHasState != NextState.bHasState
        || PlayerHealthDisplayState.bSurvivalMode != NextState.bSurvivalMode
        || PlayerHealthDisplayState.CurrentHealth != NextState.CurrentHealth
        || PlayerHealthDisplayState.MaximumHealth != NextState.MaximumHealth)
    {
        PlayerHealthDisplayState = NextState;
        ForceNetUpdate();
        RefreshSurvivalHUD();
    }
}

void APlayerCharacterController::OnRep_PlayerHealthDisplayState()
{
    RefreshSurvivalHUD();
}

void APlayerCharacterController::RefreshSurvivalHUD()
{
    if (!IsValid(SurvivalHUDWidget)) return;
    const bool bShowHealth = IsLocalController() && IsValid(GetPawn())
        && PlayerHealthDisplayState.bHasState && PlayerHealthDisplayState.bSurvivalMode
        && IsValid(SubSystem) && !SubSystem->IsWorldLoading() && !SubSystem->GetGamePaused()
        && !bUIInputMode && !bMenuWorldTravelPending
        && !(IsValid(SimulationChat) && SimulationChat->IsInteractiveOpen());
    const ESlateVisibility Visibility = bShowHealth
        ? ESlateVisibility::HitTestInvisible : ESlateVisibility::Collapsed;
    if (SurvivalHUDWidget->GetVisibility() != Visibility) SurvivalHUDWidget->SetVisibility(Visibility);
    if (bShowHealth)
        SurvivalHUDWidget->SetHealth(PlayerHealthDisplayState.CurrentHealth, PlayerHealthDisplayState.MaximumHealth);
}

bool APlayerCharacterController::IsAutoFollowCameraEnabled() const
{
    const UGameManagerSubSystem* Manager = IsValid(SubSystem.Get())
        ? SubSystem.Get() : UGameManagerSubSystem::FindGameManager(this);
    const UGameSettings* Settings = IsValid(Manager) ? Manager->GetGameSettings() : nullptr;
    return IsValid(Settings) && Settings->bAutoFollowPlayerFacingCamera;
}

void APlayerCharacterController::RefreshCreatorHUDVisibility()
{
    if (!IsLocalController() || !IsValid(CreatorHUDWidget))
    {
        return;
    }

    const bool bHideForPauseOrOverlay = !IsValid(GetPawn())
        || (IsValid(SubSystem) && (SubSystem->IsWorldLoading() || SubSystem->GetGamePaused()))
        || bMenuWorldTravelPending
        || (IsValid(PauseMenuWidget) && PauseMenuWidget->IsVisible())
        || (IsValid(SettingsMenuWidget) && SettingsMenuWidget->IsVisible());

    const ESlateVisibility TargetVisibility = bHideForPauseOrOverlay
        ? ESlateVisibility::Collapsed
        : ESlateVisibility::SelfHitTestInvisible;
    const bool bVisibilityChanged = CreatorHUDWidget->GetVisibility() != TargetVisibility;
    if (bVisibilityChanged)
    {
        CreatorHUDWidget->SetVisibility(TargetVisibility);
    }
    const bool bTouchNow = IsTouchInterfaceEnabled();
    if (!bHideForPauseOrOverlay && (bVisibilityChanged || bTouchNow != bPrevTouchInterfaceEnabled))
    {
        bPrevTouchInterfaceEnabled = bTouchNow;
        CreatorHUDWidget->RefreshToolbar();
    }
}

void APlayerCharacterController::UpdateAutoFollowCamera(const float DeltaSeconds)
{
    if (!IsLocalController() || bUIInputMode || bMenuWorldTravelPending
        || !FMath::IsFinite(DeltaSeconds) || DeltaSeconds <= 0.0f)
    {
        return;
    }

    if (IsValid(SubSystem) && (SubSystem->IsWorldLoading() || SubSystem->GetGamePaused()))
    {
        return;
    }

    APawn* ControlledPawn = GetPawn();
    if (!IsValid(ControlledPawn))
    {
        return;
    }

    if (!IsAutoFollowCameraEnabled())
    {
        bAutoFollowAnchorInitialized = false;
        AutoFollowTrackedPawn.Reset();
        AutoFollowAirborneSeconds = 0.0f;
        AutoFollowSmoothedVelZ = 0.0f;
        return;
    }

    // While aiming, the player's crosshair owns the camera orientation; rotating the character
    // toward an aimed target must not swing the camera.
    if (IsValid(SubSystem) && SubSystem->IsPlacementAimActive())
    {
        return;
    }

    if (AVehiclePawn* DrivingVehicle = Cast<AVehiclePawn>(ControlledPawn))
    {
        const UWorld* CamWorld = GetWorld();
        const double NowSec = CamWorld ? CamWorld->GetTimeSeconds() : FPlatformTime::Seconds();
        if ((NowSec - LastVehicleLookInputTime) < 1.15)
        {
            return;
        }
        const FVector VehVel = DrivingVehicle->GetVelocity();
        const float PlanarSpeedSq = VehVel.SizeSquared2D();

        const FVector VehForward = DrivingVehicle->GetActorForwardVector();
        const float SignedForwardSpeed = FVector::DotProduct(VehVel, VehForward);
        // Follow forward heading when moving forward; softly follow travel direction when moving at speed.
        FVector FollowDir = VehForward;
        if (PlanarSpeedSq > FMath::Square(180.0f))
        {
            const FVector VelDir = FVector(VehVel.X, VehVel.Y, 0.0f).GetSafeNormal();
            if (!VelDir.IsNearlyZero())
            {
                FollowDir = (SignedForwardSpeed >= -60.0f)
                    ? FMath::Lerp(FVector(VehForward.X, VehForward.Y, 0.0f).GetSafeNormal(), VelDir, 0.45f).GetSafeNormal()
                    : VelDir;
            }
        }
        if (FollowDir.IsNearlyZero() || FollowDir.ContainsNaN())
        {
            return;
        }

        const FRotator CurrentRot = GetControlRotation();
        const float TargetYaw = FollowDir.Rotation().Yaw;
        const float TargetPitch = -10.0f;
        const float YawDelta = FMath::FindDeltaAngleDegrees(CurrentRot.Yaw, TargetYaw);
        const float PitchDelta = FMath::FindDeltaAngleDegrees(CurrentRot.Pitch, TargetPitch);
        if (FMath::Abs(YawDelta) < 1.2f && FMath::Abs(PitchDelta) < 1.0f)
        {
            return;
        }

        const float SpeedAlpha = FMath::Clamp(FMath::Sqrt(PlanarSpeedSq) / 1600.0f, 0.0f, 1.0f);
        const float FollowSpeed = FMath::Lerp(2.2f, 4.2f, SpeedAlpha);
        const FRotator DesiredRot(TargetPitch, TargetYaw, CurrentRot.Roll);
        const FRotator NewRot = FMath::RInterpTo(CurrentRot, DesiredRot, FMath::Clamp(DeltaSeconds, 0.0f, 0.1f), FollowSpeed);
        if (!NewRot.ContainsNaN())
        {
            SetControlRotation(NewRot);
        }
        return;
    }

    // Super Mario 64-style independent Lakitu tether camera:
    // The camera maintains its own world-space anchor and orbits lazily only as the character
    // moves through space, never snapping rigidly to the character's facing rotation.
    const float ClampedDt = FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
    FVector PawnPos = ControlledPawn->GetActorLocation();
    FVector Vel = ControlledPawn->GetVelocity();
    bool bAirborne = false;
    bool bRagdollAirborne = false;

    if (ACharacterController* CharCtrl = Cast<ACharacterController>(ControlledPawn))
    {
        if (const UCharacterComponent* CharComp = CharCtrl->GetCharacterComponent();
            IsValid(CharComp) && CharComp->IsRagdollActive())
        {
            const FCharacterRagdollEnvironmentState RagdollEnv = CharComp->GetRagdollEnvironmentState();
            if (!RagdollEnv.RagdollReferenceLocation.IsNearlyZero() && !RagdollEnv.RagdollReferenceLocation.ContainsNaN())
            {
                PawnPos = RagdollEnv.RagdollReferenceLocation;
            }
            if (const USkeletalMeshComponent* SkelMesh = CharCtrl->GetMesh(); IsValid(SkelMesh))
            {
                const FVector RagdollVel = SkelMesh->GetPhysicsLinearVelocity();
                if (!RagdollVel.ContainsNaN())
                {
                    Vel = RagdollVel;
                }
            }
            bRagdollAirborne = !RagdollEnv.bIsOnGround && !RagdollEnv.bIsInWater;
            bAirborne = bRagdollAirborne;
        }
        else if (const UCharacterMovementComponent* MoveComp = CharCtrl->GetCharacterMovement(); IsValid(MoveComp))
        {
            bAirborne = MoveComp->IsFalling() || MoveComp->IsFlying();
        }
    }
    else if (const ACharacter* CharPawn = Cast<ACharacter>(ControlledPawn))
    {
        if (const UCharacterMovementComponent* MoveComp = CharPawn->GetCharacterMovement(); IsValid(MoveComp))
        {
            bAirborne = MoveComp->IsFalling() || MoveComp->IsFlying();
        }
    }

    const FRotator CurrentRot = GetControlRotation();
    if (PawnPos.ContainsNaN() || Vel.ContainsNaN() || CurrentRot.ContainsNaN())
    {
        return;
    }

    constexpr double IdealTetherDistCm = 440.0;
    constexpr double MinTetherDistCm = 240.0;
    constexpr double TeleportResetDistSq = 2500.0 * 2500.0;

    const FVector CurrentCamFwdXY = FVector(FMath::Cos(FMath::DegreesToRadians(CurrentRot.Yaw)),
                                            FMath::Sin(FMath::DegreesToRadians(CurrentRot.Yaw)),
                                            0.0).GetSafeNormal();
    const bool bNeedAnchorReset = !bAutoFollowAnchorInitialized
        || AutoFollowTrackedPawn.Get() != ControlledPawn
        || FVector::DistSquared2D(PawnPos, AutoFollowAnchorPos) > TeleportResetDistSq;
    if (bNeedAnchorReset)
    {
        const FVector InitFwd = CurrentCamFwdXY.IsNearlyZero() ? FVector::ForwardVector : CurrentCamFwdXY;
        AutoFollowAnchorPos = PawnPos - InitFwd * IdealTetherDistCm;
        AutoFollowTrackedPawn = ControlledPawn;
        bAutoFollowAnchorInitialized = true;
        AutoFollowAirborneSeconds = 0.0f;
        AutoFollowSmoothedVelZ = 0.0f;
    }

    FVector ToPawnXY(PawnPos.X - AutoFollowAnchorPos.X, PawnPos.Y - AutoFollowAnchorPos.Y, 0.0);
    const double DistXY = ToPawnXY.Size();
    const double PlanarSpeed = FVector(Vel.X, Vel.Y, 0.0).Size();

    if (DistXY > IdealTetherDistCm)
    {
        const FVector DirToPawn = ToPawnXY / DistXY;
        const FVector DesiredAnchorXY(PawnPos.X - DirToPawn.X * IdealTetherDistCm,
                                      PawnPos.Y - DirToPawn.Y * IdealTetherDistCm,
                                      PawnPos.Z);
        AutoFollowAnchorPos.X = FMath::FInterpTo(AutoFollowAnchorPos.X, DesiredAnchorXY.X, ClampedDt, 6.5);
        AutoFollowAnchorPos.Y = FMath::FInterpTo(AutoFollowAnchorPos.Y, DesiredAnchorXY.Y, ClampedDt, 6.5);
    }
    else if (DistXY < MinTetherDistCm)
    {
        // Character walked toward the camera: gently back the camera away along its current view
        // axis without violently whipping yaw 180 degrees around the character.
        const FVector BackDir = CurrentCamFwdXY.IsNearlyZero() ? FVector::ForwardVector : CurrentCamFwdXY;
        const FVector DesiredAnchorXY(PawnPos.X - BackDir.X * MinTetherDistCm,
                                      PawnPos.Y - BackDir.Y * MinTetherDistCm,
                                      PawnPos.Z);
        AutoFollowAnchorPos.X = FMath::FInterpTo(AutoFollowAnchorPos.X, DesiredAnchorXY.X, ClampedDt, 4.5);
        AutoFollowAnchorPos.Y = FMath::FInterpTo(AutoFollowAnchorPos.Y, DesiredAnchorXY.Y, ClampedDt, 4.5);
    }
    AutoFollowAnchorPos.Z = FMath::FInterpTo(AutoFollowAnchorPos.Z, PawnPos.Z, ClampedDt, 4.0);

    // Compute independent camera yaw from the world-space tether vector (anchor -> pawn).
    const FVector TetherDirXY(PawnPos.X - AutoFollowAnchorPos.X, PawnPos.Y - AutoFollowAnchorPos.Y, 0.0);
    float TargetYaw = CurrentRot.Yaw;
    if (TetherDirXY.SizeSquared() > 100.0)
    {
        TargetYaw = TetherDirXY.Rotation().Yaw;
    }

    // While airborne in ragdoll, also smoothly align horizontal look direction with the ragdoll's
    // flight velocity so flying ragdolls naturally look toward where they are heading.
    if (bRagdollAirborne && PlanarSpeed > 110.0)
    {
        const float TravelYaw = FVector(Vel.X, Vel.Y, 0.0).Rotation().Yaw;
        const float YawBlend = FMath::Clamp(static_cast<float>((PlanarSpeed - 110.0) / 360.0), 0.0f, 1.0f);
        const float DiffToTravel = FMath::FindDeltaAngleDegrees(TargetYaw, TravelYaw);
        TargetYaw = FRotator::NormalizeAxis(TargetYaw + DiffToTravel * (0.65f * YawBlend));
    }

    // Natural, damped pitch:
    // - Grounded: look slightly upward toward the open horizon with gentle hill slope awareness.
    // - Airborne / Ragdoll Airborne: low-pass filter vertical velocity and ramp pitch authority
    //   gradually with airborne duration so routine short hops stay calm and smooth while long
    //   leaps, falls, and airborne ragdoll trajectories track travel direction naturally.
    if (bAirborne)
    {
        AutoFollowAirborneSeconds = FMath::Min(AutoFollowAirborneSeconds + ClampedDt, 5.0f);
        const float VelZFilterSpeed = bRagdollAirborne ? 3.5f : 2.6f;
        AutoFollowSmoothedVelZ = FMath::FInterpTo(AutoFollowSmoothedVelZ, static_cast<float>(Vel.Z), ClampedDt, VelZFilterSpeed);
    }
    else
    {
        AutoFollowAirborneSeconds = FMath::FInterpTo(AutoFollowAirborneSeconds, 0.0f, ClampedDt, 5.0f);
        AutoFollowSmoothedVelZ = FMath::FInterpTo(AutoFollowSmoothedVelZ, 0.0f, ClampedDt, 4.0f);
    }

    constexpr float GroundedBasePitch = 4.5f;
    float TargetPitch = GroundedBasePitch;
    if (bAirborne)
    {
        const double FilteredTotalSpeed = FMath::Sqrt(PlanarSpeed * PlanarSpeed + static_cast<double>(AutoFollowSmoothedVelZ) * AutoFollowSmoothedVelZ);
        if (FilteredTotalSpeed > 90.0)
        {
            // Larger horizontal floor (420 cm/s for normal jump, 280 cm/s for ragdoll flight)
            // prevents steep +/-40 deg whips during ordinary jumps.
            const double HorizRef = bRagdollAirborne ? 280.0 : 420.0;
            const float TravelPitch = static_cast<float>(FMath::RadiansToDegrees(
                FMath::Atan2(static_cast<double>(AutoFollowSmoothedVelZ), FMath::Max(PlanarSpeed, HorizRef))));
            const float SpeedWeight = FMath::Clamp(static_cast<float>((FilteredTotalSpeed - 90.0) / 420.0), 0.0f, 1.0f);
            const float FastFallBoost = FMath::Clamp((FMath::Abs(AutoFollowSmoothedVelZ) - 420.0f) / 450.0f, 0.0f, 1.0f);
            const float AirTimeRamp = bRagdollAirborne
                ? FMath::SmoothStep(0.05f, 0.35f, AutoFollowAirborneSeconds)
                : FMath::Max(FMath::SmoothStep(0.22f, 0.85f, AutoFollowAirborneSeconds), FastFallBoost * 0.85f);
            const float PitchWeight = SpeedWeight * AirTimeRamp;
            const float MinAirPitch = bRagdollAirborne ? -36.0f : -28.0f;
            const float MaxAirPitch = bRagdollAirborne ? 26.0f : 20.0f;
            TargetPitch = FMath::Lerp(GroundedBasePitch, FMath::Clamp(TravelPitch, MinAirPitch, MaxAirPitch), PitchWeight);
        }
    }
    else if (PlanarSpeed > 60.0)
    {
        // Gentle slope awareness while running on hills while keeping an open, slightly upward view.
        const float SlopePitch = static_cast<float>(FMath::RadiansToDegrees(FMath::Atan2(Vel.Z, PlanarSpeed)));
        TargetPitch = FMath::Clamp(GroundedBasePitch + SlopePitch * 0.22f, 1.5f, 12.0f);
    }

    const float YawDelta = FMath::FindDeltaAngleDegrees(CurrentRot.Yaw, TargetYaw);
    const float PitchDelta = FMath::FindDeltaAngleDegrees(CurrentRot.Pitch, TargetPitch);
    if (FMath::Abs(YawDelta) < 0.05f && FMath::Abs(PitchDelta) < 0.05f)
    {
        return;
    }

    const float YawErrorAlpha = FMath::Clamp(FMath::Abs(YawDelta) / 60.0f, 0.0f, 1.0f);
    const float YawInterpSpeed = bRagdollAirborne
        ? FMath::Lerp(2.8f, 5.2f, YawErrorAlpha)
        : FMath::Lerp(2.4f, 4.6f, YawErrorAlpha);
    const float PitchInterpSpeed = bRagdollAirborne ? 2.6f : (bAirborne ? 2.1f : 2.2f);

    const float CurrentPitchNorm = FRotator::NormalizeAxis(CurrentRot.Pitch);
    const float YawStepAlpha = FMath::Clamp(ClampedDt * YawInterpSpeed, 0.0f, 1.0f);
    const float NewYaw = FRotator::NormalizeAxis(CurrentRot.Yaw + YawDelta * YawStepAlpha);
    const float NewPitch = FMath::FInterpTo(CurrentPitchNorm, TargetPitch, ClampedDt, PitchInterpSpeed);
    const FRotator NewRot(FMath::Clamp(NewPitch, -65.0f, 50.0f), NewYaw, CurrentRot.Roll);
    if (!NewRot.ContainsNaN())
    {
        SetControlRotation(NewRot);
    }
}

bool APlayerCharacterController::IsTouchInterfaceEnabled() const
{
    const UGameManagerSubSystem* Manager = IsValid(SubSystem.Get())
        ? SubSystem.Get() : UGameManagerSubSystem::FindGameManager(this);
    const UGameSettings* Settings = IsValid(Manager) ? Manager->GetGameSettings() : nullptr;
    return IsValid(Settings) && Settings->bEnableTouchInterface;
}

void APlayerCharacterController::ApplyTouchGameplayInputMode()
{
    SetShowMouseCursor(true);
    CurrentMouseCursor = EMouseCursor::Default;
    bEnableTouchEvents = true;
    bEnableClickEvents = true;
    bEnableMouseOverEvents = true;
    FInputModeGameAndUI TouchInputMode;
    TouchInputMode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
    TouchInputMode.SetHideCursorDuringCapture(false);
    SetInputMode(TouchInputMode);
    if (UGameViewportClient* ViewportClient = GetWorld() ? GetWorld()->GetGameViewport() : nullptr)
    {
        ViewportClient->SetMouseCaptureMode(EMouseCaptureMode::NoCapture);
        ViewportClient->SetMouseLockMode(EMouseLockMode::DoNotLock);
        ViewportClient->SetHideCursorDuringCapture(false);
        if (ViewportClient->Viewport)
        {
            ViewportClient->Viewport->CaptureMouse(false);
            ViewportClient->Viewport->LockMouseToViewport(false);
        }
    }
    if (FSlateApplication::IsInitialized())
    {
        FSlateApplication::Get().ReleaseAllPointerCapture();
        FSlateApplication::Get().QueryCursor();
    }
}

void APlayerCharacterController::RefreshTouchControlsHUD()
{
    if (!IsLocalController())
    {
        return;
    }

    const bool bTouchEnabled = IsTouchInterfaceEnabled();
    if (bTouchEnabled && !IsValid(TouchControlsWidget))
    {
        TouchControlsWidget = CreateWidget<UTouchControlsWidget>(this, UTouchControlsWidget::StaticClass());
        if (IsValid(TouchControlsWidget))
        {
            TouchControlsWidget->AddToPlayerScreen(15);
        }
    }

    if (!IsValid(TouchControlsWidget))
    {
        return;
    }

    const bool bShowTouch = bTouchEnabled
        && IsValid(GetPawn())
        && IsValid(SubSystem) && !SubSystem->IsWorldLoading() && !SubSystem->GetGamePaused()
        && !bUIInputMode && !bMenuWorldTravelPending
        && !(IsValid(PauseMenuWidget) && PauseMenuWidget->IsVisible())
        && !(IsValid(SettingsMenuWidget) && SettingsMenuWidget->IsVisible())
        && !(IsValid(SimulationChat) && SimulationChat->IsInteractiveOpen());

    const ESlateVisibility TargetVisibility = bShowTouch ? ESlateVisibility::Visible : ESlateVisibility::Collapsed;
    if (TouchControlsWidget->GetVisibility() != TargetVisibility)
    {
        if (!bShowTouch)
        {
            TouchControlsWidget->ResetTransientTouchInputs(false);
        }
        TouchControlsWidget->SetVisibility(TargetVisibility);
    }
}

bool APlayerCharacterController::HasActiveModalOrOverlayUI(UUserWidget** OutFocusWidget) const
{
    if (OutFocusWidget)
    {
        *OutFocusWidget = nullptr;
    }

    if (UMultiplayerWorldSubSystem* Multiplayer = UMultiplayerWorldSubSystem::Get(this))
    {
        if (Multiplayer->CanCancelConnection())
        {
            return true;
        }
    }

    UGameManagerSubSystem* Manager = IsValid(SubSystem.Get())
        ? SubSystem.Get()
        : UGameManagerSubSystem::FindGameManager(this);

    if (IsValid(Manager) && Manager->IsWorldLoading())
    {
        return true;
    }

    if (IsValid(SettingsMenuWidget) && SettingsMenuWidget->IsInViewport() && SettingsMenuWidget->IsVisible())
    {
        if (OutFocusWidget) *OutFocusWidget = SettingsMenuWidget.Get();
        return true;
    }

    if (IsValid(PauseMenuWidget) && PauseMenuWidget->IsInViewport() && PauseMenuWidget->IsVisible())
    {
        if (OutFocusWidget) *OutFocusWidget = PauseMenuWidget.Get();
        return true;
    }

    if (IsValid(SimulationChat) && SimulationChat->IsInteractiveOpen())
    {
        if (OutFocusWidget) *OutFocusWidget = SimulationChat.Get();
        return true;
    }

    if (IsValid(Manager) && (Manager->IsItemListWindowOpen() || Manager->GetGamePaused()))
    {
        return true;
    }

    return false;
}

void APlayerCharacterController::ApplyVisibleCursorUIState(UUserWidget* WidgetToFocus, const bool bUseUIOnly, const bool bStopVelocity)
{
    // Cancel any queued next-tick gameplay recovery so it cannot flip cursor/input back to GameOnly.
    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(GameplayInputRecoveryHandle);
    }

    bUIInputMode = true;
    RefreshSurvivalHUD();
    RefreshCreatorHUDVisibility();
    RefreshTouchControlsHUD();

    // Set cursor visibility BEFORE SetInputMode / ReleaseAllPointerCapture so immediate Slate
    // cursor queries (especially on macOS / PIE) see ShouldShowMouseCursor() == true.
    SetShowMouseCursor(true);
    CurrentMouseCursor = EMouseCursor::Default;
    bEnableClickEvents = true;
    bEnableMouseOverEvents = true;

    // Non-focusable roots (e.g. loading screens) cause Slate warnings if passed to SetInputMode.
    UUserWidget* SafeFocusWidget = IsValid(WidgetToFocus) && WidgetToFocus->IsFocusable()
        ? WidgetToFocus
        : nullptr;
    if (bUseUIOnly)
    {
        UWidgetBlueprintLibrary::SetInputMode_UIOnlyEx(this, SafeFocusWidget, EMouseLockMode::DoNotLock, true);
    }
    else
    {
        UWidgetBlueprintLibrary::SetInputMode_GameAndUIEx(
            this,
            SafeFocusWidget,
            EMouseLockMode::DoNotLock,
            false,
            false);
    }

    // Enforce NoCapture and release OS-level viewport mouse capture/lock AFTER SetInputMode,
    // because FInputModeGameAndUI and packaged startup can leave FViewport::CaptureMouse(true) stuck.
    if (UGameViewportClient* ViewportClient = GetWorld() ? GetWorld()->GetGameViewport() : nullptr)
    {
        ViewportClient->SetMouseCaptureMode(EMouseCaptureMode::NoCapture);
        ViewportClient->SetMouseLockMode(EMouseLockMode::DoNotLock);
        ViewportClient->SetHideCursorDuringCapture(false);
        if (ViewportClient->Viewport)
        {
            ViewportClient->Viewport->CaptureMouse(false);
            ViewportClient->Viewport->LockMouseToViewport(false);
        }
    }
    if (FSlateApplication::IsInitialized())
    {
        FSlateApplication::Get().ReleaseAllPointerCapture();
        FSlateApplication::Get().QueryCursor();
    }

    StopGameplayMotionForUI(bStopVelocity);
    SetGameplayInputSuppressed(true);
}

bool APlayerCharacterController::IsGameplayInputReady() const
{
    if (bMenuWorldTravelPending || bUIInputMode || bGameplayInputSuppressed
        || IsMoveInputIgnored() || IsLookInputIgnored() || HasActiveModalOrOverlayUI())
    {
        return false;
    }
    const UWorld* World = GetWorld();
    if (!IsValid(World) || World->GetTimerManager().IsTimerActive(GameplayInputRecoveryHandle))
    {
        return false;
    }
    const APawn* ControlledPawn = GetPawn();
    return IsValid(ControlledPawn) && !ControlledPawn->IsActorBeingDestroyed();
}

void APlayerCharacterController::ApplyGameInputMode()
{
    // Late UI/Blueprint callbacks must not re-enable gameplay input during level travel.
    if (bMenuWorldTravelPending)
    {
        return;
    }

    if (IsValid(SubSystem) && SubSystem->IsWorldLoading())
    {
        ApplyLoadingInputMode(nullptr);
        return;
    }

    // Protect any still-open modal or overlay UI (Pause, Settings, Chat, Item List, Connection)
    // from async gameplay callbacks (ragdoll recovery, vehicle exit, world load completion).
    UUserWidget* ActiveOverlayWidget = nullptr;
    if (HasActiveModalOrOverlayUI(&ActiveOverlayWidget))
    {
        const bool bUseUIOnly =
            (IsValid(SimulationChat) && ActiveOverlayWidget == SimulationChat.Get()) ||
            (IsValid(SubSystem) && SubSystem->GetGamePaused()) ||
            (IsValid(PauseMenuWidget) && ActiveOverlayWidget == PauseMenuWidget.Get()) ||
            (IsValid(SettingsMenuWidget) && ActiveOverlayWidget == SettingsMenuWidget.Get());
        ApplyVisibleCursorUIState(ActiveOverlayWidget, bUseUIOnly, false);
        return;
    }

    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(GameplayInputRecoveryHandle);
    }

    // Keep the engine pause flag and the persistent subsystem state synchronized. A stale engine
    // pause after a loading/pause widget is removed can make UI clicks work while gameplay input
    // and pawn ticking remain stopped.
    if ((!IsValid(SubSystem) || !SubSystem->GetGamePaused()) && UGameplayStatics::IsGamePaused(this))
    {
        if (IsValid(SubSystem))
        {
            SubSystem->SetGamePaused(false);
        }
        else
        {
            UGameplayStatics::SetGamePaused(this, false);
        }
    }

    bUIInputMode = false;
    RefreshSurvivalHUD();
    RefreshTouchControlsHUD();
    if (IsTouchInterfaceEnabled())
    {
        ApplyTouchGameplayInputMode();
    }
    else
    {
        // Only release stale UI pointer capture / keyboard focus when the viewport does not
        // already own focus; calling ClearKeyboardFocus while already in gameplay flushes held keys.
        if (FSlateApplication::IsInitialized())
        {
            UGameViewportClient* ExistingVP = GetWorld() ? GetWorld()->GetGameViewport() : nullptr;
            const TSharedPtr<SViewport> ExistingVPWidget = ExistingVP ? ExistingVP->GetGameViewportWidget() : nullptr;
            const bool bViewportHasKeyboardFocus = ExistingVPWidget.IsValid()
                && FSlateApplication::Get().HasFocusedDescendants(ExistingVPWidget.ToSharedRef());
            const bool bViewportHasMouseCapture = ExistingVPWidget.IsValid() && ExistingVPWidget->HasMouseCapture();
            if (!bViewportHasMouseCapture && FSlateApplication::Get().HasAnyMouseCaptor())
            {
                FSlateApplication::Get().ReleaseAllPointerCapture();
            }
            if (!bViewportHasKeyboardFocus)
            {
                FSlateApplication::Get().ClearKeyboardFocus(EFocusCause::SetDirectly);
            }
        }
        SetShowMouseCursor(!bHideMouseCursorDuringGameplay);
        bEnableClickEvents = false;
        bEnableMouseOverEvents = false;
        FInputModeGameOnly GameInputMode;
        GameInputMode.SetConsumeCaptureMouseDown(false);
        SetInputMode(GameInputMode);
        if (UGameViewportClient* ViewportClient = GetWorld() ? GetWorld()->GetGameViewport() : nullptr)
        {
            const TSharedPtr<SViewport> ViewportWidget = ViewportClient->GetGameViewportWidget();
            ViewportClient->SetMouseCaptureMode(EMouseCaptureMode::CapturePermanently_IncludingInitialMouseDown);
            // Use LockOnCapture (not LockAlways): on macOS, locking the OS cursor while SViewport lacks
            // Slate mouse capture engages CGAssociateMouseAndMouseCursorPosition(false), which freezes
            // Cursor->GetPosition() while FSlateApplication::OnRawMouseMove drops deltas without a captor.
            ViewportClient->SetMouseLockMode(EMouseLockMode::LockOnCapture);
            ViewportClient->SetHideCursorDuringCapture(bHideMouseCursorDuringGameplay);
            if (FSlateApplication::IsInitialized())
            {
                if (ViewportWidget.IsValid())
                {
                    if (const TSharedPtr<SWindow> GameWindow = FSlateApplication::Get().FindWidgetWindow(ViewportWidget.ToSharedRef());
                        GameWindow.IsValid() && FSlateApplication::Get().GetActiveTopLevelWindow() != GameWindow)
                    {
                        GameWindow->BringToFront(false);
                    }
                }
                FSlateApplication::Get().SetAllUserFocusToGameViewport(EFocusCause::SetDirectly);
                FSlateApplication::Get().SetUserFocusToGameViewport(0, EFocusCause::SetDirectly);
            }
            UWidgetBlueprintLibrary::SetFocusToGameViewport();
            ApplyGameplayViewportCapture(ViewportClient, ViewportWidget);
        }
        else
        {
            if (FSlateApplication::IsInitialized())
            {
                FSlateApplication::Get().SetAllUserFocusToGameViewport(EFocusCause::SetDirectly);
                FSlateApplication::Get().SetUserFocusToGameViewport(0, EFocusCause::SetDirectly);
            }
            UWidgetBlueprintLibrary::SetFocusToGameViewport();
        }
        if (FSlateApplication::IsInitialized())
        {
            FSlateApplication::Get().QueryCursor();
        }
    }

    // Reset the entire controller ignore-input stack. Calling SetIgnore*Input(false) only pops one
    // layer, while loading, pause, and widget callbacks may previously have pushed several layers.
    SetGameplayInputSuppressed(false);

    // Reapply configured contexts idempotently in case a level transition or UI flow removed
    // the Enhanced Input subsystem mappings. Missing actions are configuration errors, not remapped keys.
    ApplyConfiguredInputMappingContexts();
    ReapplyHeldGameplayInput();

    // Slate focus changes are finalized at the end of the current frame. Reassert GameOnly mode on
    // the next tick so a just-removed widget cannot steal keyboard or mouse-axis input afterward.
    if (UWorld* World = GetWorld())
    {
        GameplayInputRecoveryHandle = World->GetTimerManager().SetTimerForNextTick(
            FTimerDelegate::CreateWeakLambda(this, [this]()
            {
                FinalizeGameplayInputRecovery();
            }));
    }
}

void APlayerCharacterController::ApplyUIInputMode(UUserWidget* WidgetToFocus)
{
    if (UGameManagerSubSystem* Manager = IsValid(SubSystem.Get()) ? SubSystem.Get() : UGameManagerSubSystem::FindGameManager(this))
    {
        Manager->SetPlacementAimActive(false);
    }
    if (bMenuWorldTravelPending)
    {
        return;
    }

    const bool bUseUIOnly =
        (IsValid(SubSystem) && SubSystem->GetGamePaused()) ||
        (IsValid(WidgetToFocus) && (WidgetToFocus == PauseMenuWidget.Get() || WidgetToFocus == SettingsMenuWidget.Get()));
    ApplyVisibleCursorUIState(WidgetToFocus, bUseUIOnly, false);
}

void APlayerCharacterController::ApplyLoadingInputMode(UUserWidget* WidgetToFocus)
{
    ApplyVisibleCursorUIState(WidgetToFocus, false, true);
}

void APlayerCharacterController::StopGameplayMotionForUI(const bool bStopVelocity)
{
    // UI/mouse-cursor mode must stop active gameplay input immediately without resetting
    // physical momentum unless an explicit full stop (e.g. world loading) is requested.
    // Enhanced Input may not emit Completed events while focus is on a widget, so clear
    // the controlled pawn explicitly instead of waiting for key release callbacks.

    if (AVehiclePawn* Vehicle = Cast<AVehiclePawn>(GetPawn()))
    {
        Vehicle->ClearDriveInput();
        return;
    }

    if (ACharacterController* CharacterCtrl = Cast<ACharacterController>(GetPawn()))
    {
        if (bStopVelocity)
        {
            CharacterCtrl->ClearTransientInputState();
        }
        else
        {
            CharacterCtrl->ClearTransientInputStatePreservingVelocity();
        }
    }
}

void APlayerCharacterController::SetGameplayInputSuppressed(const bool bSuppress)
{
    if (bSuppress)
    {
        // SetIgnoreMoveInput and SetIgnoreLookInput are stack based. Push only once for this
        // controller-owned UI/loading lock, no matter how many widgets request the same mode.
        if (!bGameplayInputSuppressed)
        {
            SetIgnoreMoveInput(true);
            SetIgnoreLookInput(true);
            bGameplayInputSuppressed = true;
        }
        return;
    }

    // Reset rather than popping one layer. This also recovers from stale Blueprint or legacy C++
    // calls that pushed ignore input more than once and caused the packaged game to accept only LMB.
    ResetIgnoreMoveInput();
    ResetIgnoreLookInput();
    bGameplayInputSuppressed = false;
}

void APlayerCharacterController::FinalizeGameplayInputRecovery()
{
    if (!IsLocalController() || IsActorBeingDestroyed() || bMenuWorldTravelPending || bUIInputMode)
    {
        return;
    }

    if (!IsValid(SubSystem))
    {
        SubSystem = UGameManagerSubSystem::GetSubSystem(this);
    }
    if (HasActiveModalOrOverlayUI())
    {
        return;
    }

    if ((!IsValid(SubSystem) || !SubSystem->GetGamePaused()) && UGameplayStatics::IsGamePaused(this))
    {
        if (IsValid(SubSystem))
        {
            SubSystem->SetGamePaused(false);
        }
        else
        {
            UGameplayStatics::SetGamePaused(this, false);
        }
    }

    RefreshTouchControlsHUD();
    if (IsTouchInterfaceEnabled())
    {
        ApplyTouchGameplayInputMode();
    }
    else
    {
        UGameViewportClient* ViewportClient = GetWorld() ? GetWorld()->GetGameViewport() : nullptr;
        const TSharedPtr<SViewport> ViewportWidget = ViewportClient ? ViewportClient->GetGameViewportWidget() : nullptr;
        const bool bViewportAlreadyCaptured = ViewportWidget.IsValid() && ViewportWidget->HasMouseCapture();

        // Only release stale UI pointer capture/focus if a non-viewport widget currently holds it;
        // clearing focus while the viewport already owns it flushes held movement keys.
        if (FSlateApplication::IsInitialized() && !bViewportAlreadyCaptured)
        {
            if (FSlateApplication::Get().HasAnyMouseCaptor())
            {
                FSlateApplication::Get().ReleaseAllPointerCapture();
            }
            const bool bViewportHasKeyboardFocus = ViewportWidget.IsValid()
                && FSlateApplication::Get().HasFocusedDescendants(ViewportWidget.ToSharedRef());
            if (!bViewportHasKeyboardFocus)
            {
                FSlateApplication::Get().ClearKeyboardFocus(EFocusCause::SetDirectly);
            }
        }
        SetShowMouseCursor(!bHideMouseCursorDuringGameplay);
        bEnableClickEvents = false;
        bEnableMouseOverEvents = false;
        FInputModeGameOnly GameInputMode;
        GameInputMode.SetConsumeCaptureMouseDown(false);
        SetInputMode(GameInputMode);
        if (ViewportClient)
        {
            ViewportClient->SetMouseCaptureMode(EMouseCaptureMode::CapturePermanently_IncludingInitialMouseDown);
            ViewportClient->SetMouseLockMode(EMouseLockMode::LockOnCapture);
            ViewportClient->SetHideCursorDuringCapture(bHideMouseCursorDuringGameplay);
            if (FSlateApplication::IsInitialized())
            {
                if (ViewportWidget.IsValid())
                {
                    if (const TSharedPtr<SWindow> GameWindow = FSlateApplication::Get().FindWidgetWindow(ViewportWidget.ToSharedRef());
                        GameWindow.IsValid() && FSlateApplication::Get().GetActiveTopLevelWindow() != GameWindow)
                    {
                        GameWindow->BringToFront(false);
                    }
                }
                FSlateApplication::Get().SetAllUserFocusToGameViewport(EFocusCause::SetDirectly);
                FSlateApplication::Get().SetUserFocusToGameViewport(0, EFocusCause::SetDirectly);
            }
            UWidgetBlueprintLibrary::SetFocusToGameViewport();
            ApplyGameplayViewportCapture(ViewportClient, ViewportWidget);
        }
        else
        {
            if (FSlateApplication::IsInitialized())
            {
                FSlateApplication::Get().SetAllUserFocusToGameViewport(EFocusCause::SetDirectly);
                FSlateApplication::Get().SetUserFocusToGameViewport(0, EFocusCause::SetDirectly);
            }
            UWidgetBlueprintLibrary::SetFocusToGameViewport();
        }
        if (FSlateApplication::IsInitialized())
        {
            FSlateApplication::Get().QueryCursor();
        }
    }
    SetGameplayInputSuppressed(false);
    ApplyConfiguredInputMappingContexts();
    ReapplyHeldGameplayInput();

    UE_LOG(LogTemp, Verbose, TEXT("[GameplayInput] Viewport focus and gameplay input were recovered after UI/loading mode."));
}

void APlayerCharacterController::LockInputForMenuWorldTravel()
{
    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(GameplayInputRecoveryHandle);
    }
    bUIInputMode = true;
    RefreshSurvivalHUD();
    StopGameplayMotionForUI();

    // Release viewport mouse capture before traveling to the menu world so packaged builds never
    // carry a locked/captured viewport cursor into MainWorld.
    UWidgetBlueprintLibrary::SetInputMode_UIOnlyEx(this, nullptr, EMouseLockMode::DoNotLock, true);
    if (UGameViewportClient* ViewportClient = GetWorld() ? GetWorld()->GetGameViewport() : nullptr)
    {
        ViewportClient->SetMouseCaptureMode(EMouseCaptureMode::NoCapture);
        ViewportClient->SetMouseLockMode(EMouseLockMode::DoNotLock);
        ViewportClient->SetHideCursorDuringCapture(false);
        if (ViewportClient->Viewport)
        {
            ViewportClient->Viewport->CaptureMouse(false);
            ViewportClient->Viewport->LockMouseToViewport(false);
        }
    }
    if (FSlateApplication::IsInitialized())
    {
        FSlateApplication::Get().ReleaseAllPointerCapture();
    }
    SetGameplayInputSuppressed(true);
    bEnableClickEvents = true;
    bEnableMouseOverEvents = true;
    SetShowMouseCursor(true);
}

TSoftObjectPtr<UWorld> APlayerCharacterController::ResolveMainWorld() const
{
    if (UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
    {
        return Registry->MainWorld;
    }
    return TSoftObjectPtr<UWorld>();
}

void APlayerCharacterController::RestorePauseMenuAfterRejectedTravel()
{
    bMenuWorldTravelPending = false;
    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(MenuWorldTravelWatchdogHandle);
    }

    if (!IsValid(SubSystem))
    {
        SubSystem = UGameManagerSubSystem::GetSubSystem(this);
    }
    if (IsValid(SubSystem))
    {
        SubSystem->CancelWorldSelectionMenuTravel();
        SubSystem->SetGamePaused(true);
    }

    if (IsValid(SettingsMenuWidget))
    {
        SettingsMenuWidget->SetVisibility(ESlateVisibility::Collapsed);
    }

    UPauseMenuWidget* Menu = PauseMenuWidget.Get();
    if (IsValid(Menu))
    {
        Menu->SetIsEnabled(true);
        Menu->SetVisibility(ESlateVisibility::Visible);
        Menu->ResetExitRequestState();
    }
    else
    {
        UE_LOG(LogTemp, Warning,
            TEXT("Pause travel was rejected but no PauseMenuWidget is available from the central AssetRegistry or an explicit override."));
    }

    ApplyUIInputMode(Menu);
    bPrevGamePaused = IsValid(SubSystem) ? SubSystem->GetGamePaused() : false;
}

void APlayerCharacterController::ArmMenuWorldTravelWatchdog()
{
    UWorld* World = GetWorld();
    if (!World)
    {
        return;
    }

    World->GetTimerManager().ClearTimer(MenuWorldTravelWatchdogHandle);
    World->GetTimerManager().SetTimer(
        MenuWorldTravelWatchdogHandle,
        this,
        &APlayerCharacterController::HandleMenuWorldTravelWatchdogExpired,
        MenuWorldTravelWatchdogSeconds,
        false);
}

void APlayerCharacterController::HandleMenuWorldTravelWatchdogExpired()
{
    if (!bMenuWorldTravelPending || IsActorBeingDestroyed())
    {
        return;
    }

    UE_LOG(LogTemp, Error,
        TEXT("[MenuTravel] World-selection travel did not leave the gameplay world within %.1f seconds. Restoring the pause menu."),
        MenuWorldTravelWatchdogSeconds);
    RestorePauseMenuAfterRejectedTravel();
}

void APlayerCharacterController::ReapplyHeldGameplayInput()
{
    if (bUIInputMode)
    {
        return;
    }

    const UGameManagerSubSystem* Manager = IsValid(SubSystem.Get())
        ? SubSystem.Get() : UGameManagerSubSystem::FindGameManager(this);
    const UGameSettings* Settings = IsValid(Manager) ? Manager->GetGameSettings() : nullptr;

    auto ResolveKey = [Settings](const FName ActionId, const FKey& DefaultKey) -> FKey
    {
        if (IsValid(Settings))
        {
            const FKey Override = Settings->GetKeyMappingOverride(ActionId);
            if (Override.IsValid())
            {
                return Override;
            }
        }
        return DefaultKey;
    };

    const FKey ForwardKey = ResolveKey(TEXT("MoveForward"), EKeys::W);
    const FKey BackwardKey = ResolveKey(TEXT("MoveBackward"), EKeys::S);
    const FKey LeftKey = ResolveKey(TEXT("MoveLeft"), EKeys::A);
    const FKey RightKey = ResolveKey(TEXT("MoveRight"), EKeys::D);
    const FKey SprintKey = ResolveKey(TEXT("Sprint"), EKeys::LeftShift);
    const FKey CrouchKey = ResolveKey(TEXT("Crouch"), EKeys::LeftControl);

    const float ForwardAxis = (IsInputKeyDown(ForwardKey) ? 1.0f : 0.0f) - (IsInputKeyDown(BackwardKey) ? 1.0f : 0.0f);
    const float RightAxis = (IsInputKeyDown(RightKey) ? 1.0f : 0.0f) - (IsInputKeyDown(LeftKey) ? 1.0f : 0.0f);
    const FVector2D HeldMove(RightAxis, ForwardAxis);

    bSprintInputHeld = bSprintInputHeld || IsInputKeyDown(SprintKey);
    bCrouchInputHeld = bCrouchInputHeld || IsInputKeyDown(CrouchKey);

    const bool bHasHeldMove = !HeldMove.IsNearlyZero();
    if (AVehiclePawn* Vehicle = Cast<AVehiclePawn>(GetPawn()))
    {
        if (bHasHeldMove)
        {
            Vehicle->SetDriveInput(HeldMove.Y, HeldMove.X);
            bHeldMoveFallbackActive = true;
        }
        else if (bHeldMoveFallbackActive)
        {
            Vehicle->SetDriveInput(0.0f, 0.0f);
            bHeldMoveFallbackActive = false;
        }
        return;
    }

    if (ACharacterController* CharacterCtrl = Cast<ACharacterController>(GetPawn()))
    {
        // Reapply physically held movement, sprint, and crouch keys immediately after
        // ragdoll recovery, possession, or input-mode switches so keys do not require release.
        if (bHasHeldMove)
        {
            CharacterCtrl->MovementInput(HeldMove.X, HeldMove.Y);
            bHeldMoveFallbackActive = true;
        }
        else if (bHeldMoveFallbackActive)
        {
            CharacterCtrl->MovementInput(0.0f, 0.0f);
            bHeldMoveFallbackActive = false;
        }
        CharacterCtrl->Sprinting(bSprintInputHeld);
        CharacterCtrl->Crouching(bCrouchInputHeld);
    }
}

void APlayerCharacterController::ApplyConfiguredInputMappingContexts()
{
    bAnyInputMappingContextApplied = false;

    ULocalPlayer* LocalPlayer = GetLocalPlayer();
    if (!IsValid(LocalPlayer))
    {
        return;
    }

    UEnhancedInputLocalPlayerSubsystem* EnhancedInputSubsystem = LocalPlayer->GetSubsystem<UEnhancedInputLocalPlayerSubsystem>();
    if (!IsValid(EnhancedInputSubsystem))
    {
        return;
    }

    // Preserve currently held keys across context updates (ragdoll recovery, vehicle possession,
    // focus restoration) so W/A/S/D never go dead until physically released and pressed again.
    FModifyContextOptions PreserveHeldOptions;
    PreserveHeldOptions.bIgnoreAllPressedKeysUntilRelease = false;
    PreserveHeldOptions.bForceImmediately = false;

    const auto EnsureContextActive = [EnhancedInputSubsystem, PreserveHeldOptions](const UInputMappingContext* MappingContext, const int32 Priority) -> bool
    {
        if (!IsValid(MappingContext))
        {
            return false;
        }

        // Do not remove and re-add an already-active context: removing an active context fires
        // Canceled on held actions and zeroes latched movement until keys are re-pressed.
        if (!EnhancedInputSubsystem->HasMappingContext(MappingContext))
        {
            EnhancedInputSubsystem->AddMappingContext(MappingContext, Priority, PreserveHeldOptions);
        }
        return true;
    };

    const UInputMappingContext* ActivePrimaryContext = InputMappingContext.Get();
    const UGameManagerSubSystem* Manager = IsValid(SubSystem.Get())
        ? SubSystem.Get() : UGameManagerSubSystem::FindGameManager(this);
    const UGameSettings* Settings = IsValid(Manager) ? Manager->GetGameSettings() : nullptr;
    const bool bNeedsKeyOverrides = IsValid(InputMappingContext.Get()) && IsValid(Settings) && !Settings->KeyMappings.IsEmpty();
    if (!bNeedsKeyOverrides && IsValid(RuntimeInputMappingContext))
    {
        EnhancedInputSubsystem->RemoveMappingContext(RuntimeInputMappingContext.Get(), PreserveHeldOptions);
        RuntimeInputMappingContext = nullptr;
    }
    if (bNeedsKeyOverrides && !IsValid(RuntimeInputMappingContext))
    {
        UInputMappingContext* OverrideContext = DuplicateObject<UInputMappingContext>(InputMappingContext.Get(), this);
        if (IsValid(OverrideContext))
        {
            const auto RemapSingleAction = [OverrideContext](UInputAction* Action, const FKey& NewKey)
            {
                if (!IsValid(Action) || !NewKey.IsValid()) return;
                TArray<FEnhancedActionKeyMapping> ExistingMappings;
                for (const FEnhancedActionKeyMapping& Mapping : OverrideContext->GetMappings())
                {
                    if (Mapping.Action == Action)
                    {
                        ExistingMappings.Add(Mapping);
                    }
                }
                if (!ExistingMappings.IsEmpty())
                {
                    FEnhancedActionKeyMapping First = ExistingMappings[0];
                    OverrideContext->UnmapAllKeysFromAction(Action);
                    FEnhancedActionKeyMapping& Rebound = OverrideContext->MapKey(Action, NewKey);
                    Rebound.Triggers = First.Triggers;
                    Rebound.Modifiers = First.Modifiers;
                    for (int32 Idx = 1; Idx < ExistingMappings.Num(); ++Idx)
                    {
                        FEnhancedActionKeyMapping& Extra = OverrideContext->MapKey(Action, ExistingMappings[Idx].Key);
                        Extra.Triggers = ExistingMappings[Idx].Triggers;
                        Extra.Modifiers = ExistingMappings[Idx].Modifiers;
                    }
                }
                else
                {
                    OverrideContext->MapKey(Action, NewKey);
                }
            };

            const auto RemapDirectionalKey = [OverrideContext](UInputAction* Action, const FKey& DefaultKey, const FKey& NewKey)
            {
                if (!IsValid(Action) || !NewKey.IsValid()) return;
                TArray<FEnhancedActionKeyMapping> All = OverrideContext->GetMappings();
                bool bReplaced = false;
                for (const FEnhancedActionKeyMapping& Mapping : All)
                {
                    if (Mapping.Action == Action && Mapping.Key == DefaultKey)
                    {
                        FEnhancedActionKeyMapping Saved = Mapping;
                        OverrideContext->UnmapKey(Action, DefaultKey);
                        FEnhancedActionKeyMapping& Rebound = OverrideContext->MapKey(Action, NewKey);
                        Rebound.Triggers = Saved.Triggers;
                        Rebound.Modifiers = Saved.Modifiers;
                        bReplaced = true;
                        break;
                    }
                }
                if (!bReplaced)
                {
                    OverrideContext->MapKey(Action, NewKey);
                }
            };

            const auto ApplyIfSet = [&](const FName ActionId, UInputAction* Action, const FKey& DirectionalDefault = EKeys::Invalid)
            {
                const FKey OverrideKey = Settings->GetKeyMappingOverride(ActionId);
                if (!OverrideKey.IsValid()) return;
                if (DirectionalDefault.IsValid())
                {
                    RemapDirectionalKey(Action, DirectionalDefault, OverrideKey);
                }
                else
                {
                    RemapSingleAction(Action, OverrideKey);
                }
            };

            ApplyIfSet(TEXT("MoveForward"), MoveAction.Get(), EKeys::W);
            ApplyIfSet(TEXT("MoveBackward"), MoveAction.Get(), EKeys::S);
            ApplyIfSet(TEXT("MoveLeft"), MoveAction.Get(), EKeys::A);
            ApplyIfSet(TEXT("MoveRight"), MoveAction.Get(), EKeys::D);
            ApplyIfSet(TEXT("Jump"), JumpAction.Get());
            ApplyIfSet(TEXT("Sprint"), SprintAction.Get());
            ApplyIfSet(TEXT("Crouch"), CrouchAction.Get());
            ApplyIfSet(TEXT("Interact"), InteractAction.Get());
            ApplyIfSet(TEXT("ToggleFirstPerson"), ToggleFirstPersonAction.Get());
            ApplyIfSet(TEXT("ChangeCharacter"), ChangeCharacterAction.Get());
            ApplyIfSet(TEXT("ToggleItemList"), ToggleItemListAction.Get());
            ApplyIfSet(TEXT("ThrowAway"), ThrowAwayAction.Get());
            ApplyIfSet(TEXT("Snap"), SnapAction.Get());
            ApplyIfSet(TEXT("Pause"), PauseAction.Get());
            ApplyIfSet(TEXT("Debug"), DebugAction.Get());
            ApplyIfSet(TEXT("Chat"), ChatAction.Get());

            RuntimeInputMappingContext = OverrideContext;
            ActivePrimaryContext = OverrideContext;
        }
    }

    if (bNeedsKeyOverrides && IsValid(RuntimeInputMappingContext))
    {
        ActivePrimaryContext = RuntimeInputMappingContext.Get();
    }
    if (IsValid(InputMappingContext.Get()) && ActivePrimaryContext != InputMappingContext.Get()
        && EnhancedInputSubsystem->HasMappingContext(InputMappingContext.Get()))
    {
        EnhancedInputSubsystem->RemoveMappingContext(InputMappingContext.Get(), PreserveHeldOptions);
    }
    bAnyInputMappingContextApplied |= EnsureContextActive(ActivePrimaryContext, InputMappingPriority);

    for (const FPlayerInputMappingContextConfig& ContextConfig : AdditionalInputMappingContexts)
    {
        bAnyInputMappingContextApplied |= EnsureContextActive(ContextConfig.MappingContext.Get(), ContextConfig.Priority);
    }
}

void APlayerCharacterController::RefreshConfiguredEnhancedInput()
{
    // Force rebuild of RuntimeInputMappingContext when the user explicitly changes key bindings.
    if (IsValid(RuntimeInputMappingContext))
    {
        if (ULocalPlayer* LocalPlayer = GetLocalPlayer())
        {
            if (UEnhancedInputLocalPlayerSubsystem* EnhancedInputSubsystem = LocalPlayer->GetSubsystem<UEnhancedInputLocalPlayerSubsystem>())
            {
                FModifyContextOptions PreserveHeldOptions;
                PreserveHeldOptions.bIgnoreAllPressedKeysUntilRelease = false;
                EnhancedInputSubsystem->RemoveMappingContext(RuntimeInputMappingContext.Get(), PreserveHeldOptions);
            }
        }
        RuntimeInputMappingContext = nullptr;
    }
    ApplyConfiguredInputMappingContexts();
    PrintInputSetupStatus();
}

FString APlayerCharacterController::GetInputFixVersion() const
{
    return TEXT("GameplayInputRecovery-v4");
}

FString APlayerCharacterController::GetInputSetupStatus() const
{
    return FString::Printf(
        TEXT("%s | Controller=%s | Class=%s | PrimaryIMC=%s | IMCCount=%d | IAAssigned=%d | EnhancedInputComponent=%s | MappingApplied=%s | GameplayMouse=%s"),
        TEXT("GameplayInputRecovery-v4"),
        *GetNameSafe(this),
        *GetNameSafe(GetClass()),
        *GetNameSafe(InputMappingContext.Get()),
        CountConfiguredInputMappingContexts(),
        CountAssignedEnhancedInputActions(),
        bEnhancedInputComponentWasAvailable ? TEXT("OK") : TEXT("NO"),
        bAnyInputMappingContextApplied ? TEXT("YES") : TEXT("NO"),
        bBindMouseButtons ? TEXT("LMB/RMB") : TEXT("OFF"));
}

void APlayerCharacterController::PrintInputSetupStatus() const
{
#if !UE_BUILD_SHIPPING
    const FString Status = GetInputSetupStatus();
    UE_LOG(LogTemp, Display, TEXT("[GameplayInput] %s"), *Status);

    if (bShowInputSetupOnScreen && GEngine && IsLocalController())
    {
        GEngine->AddOnScreenDebugMessage(-1, 6.0f, FColor::Green, Status);
    }
#endif
}

void APlayerCharacterController::BindConfiguredInputActions()
{
    bEnhancedInputComponentWasAvailable = false;

    UEnhancedInputComponent* EnhancedInputComponent = Cast<UEnhancedInputComponent>(InputComponent);
    if (!IsValid(EnhancedInputComponent))
    {
        UE_LOG(LogTemp, Error, TEXT("PlayerCharacterController InputComponent is not an EnhancedInputComponent. Configure Enhanced Input; only direct placement mouse buttons can be bound without it."));
        return;
    }

    bEnhancedInputComponentWasAvailable = true;

    if (MoveAction)
    {
        EnhancedInputComponent->BindAction(MoveAction.Get(), ETriggerEvent::Triggered, this, &APlayerCharacterController::HandleMoveTriggered);
        EnhancedInputComponent->BindAction(MoveAction.Get(), ETriggerEvent::Completed, this, &APlayerCharacterController::HandleMoveCompleted);
        EnhancedInputComponent->BindAction(MoveAction.Get(), ETriggerEvent::Canceled, this, &APlayerCharacterController::HandleMoveCompleted);
    }
    if (LookAction)
    {
        EnhancedInputComponent->BindAction(LookAction.Get(), ETriggerEvent::Triggered, this, &APlayerCharacterController::HandleLookTriggered);
    }
    if (JumpAction)
    {
        EnhancedInputComponent->BindAction(JumpAction.Get(), ETriggerEvent::Started, this, &APlayerCharacterController::Input_JumpStarted);
        EnhancedInputComponent->BindAction(JumpAction.Get(), ETriggerEvent::Completed, this, &APlayerCharacterController::Input_JumpCompleted);
        EnhancedInputComponent->BindAction(JumpAction.Get(), ETriggerEvent::Canceled, this, &APlayerCharacterController::Input_JumpCompleted);
    }
    if (SprintAction)
    {
        EnhancedInputComponent->BindAction(SprintAction.Get(), ETriggerEvent::Started, this, &APlayerCharacterController::Input_SprintStarted);
        EnhancedInputComponent->BindAction(SprintAction.Get(), ETriggerEvent::Completed, this, &APlayerCharacterController::Input_SprintCompleted);
        EnhancedInputComponent->BindAction(SprintAction.Get(), ETriggerEvent::Canceled, this, &APlayerCharacterController::Input_SprintCompleted);
    }
    if (CrouchAction)
    {
        EnhancedInputComponent->BindAction(CrouchAction.Get(), ETriggerEvent::Started, this, &APlayerCharacterController::Input_CrouchStarted);
        EnhancedInputComponent->BindAction(CrouchAction.Get(), ETriggerEvent::Completed, this, &APlayerCharacterController::Input_CrouchCompleted);
        EnhancedInputComponent->BindAction(CrouchAction.Get(), ETriggerEvent::Canceled, this, &APlayerCharacterController::Input_CrouchCompleted);
    }

    if (InteractAction)
    {
        EnhancedInputComponent->BindAction(InteractAction.Get(), ETriggerEvent::Started, this, &APlayerCharacterController::Input_InteractPressed);
    }
    if (ToggleFirstPersonAction)
    {
        EnhancedInputComponent->BindAction(ToggleFirstPersonAction.Get(), ETriggerEvent::Started, this, &APlayerCharacterController::Input_ToggleFirstPersonPressed);
    }
    if (ChangeCharacterAction)
    {
        EnhancedInputComponent->BindAction(ChangeCharacterAction.Get(), ETriggerEvent::Started, this, &APlayerCharacterController::Input_ChangeCharacterPressed);
    }
    if (ToolbarScrollAction)
    {
        EnhancedInputComponent->BindAction(ToolbarScrollAction.Get(), ETriggerEvent::Triggered, this, &APlayerCharacterController::HandleToolbarScrollTriggered);
    }
    if (ToggleItemListAction)
    {
        EnhancedInputComponent->BindAction(ToggleItemListAction.Get(), ETriggerEvent::Started, this, &APlayerCharacterController::Input_ToggleItemListPressed);
    }
    if (ThrowAwayAction)
    {
        EnhancedInputComponent->BindAction(ThrowAwayAction.Get(), ETriggerEvent::Started, this, &APlayerCharacterController::Input_ThrowAwayPressed);
    }
    if (SnapAction)
    {
        EnhancedInputComponent->BindAction(SnapAction.Get(), ETriggerEvent::Started, this, &APlayerCharacterController::Input_SnapPressed);
    }

    if (VehicleMoveAction)
    {
        EnhancedInputComponent->BindAction(VehicleMoveAction.Get(), ETriggerEvent::Triggered, this, &APlayerCharacterController::HandleVehicleMoveTriggered);
        EnhancedInputComponent->BindAction(VehicleMoveAction.Get(), ETriggerEvent::Completed, this, &APlayerCharacterController::HandleVehicleMoveCompleted);
        EnhancedInputComponent->BindAction(VehicleMoveAction.Get(), ETriggerEvent::Canceled, this, &APlayerCharacterController::HandleVehicleMoveCompleted);
    }
    if (VehicleThrottleAction)
    {
        EnhancedInputComponent->BindAction(VehicleThrottleAction.Get(), ETriggerEvent::Triggered, this, &APlayerCharacterController::HandleVehicleThrottleTriggered);
        EnhancedInputComponent->BindAction(VehicleThrottleAction.Get(), ETriggerEvent::Completed, this, &APlayerCharacterController::HandleVehicleThrottleCompleted);
        EnhancedInputComponent->BindAction(VehicleThrottleAction.Get(), ETriggerEvent::Canceled, this, &APlayerCharacterController::HandleVehicleThrottleCompleted);
    }
    if (VehicleSteeringAction)
    {
        EnhancedInputComponent->BindAction(VehicleSteeringAction.Get(), ETriggerEvent::Triggered, this, &APlayerCharacterController::HandleVehicleSteeringTriggered);
        EnhancedInputComponent->BindAction(VehicleSteeringAction.Get(), ETriggerEvent::Completed, this, &APlayerCharacterController::HandleVehicleSteeringCompleted);
        EnhancedInputComponent->BindAction(VehicleSteeringAction.Get(), ETriggerEvent::Canceled, this, &APlayerCharacterController::HandleVehicleSteeringCompleted);
    }
    if (VehicleStopAction)
    {
        EnhancedInputComponent->BindAction(VehicleStopAction.Get(), ETriggerEvent::Started, this, &APlayerCharacterController::Input_VehicleStop);
        EnhancedInputComponent->BindAction(VehicleStopAction.Get(), ETriggerEvent::Completed, this, &APlayerCharacterController::Input_VehicleStop);
        EnhancedInputComponent->BindAction(VehicleStopAction.Get(), ETriggerEvent::Canceled, this, &APlayerCharacterController::Input_VehicleStop);
    }
    if (PauseAction)
    {
        EnhancedInputComponent->BindAction(PauseAction.Get(), ETriggerEvent::Started, this, &APlayerCharacterController::Input_PausePressed);
    }
    if (DebugAction)
    {
        EnhancedInputComponent->BindAction(DebugAction.Get(), ETriggerEvent::Started, this, &APlayerCharacterController::Input_DebugPressed);
    }
    if (ChatAction)
    {
        EnhancedInputComponent->BindAction(ChatAction.Get(), ETriggerEvent::Started, this, &APlayerCharacterController::Input_ChatPressed);
    }
}

int32 APlayerCharacterController::CountConfiguredInputMappingContexts() const
{
    int32 Count = IsValid(InputMappingContext.Get()) ? 1 : 0;
    for (const FPlayerInputMappingContextConfig& ContextConfig : AdditionalInputMappingContexts)
    {
        if (IsValid(ContextConfig.MappingContext.Get()))
        {
            ++Count;
        }
    }
    return Count;
}

int32 APlayerCharacterController::CountAssignedEnhancedInputActions() const
{
    int32 Count = 0;
    const auto CountIfValid = [&Count](const UInputAction* Action)
    {
        if (IsValid(Action))
        {
            ++Count;
        }
    };

    CountIfValid(MoveAction.Get());
    CountIfValid(LookAction.Get());
    CountIfValid(JumpAction.Get());
    CountIfValid(SprintAction.Get());
    CountIfValid(CrouchAction.Get());
    CountIfValid(ToggleFirstPersonAction.Get());
    CountIfValid(ChangeCharacterAction.Get());
    CountIfValid(ToolbarScrollAction.Get());
    CountIfValid(ToggleItemListAction.Get());
    CountIfValid(ThrowAwayAction.Get());
    CountIfValid(SnapAction.Get());
    CountIfValid(InteractAction.Get());
    CountIfValid(VehicleMoveAction.Get());
    CountIfValid(VehicleThrottleAction.Get());
    CountIfValid(VehicleSteeringAction.Get());
    CountIfValid(VehicleStopAction.Get());
    CountIfValid(PauseAction.Get());
    CountIfValid(DebugAction.Get());
    CountIfValid(ChatAction.Get());

    return Count;
}

void APlayerCharacterController::BindDirectMouseInputs()
{
    if (!InputComponent)
    {
        return;
    }

    if (bBindMouseButtons)
    {
        InputComponent->BindKey(EKeys::LeftMouseButton, IE_Pressed, this, &APlayerCharacterController::Input_PrimaryPressed);
        InputComponent->BindKey(EKeys::RightMouseButton, IE_Pressed, this, &APlayerCharacterController::Input_SecondaryPressed);
        InputComponent->BindKey(EKeys::RightMouseButton, IE_Released, this, &APlayerCharacterController::Input_SecondaryReleased);
    }

    // Only bind direct MouseX/MouseY when Enhanced Input LookAction is unavailable.
    // Binding both simultaneously creates frame-order races, double-input spikes, and Y-axis sign conflicts.
    if (!bEnhancedInputComponentWasAvailable || !IsValid(LookAction.Get()) || CountConfiguredInputMappingContexts() == 0)
    {
        FInputAxisKeyBinding MouseXBinding(EKeys::MouseX);
        MouseXBinding.bConsumeInput = false;
        MouseXBinding.AxisDelegate.GetDelegateForManualSet().BindLambda([WeakThis = TWeakObjectPtr<APlayerCharacterController>(this)](float Value)
        {
            if (APlayerCharacterController* Self = WeakThis.Get();
                Self && !FMath::IsNearlyZero(Value) && Self->LastEnhancedLookFrame != GFrameCounter)
            {
                Self->LastNativeLookFrame = GFrameCounter;
                Self->Input_Look(FVector2D(Value, 0.0));
            }
        });
        InputComponent->AxisKeyBindings.Add(MoveTemp(MouseXBinding));

        FInputAxisKeyBinding MouseYBinding(EKeys::MouseY);
        MouseYBinding.bConsumeInput = false;
        MouseYBinding.AxisDelegate.GetDelegateForManualSet().BindLambda([WeakThis = TWeakObjectPtr<APlayerCharacterController>(this)](float Value)
        {
            if (APlayerCharacterController* Self = WeakThis.Get();
                Self && !FMath::IsNearlyZero(Value) && Self->LastEnhancedLookFrame != GFrameCounter)
            {
                Self->LastNativeLookFrame = GFrameCounter;
                Self->Input_Look(FVector2D(0.0, -Value));
            }
        });
        InputComponent->AxisKeyBindings.Add(MoveTemp(MouseYBinding));
    }
}

bool APlayerCharacterController::ConsumeInputDebounce(double& LastInputTime)
{
    const UWorld* World = GetWorld();
    const double Now = World ? World->GetTimeSeconds() : FPlatformTime::Seconds();
    if (LastInputTime >= 0.0 && FMath::Abs(Now - LastInputTime) <= 0.05)
    {
        return false;
    }

    LastInputTime = Now;
    return true;
}

void APlayerCharacterController::HandleMoveTriggered(const FInputActionValue& Value)
{
    LastEnhancedMoveFrame = GFrameCounter;
    bHeldMoveFallbackActive = false;
    Input_Move(Value.Get<FVector2D>());
}

void APlayerCharacterController::HandleMoveCompleted(const FInputActionValue& Value)
{
    LastEnhancedMoveFrame = GFrameCounter;
    bHeldMoveFallbackActive = false;
    Input_Move(FVector2D::ZeroVector);
}

void APlayerCharacterController::HandleLookTriggered(const FInputActionValue& Value)
{
    const FVector2D LookVal = Value.Get<FVector2D>();
    if (!LookVal.IsNearlyZero())
    {
        LastEnhancedLookFrame = GFrameCounter;
        LastNativeLookFrame = GFrameCounter;
    }
    Input_Look(LookVal);
}

void APlayerCharacterController::HandleToolbarScrollTriggered(const FInputActionValue& Value)
{
    Input_ToolbarScroll(Value.Get<float>());
}

void APlayerCharacterController::HandleVehicleMoveTriggered(const FInputActionValue& Value)
{
    LastEnhancedMoveFrame = GFrameCounter;
    bHeldMoveFallbackActive = false;
    Input_VehicleMove(Value.Get<FVector2D>());
}

void APlayerCharacterController::HandleVehicleMoveCompleted(const FInputActionValue& Value)
{
    LastEnhancedMoveFrame = GFrameCounter;
    bHeldMoveFallbackActive = false;
    Input_VehicleMove(FVector2D::ZeroVector);
}

void APlayerCharacterController::HandleVehicleThrottleTriggered(const FInputActionValue& Value)
{
    Input_VehicleThrottle(Value.Get<float>());
}

void APlayerCharacterController::HandleVehicleThrottleCompleted(const FInputActionValue& Value)
{
    Input_VehicleThrottle(0.0f);
}

void APlayerCharacterController::HandleVehicleSteeringTriggered(const FInputActionValue& Value)
{
    Input_VehicleSteering(Value.Get<float>());
}

void APlayerCharacterController::HandleVehicleSteeringCompleted(const FInputActionValue& Value)
{
    Input_VehicleSteering(0.0f);
}

void APlayerCharacterController::Input_Move(const FVector2D& MoveValue)
{
    if (bUIInputMode)
    {
        return;
    }

    if (AVehiclePawn* Vehicle = Cast<AVehiclePawn>(GetPawn()))
    {
        Vehicle->SetDriveInput(MoveValue.Y, MoveValue.X);
        return;
    }

    if (ACharacterController* CharacterCtrl = Cast<ACharacterController>(GetPawn()))
    {
        CharacterCtrl->MovementInput(MoveValue.X, MoveValue.Y);
    }
}

float APlayerCharacterController::GetEffectiveLookSensitivity() const
{
    // Do not call GetGameManager here: that helper can start a client gameplay session.
    // Reading the live settings also applies slider changes without a graphics refresh,
    // an input rebind, or a per-frame settings-file read.
    const UGameManagerSubSystem* Manager = IsValid(SubSystem.Get())
        ? SubSystem.Get() : UGameManagerSubSystem::FindGameManager(this);
    const UGameSettings* Settings = IsValid(Manager) ? Manager->GetGameSettings() : nullptr;
    return V3DMouseLook::EffectiveSensitivity(LookSensitivity,
        IsValid(Settings) ? Settings->GetClampedMouseSensitivity() : 1.0f);
}

void APlayerCharacterController::Input_Look(const FVector2D& LookValue)
{
    if (bUIInputMode || IsLookInputIgnored() || IsAutoFollowCameraEnabled())
    {
        return;
    }

    APawn* ControlledPawn = GetPawn();
    ACharacterController* CharacterCtrl = Cast<ACharacterController>(ControlledPawn);
    if (CharacterCtrl && CharacterCtrl->IsFirstPersonRagdollCameraLocked())
    {
        return;
    }

    const UGameManagerSubSystem* Manager = IsValid(SubSystem.Get())
        ? SubSystem.Get() : UGameManagerSubSystem::FindGameManager(this);
    const UGameSettings* Settings = IsValid(Manager) ? Manager->GetGameSettings() : nullptr;
    const float EffectiveSens = V3DMouseLook::EffectiveSensitivity(
        LookSensitivity, IsValid(Settings) ? Settings->GetClampedMouseSensitivity() : 1.0f);

    float Yaw = 0.0f;
    float Pitch = 0.0f;
    // A Blueprint caller can bypass Enhanced Input's normal value range. Validate before
    // narrowing to float so an invalid vehicle/free-camera delta never poisons RotationInput.
    if (!V3DMouseLook::TryScaleInput(LookValue.X, LookValue.Y, EffectiveSens, Yaw, Pitch))
    {
        return;
    }

    if (Cast<AVehiclePawn>(ControlledPawn) != nullptr && (!FMath::IsNearlyZero(Yaw, 1.0e-4f) || !FMath::IsNearlyZero(Pitch, 1.0e-4f)))
    {
        const UWorld* LookWorld = GetWorld();
        LastVehicleLookInputTime = LookWorld ? LookWorld->GetTimeSeconds() : FPlatformTime::Seconds();
    }

    if (IsValid(Settings))
    {
        if (Settings->bInvertLookX) Yaw = -Yaw;
        if (Settings->bInvertLookY) Pitch = -Pitch;
    }

    if (CharacterCtrl)
    {
        CharacterCtrl->CameraInput(Yaw, Pitch, 1.0f);
    }
    else
    {
        AddYawInput(Yaw);
        AddPitchInput(Pitch);
    }
}

void APlayerCharacterController::Input_JumpStarted()
{
    if (bUIInputMode)
    {
        return;
    }

    if (AVehiclePawn* Vehicle = Cast<AVehiclePawn>(GetPawn()))
    {
        Vehicle->SetHandbrakeInput(true);
        return;
    }

    if (ACharacterController* CharacterCtrl = Cast<ACharacterController>(GetPawn()))
    {
        const UWorld* World = GetWorld();
        const double Now = World ? World->GetTimeSeconds() : FPlatformTime::Seconds();
        constexpr double DoubleTapJumpWindowSeconds = 0.30;
        if (LastJumpPressTime >= 0.0 && (Now - LastJumpPressTime) <= DoubleTapJumpWindowSeconds)
        {
            const UCharacterMovementComponent* MoveComp = CharacterCtrl->GetCharacterMovement();
            const bool bWasFlying = IsValid(MoveComp) && MoveComp->IsFlying();
            LastJumpPressTime = -10.0;
            CharacterCtrl->Flying();
            const bool bIsFlyingNow = IsValid(MoveComp) && MoveComp->IsFlying();
            if (bIsFlyingNow != bWasFlying)
            {
                // Minecraft-style: if double-tap just entered Flying mode, keep ascending while Jump stays held.
                if (bIsFlyingNow)
                {
                    CharacterCtrl->Jumping(true);
                }
                return;
            }
            // Flight did not toggle (e.g., RealLife mode or disallowed); fall through to jump normally.
        }
        LastJumpPressTime = Now;
        CharacterCtrl->Jumping(true);
    }
}

void APlayerCharacterController::Input_JumpCompleted()
{
    if (AVehiclePawn* Vehicle = Cast<AVehiclePawn>(GetPawn()))
    {
        Vehicle->SetHandbrakeInput(false);
        return;
    }

    if (ACharacterController* CharacterCtrl = Cast<ACharacterController>(GetPawn()))
    {
        CharacterCtrl->Jumping(false);
    }
}

void APlayerCharacterController::Input_SprintStarted()
{
    bSprintInputHeld = true;
    if (bUIInputMode)
    {
        return;
    }

    if (ACharacterController* CharacterCtrl = Cast<ACharacterController>(GetPawn()))
    {
        CharacterCtrl->Sprinting(true);
    }
}

void APlayerCharacterController::Input_SprintCompleted()
{
    bSprintInputHeld = false;
    if (ACharacterController* CharacterCtrl = Cast<ACharacterController>(GetPawn()))
    {
        CharacterCtrl->Sprinting(false);
    }
}

void APlayerCharacterController::Input_CrouchStarted()
{
    bCrouchInputHeld = true;
    if (bUIInputMode)
    {
        return;
    }

    if (ACharacterController* CharacterCtrl = Cast<ACharacterController>(GetPawn()))
    {
        CharacterCtrl->Crouching(true);
    }
}

void APlayerCharacterController::Input_CrouchCompleted()
{
    bCrouchInputHeld = false;
    if (ACharacterController* CharacterCtrl = Cast<ACharacterController>(GetPawn()))
    {
        CharacterCtrl->Crouching(false);
    }
}

void APlayerCharacterController::Input_FlyPressed()
{
    if (bUIInputMode)
    {
        return;
    }

    if (ACharacterController* CharacterCtrl = Cast<ACharacterController>(GetPawn()))
    {
        CharacterCtrl->Flying();
    }
}

void APlayerCharacterController::Input_PrimaryPressed()
{
    if (bUIInputMode || !ConsumeInputDebounce(LastPrimaryInputTime))
    {
        return;
    }

    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        Manager->InputPrimaryPressed();
    }
}

void APlayerCharacterController::Input_SecondaryPressed()
{
    if (bUIInputMode)
    {
        return;
    }

    // Keyboard & mouse: toggle right-click aim ON/OFF on each press.
    Input_SecondaryToggle();
}

void APlayerCharacterController::Input_SecondaryReleased()
{
    // Right-click aim uses toggle behavior; releasing RMB keeps the current aim state.
}

void APlayerCharacterController::Input_SecondaryToggle()
{
    if (bUIInputMode || !ConsumeInputDebounce(LastSecondaryInputTime))
    {
        return;
    }

    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        // Touch interface: toggle aim on/off.
        Manager->TogglePlacementAim();
    }
}

void APlayerCharacterController::Input_InteractPressed()
{
    if (!ConsumeInputDebounce(LastInteractInputTime))
    {
        return;
    }

    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        Manager->InputInteractAction();
    }
}

void APlayerCharacterController::Input_ToggleFirstPersonPressed()
{
    if (!ConsumeInputDebounce(LastToggleFirstPersonInputTime))
    {
        return;
    }

    if (AVehiclePawn* DrivingVehicle = Cast<AVehiclePawn>(GetPawn()))
    {
        DrivingVehicle->CycleCameraDistanceStage();
        return;
    }

    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        Manager->InputToggleFirstPersonAction();
    }
}

void APlayerCharacterController::Input_ChangeCharacterPressed()
{
    if (bUIInputMode || !ConsumeInputDebounce(LastChangeCharacterInputTime))
    {
        return;
    }

    if (!IsValid(SubSystem))
    {
        SubSystem = UGameManagerSubSystem::GetSubSystem(this);
    }

    if (IsValid(SubSystem) && SubSystem->IsWorldLoading())
    {
        return;
    }

    if (const ACharacterController* ControlledChar = Cast<ACharacterController>(GetPawn());
        IsValid(ControlledChar) && ControlledChar->IsRagdollActive())
    {
        return;
    }

    if (UWorldSceneStreamingSubsystem* StreamSubSystem = UWorldSceneStreamingSubsystem::Get(this))
    {
        StreamSubSystem->CycleNextPlayerCharacter();
    }
}

void APlayerCharacterController::Input_ToolbarScroll(float ScrollValue)
{
    if (bUIInputMode || FMath::IsNearlyZero(ScrollValue))
    {
        return;
    }

    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        Manager->InputToolbarScrollAction(ScrollValue);
    }
}

void APlayerCharacterController::Input_ToggleItemListPressed()
{
    if (!ConsumeInputDebounce(LastToggleItemListInputTime))
    {
        return;
    }

    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        Manager->InputToggleItemListAction();
        if (Manager->IsItemListWindowOpen())
        {
            ApplyUIInputMode(nullptr);
        }
        else
        {
            ApplyGameInputMode();
        }
    }
}

void APlayerCharacterController::Input_ThrowAwayPressed()
{
    if (bGameplayInputSuppressed || bUIInputMode) return;
    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        Manager->ThrowAwaySelectedToolbarItem();
    }
}

void APlayerCharacterController::Input_SnapPressed()
{
    if (!ConsumeInputDebounce(LastSnapInputTime))
    {
        return;
    }

    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        Manager->InputToggleSnapModeAction();
    }
}

void APlayerCharacterController::Input_VehicleMove(const FVector2D& MoveValue)
{
    if (bUIInputMode && !MoveValue.IsNearlyZero())
    {
        return;
    }

    if (AVehiclePawn* Vehicle = Cast<AVehiclePawn>(GetPawn()))
    {
        Vehicle->SetDriveInput(MoveValue.Y, MoveValue.X);
        return;
    }

    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        Manager->InputVehicleMoveAction(MoveValue);
    }
}

void APlayerCharacterController::Input_VehicleThrottle(float Throttle)
{
    if (bUIInputMode && !FMath::IsNearlyZero(Throttle))
    {
        return;
    }

    if (AVehiclePawn* Vehicle = Cast<AVehiclePawn>(GetPawn()))
    {
        Vehicle->SetThrottleInput(Throttle);
        return;
    }

    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        Manager->InputVehicleThrottleAction(Throttle);
    }
}

void APlayerCharacterController::Input_VehicleSteering(float Steering)
{
    if (bUIInputMode && !FMath::IsNearlyZero(Steering))
    {
        return;
    }

    if (AVehiclePawn* Vehicle = Cast<AVehiclePawn>(GetPawn()))
    {
        Vehicle->SetSteeringInput(Steering);
        return;
    }

    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        Manager->InputVehicleSteeringAction(Steering);
    }
}

void APlayerCharacterController::Input_VehicleStop()
{
    if (AVehiclePawn* Vehicle = Cast<AVehiclePawn>(GetPawn()))
    {
        Vehicle->ClearDriveInput();
        return;
    }

    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        Manager->InputVehicleMoveAction(FVector2D::ZeroVector);
    }
}

void APlayerCharacterController::ClearLatchedMovementInput()
{
    if (AVehiclePawn* Vehicle = Cast<AVehiclePawn>(GetPawn()))
    {
        Vehicle->ClearDriveInput();
    }

    if (ACharacterController* CharacterCtrl = Cast<ACharacterController>(GetPawn()))
    {
        CharacterCtrl->ClearTransientInputState();
    }

    ReapplyHeldGameplayInput();
}

// Debug toggle translated from the Blueprint flow into C++.
void APlayerCharacterController::Input_DebugPressed()
{
    if (!ConsumeInputDebounce(LastDebugInputTime))
    {
        return;
    }

    if (IsValid(SubSystem) && SubSystem->IsWorldLoading())
    {
        return;
    }

    if (!IsValid(DebugWidget))
    {
        UE_LOG(LogTemp, Verbose,
            TEXT("Debug toggle ignored because no DebugWidget is available from the central AssetRegistry or an explicit override."));
        return;
    }

    bIsDebug = !bIsDebug;
    DebugWidget->SetVisibility(bIsDebug ? ESlateVisibility::HitTestInvisible : ESlateVisibility::Collapsed);
}

void APlayerCharacterController::Input_ChatPressed()
{
    if (!bEnableSimulationChat || !ConsumeInputDebounce(LastChatInputTime))
    {
        return;
    }

    OpenSimulationChat();
}

bool APlayerCharacterController::HandleEscapeOrBackInput(const FKey& Key)
{
    if (bMenuWorldTravelPending)
    {
        return false;
    }

    if (!IsValid(SubSystem))
    {
        SubSystem = UGameManagerSubSystem::GetSubSystem(this);
    }

    if (UMultiplayerWorldSubSystem* Multiplayer = UMultiplayerWorldSubSystem::Get(this);
        IsValid(Multiplayer) && Multiplayer->CanCancelConnection())
    {
        Multiplayer->CancelClientConnection(this);
        return true;
    }

    if (!IsValid(SubSystem) || SubSystem->IsWorldLoading())
    {
        return false;
    }

    if (IsActiveMenuWidget(SettingsMenuWidget.Get()))
    {
        return SettingsMenuWidget->HandleEscapeOrBackInput(Key);
    }

    if (IsActiveMenuWidget(SimulationChat.Get()))
    {
        CloseSimulationChat();
        return true;
    }

    if (SubSystem->IsItemListWindowOpen())
    {
        SubSystem->SetItemListWindowOpen(false);
        ApplyGameInputMode();
        return true;
    }

    if (SubSystem->GetGamePaused() || IsActiveMenuWidget(PauseMenuWidget.Get()))
    {
        return TogglePauseFromInput();
    }

    if (Key == EKeys::Escape)
    {
        return TogglePauseFromInput();
    }

    return false;
}

void APlayerCharacterController::Input_PausePressed()
{
    TogglePauseFromInput();
}

bool APlayerCharacterController::TogglePauseFromInput()
{
    if (bMenuWorldTravelPending)
    {
        return false;
    }

    // Use wall-clock time because World->GetTimeSeconds() freezes while the game is paused.
    const double Now = FPlatformTime::Seconds();
    if (LastPauseInputTime >= 0.0 && FMath::Abs(Now - LastPauseInputTime) <= 0.08)
    {
        return false;
    }
    LastPauseInputTime = Now;

    if (!IsValid(SubSystem))
    {
        SubSystem = UGameManagerSubSystem::GetSubSystem(this);
    }

    if (!IsValid(SubSystem) || SubSystem->IsWorldLoading())
    {
        return false;
    }

    if (IsActiveMenuWidget(SimulationChat.Get()))
    {
        CloseSimulationChat();
        return true;
    }

    if (IsActiveMenuWidget(SettingsMenuWidget.Get()))
    {
        return SettingsMenuWidget->HandleEscapeOrBackInput(EKeys::Escape);
    }

    if (SubSystem->IsItemListWindowOpen())
    {
        SubSystem->SetItemListWindowOpen(false);
        ApplyGameInputMode();
        return true;
    }

    if (SubSystem->GetGamePaused() || IsActiveMenuWidget(PauseMenuWidget.Get()))
    {
        ClosePauseMenu(true);
        return true;
    }

    OpenPauseMenu();
    return IsActiveMenuWidget(PauseMenuWidget.Get()) || (IsValid(SubSystem) && SubSystem->GetGamePaused());
}


void APlayerCharacterController::OpenPauseMenu()
{
    if (bMenuWorldTravelPending)
    {
        return;
    }

    if (!IsValid(SubSystem))
    {
        SubSystem = UGameManagerSubSystem::GetSubSystem(this);
    }
    if (!IsValid(SubSystem) || SubSystem->IsWorldLoading())
    {
        return;
    }

    if (IsValid(SettingsMenuWidget))
    {
        SettingsMenuWidget->SetVisibility(ESlateVisibility::Collapsed);
    }

    if (!EnsurePauseMenuWidget())
    {
        UE_LOG(LogTemp, Warning,
            TEXT("Pause requested but no PauseMenuWidget is available from the central AssetRegistry or an explicit override."));
        return;
    }

    PauseMenuWidget->SetIsEnabled(true);
    PauseMenuWidget->SetVisibility(ESlateVisibility::Visible);
    PauseMenuWidget->ResetExitRequestState();
    SubSystem->SetGamePaused(true);
    ApplyUIInputMode(PauseMenuWidget.Get());
    bPrevGamePaused = IsValid(SubSystem) ? SubSystem->GetGamePaused() : false;
}

void APlayerCharacterController::ClosePauseMenu(bool bResumeGame)
{
    if (bMenuWorldTravelPending)
    {
        return;
    }

    if (!IsValid(SubSystem))
    {
        SubSystem = UGameManagerSubSystem::GetSubSystem(this);
    }

    if (IsValid(SettingsMenuWidget))
    {
        SettingsMenuWidget->SetVisibility(ESlateVisibility::Collapsed);
    }
    if (IsValid(PauseMenuWidget))
    {
        PauseMenuWidget->SetVisibility(ESlateVisibility::Collapsed);
    }

    if (bResumeGame && IsValid(SubSystem))
    {
        SubSystem->SetGamePaused(false);
    }

    ApplyGameInputMode();
    bPrevGamePaused = IsValid(SubSystem) ? SubSystem->GetGamePaused() : false;
}

bool APlayerCharacterController::EnsurePauseMenuWidget()
{
    if (!IsLocalController() || !GetLocalPlayer() || !GetWorld() || !GetWorld()->GetGameViewport())
        return false;
    if (!IsValid(PauseMenuWidget))
    {
        UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
        if (IsValid(Registry)) Registry->EnsureMenuDefaults();
        UClass* WidgetClass = IsValid(Registry) ? Registry->PauseMenuWidgetClass.LoadSynchronous() : nullptr;
        if (!IsUsablePlayerWidgetClass(WidgetClass, UPauseMenuWidget::StaticClass()))
        {
            WidgetClass = UPauseMenuWidget::StaticClass();
        }
        SetPauseMenuWidget(CreateWidget<UPauseMenuWidget>(this, WidgetClass));
    }
    return IsValid(PauseMenuWidget)
        && (PauseMenuWidget->IsInViewport() || PauseMenuWidget->AddToPlayerScreen(50));
}

bool APlayerCharacterController::EnsurePauseSettingsWidget()
{
    if (!IsLocalController() || !GetLocalPlayer() || !GetWorld() || !GetWorld()->GetGameViewport())
        return false;
    if (!IsValid(SettingsMenuWidget))
    {
        UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
        if (IsValid(Registry)) Registry->EnsureMenuDefaults();
        UClass* WidgetClass = IsValid(Registry) ? Registry->SettingsMenuWidgetClass.LoadSynchronous() : nullptr;
        if (!IsUsablePlayerWidgetClass(WidgetClass, USettingsMenuWidget::StaticClass()))
        {
            WidgetClass = USettingsMenuWidget::StaticClass();
        }
        SetSettingsMenuWidget(CreateWidget<USettingsMenuWidget>(this, WidgetClass));
    }
    return IsValid(SettingsMenuWidget)
        && (SettingsMenuWidget->IsInViewport() || SettingsMenuWidget->AddToPlayerScreen(60));
}

void APlayerCharacterController::ShowSettingsMenuFromPause()
{
    if (bMenuWorldTravelPending)
    {
        return;
    }

    if (!IsValid(SubSystem))
    {
        SubSystem = UGameManagerSubSystem::GetSubSystem(this);
    }
    if (!IsValid(SubSystem) || SubSystem->IsWorldLoading())
    {
        return;
    }

    if (!EnsurePauseSettingsWidget())
    {
        UE_LOG(LogTemp, Warning,
            TEXT("Settings requested from pause but no SettingsMenuWidget is available from the central AssetRegistry or an explicit override."));
        return;
    }

    if (IsValid(PauseMenuWidget))
    {
        PauseMenuWidget->SetVisibility(ESlateVisibility::Collapsed);
    }

    SettingsMenuWidget->InitializeSettingsFromSavedData();
    SettingsMenuWidget->SetIsEnabled(true);
    SettingsMenuWidget->SetVisibility(ESlateVisibility::Visible);
    SubSystem->SetGamePaused(true);
    ApplyUIInputMode(SettingsMenuWidget.Get());
    bPrevGamePaused = IsValid(SubSystem) ? SubSystem->GetGamePaused() : false;
}

void APlayerCharacterController::ReturnToPauseMenuFromSettings()
{
    if (bMenuWorldTravelPending)
    {
        return;
    }

    if (IsValid(SettingsMenuWidget))
    {
        SettingsMenuWidget->SetVisibility(ESlateVisibility::Collapsed);
    }

    if (!IsValid(SubSystem))
    {
        SubSystem = UGameManagerSubSystem::GetSubSystem(this);
    }
    if (IsValid(SubSystem) && !SubSystem->IsWorldLoading())
    {
        SubSystem->SetGamePaused(true);
    }

    if (IsValid(PauseMenuWidget))
    {
        PauseMenuWidget->SetIsEnabled(true);
        PauseMenuWidget->SetVisibility(ESlateVisibility::Visible);
        PauseMenuWidget->ResetExitRequestState();
    }
    ApplyUIInputMode(PauseMenuWidget.Get());
    bPrevGamePaused = IsValid(SubSystem) ? SubSystem->GetGamePaused() : false;
}

void APlayerCharacterController::ExitToWorldSelectionFromPauseMenu()
{
    TryExitToWorldSelectionFromPauseMenu();
}

bool APlayerCharacterController::TryExitToWorldSelectionFromPauseMenu()
{
    // Multiple listeners may be serialized on the same WBP button. Once one listener has started
    // a valid request, every later listener should treat the request as accepted rather than
    // re-enabling the pause UI or attempting a second OpenLevel.
    if (bMenuWorldTravelPending)
    {
        UE_LOG(LogTemp, Verbose, TEXT("[MenuTravel] Pause Exit is already pending on this controller."));
        return true;
    }

    const TSoftObjectPtr<UWorld> DestinationWorld = ResolveMainWorld();
    if (DestinationWorld.IsNull())
    {
        UE_LOG(LogTemp, Error,
            TEXT("[MenuTravel] Cannot leave gameplay: AssetRegistry.MainWorld is empty."));
        return false;
    }

    bMenuWorldTravelPending = true;

    if (IsValid(SettingsMenuWidget))
    {
        SettingsMenuWidget->SetIsEnabled(false);
        SettingsMenuWidget->SetVisibility(ESlateVisibility::Collapsed);
    }
    if (IsValid(PauseMenuWidget))
    {
        PauseMenuWidget->SetIsEnabled(false);
        PauseMenuWidget->SetVisibility(ESlateVisibility::Collapsed);
    }

    LockInputForMenuWorldTravel();
    UE_LOG(LogTemp, Display, TEXT("[MenuTravel] Pause Exit accepted; requesting MainWorld with WorldSelection UI."));

    if (!UGameManagerSubSystem::TryOpenWorldSelectionScreen(this, DestinationWorld))
    {
        UE_LOG(LogTemp, Error, TEXT("[MenuTravel] World-selection travel request was rejected before OpenLevel."));
        RestorePauseMenuAfterRejectedTravel();
        return false;
    }

    ArmMenuWorldTravelWatchdog();
    return true;
}



UGameManagerSubSystem* APlayerCharacterController::GetGameManager()
{
    UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(this);
    if (!IsValid(Manager))
    {
        return nullptr;
    }

    SubSystem = Manager;
    if (GetNetMode() == NM_Client)
    {
        Manager->StartClientGameplaySession(this);
    }
    return Manager;
}

void APlayerCharacterController::UpdateRotation(float DeltaTime)
{
    if (RotationInput.ContainsNaN())
    {
        RotationInput = FRotator::ZeroRotator;
        return;
    }

    ACharacterController* ControlledCharacter = Cast<ACharacterController>(GetPawn());
    auto* Movement = ControlledCharacter ? Cast<UCharacterControllerMovementComponent>(ControlledCharacter->GetCharacterMovement()) : nullptr;
    if (!Movement || !FMath::IsFinite(DeltaTime))
    {
        GravityViewPawn.Reset();
        GravityViewFrame = FQuat::Identity;
        Super::UpdateRotation(DeltaTime);
        return;
    }

    Movement->RefreshGravity();
    const FVector Up = (-Movement->GetGravityDirection()).GetSafeNormal();
    // Standard vertical gravity fast-path: bypass quaternion<->Euler round-trips to eliminate gimbal flips and roll drift.
    if (Up.IsNearlyZero() || Up.Equals(FVector::UpVector, 1.0e-4))
    {
        GravityViewPawn = ControlledCharacter;
        GravityViewFrame = FQuat::Identity;
        Super::UpdateRotation(DeltaTime);
        return;
    }

    const bool bNewPawn = GravityViewPawn.Get() != ControlledCharacter;
    if (bNewPawn)
    {
        GravityViewPawn = ControlledCharacter;
        GravityViewFrame = FQuat::FindBetweenNormals(FVector::UpVector, Up);
    }

    const FVector PreviousUp = GravityViewFrame.GetUpVector().GetSafeNormal();
    const double UpDot = FVector::DotProduct(PreviousUp, Up);
    const FQuat Transport = (UpDot < -0.9999)
        ? FQuat(GravityViewFrame.GetRightVector().GetSafeNormal(), PI)
        : FQuat::FindBetweenNormals(PreviousUp, Up);

    const FQuat WorldView = (Transport * GetControlRotation().Quaternion()).GetNormalized();
    GravityViewFrame = (Transport * GravityViewFrame).GetNormalized();
    FRotator LocalView = (GravityViewFrame.Inverse() * WorldView).Rotator();
    FRotator DeltaRot = RotationInput;
    if (LocalView.ContainsNaN() || DeltaRot.ContainsNaN())
    {
        RotationInput = FRotator::ZeroRotator;
        return;
    }

    // Pitch limits and mouse yaw operate around the current gravity frame, including at the poles.
    if (PlayerCameraManager) PlayerCameraManager->ProcessViewRotation(DeltaTime, LocalView, DeltaRot);
    else LocalView += DeltaRot;
    LocalView.Roll = 0.0f;
    const FRotator View = (GravityViewFrame * LocalView.Quaternion()).GetNormalized().Rotator();
    SetControlRotation(View);
    if (APawn* ViewPawn = GetPawnOrSpectator()) ViewPawn->FaceRotation(View, DeltaTime);
}
