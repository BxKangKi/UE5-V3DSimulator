/**
 * @file GameSystemViewportClient.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "System/GameSystemViewportClient.h"
#include "Character/PlayerCharacterController.h"
#include "Engine/World.h"
#include "TimerManager.h"
#include "UnrealClient.h"
#include "Framework/Application/IInputProcessor.h"
#include "GenericPlatform/ICursor.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/PlayerController.h"
#include "GameMode/MainGameMode.h"
#include "InputCoreTypes.h"
#include "Layout/WidgetPath.h"
#include "Setting/GameSettings.h"
#include "System/GameManagerSubSystem.h"
#include "System/MultiplayerWorldSubSystem.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWindow.h"

namespace
{
	bool ShouldViewportKeepCursorVisible(const UWorld* World)
	{
		if (!IsValid(World))
		{
			return true;
		}
		if (Cast<AMainGameMode>(World->GetAuthGameMode()) != nullptr)
		{
			return true;
		}
		if (const UGameManagerSubSystem* Manager = UGameManagerSubSystem::FindGameManager(World))
		{
			if (Manager->IsWorldLoading() || Manager->GetGamePaused())
			{
				return true;
			}
		}
		const APlayerController* PC = World->GetFirstPlayerController();
		if (!IsValid(PC))
		{
			return true;
		}
		if (PC->ShouldShowMouseCursor())
		{
			return true;
		}
		if (const APlayerCharacterController* V3DPC = Cast<APlayerCharacterController>(PC))
		{
			return V3DPC->IsUIInputMode() || V3DPC->HasActiveModalOrOverlayUI() || V3DPC->IsTouchInterfaceEnabled();
		}
		return true;
	}

	bool IsEscapeOrBackKey(const FKey& Key)
	{
		return Key == EKeys::Escape || Key == EKeys::Gamepad_FaceButton_Right;
	}
}

class FGameSystemEscapeInputProcessor final : public IInputProcessor
{
public:
	explicit FGameSystemEscapeInputProcessor(UGameSystemViewportClient* InOwner)
		: OwnerViewportClient(InOwner)
	{
	}

	void ResetCursorTracking()
	{
		LastGameplayCursorPos.Reset();
		PendingRecenterPos.Reset();
		RecenterIgnoreUntilFrame = 0;
	}

	virtual void Tick(const float DeltaTime, FSlateApplication& SlateApp, TSharedRef<ICursor> Cursor) override
	{
		(void)DeltaTime;
		UGameSystemViewportClient* ViewportClient = OwnerViewportClient.Get();
		if (!IsValid(ViewportClient))
		{
			LastGameplayCursorPos.Reset();
			return;
		}

		UWorld* CurrentWorld = ViewportClient->GetWorld();
		if (!IsValid(CurrentWorld) || CurrentWorld->bIsTearingDown || ShouldViewportKeepCursorVisible(CurrentWorld))
		{
			LastGameplayCursorPos.Reset();
			if (TSharedPtr<SViewport> ViewportWidget = ViewportClient->GetGameViewportWidget();
				ViewportWidget.IsValid() && ViewportWidget->HasMouseCapture())
			{
				ViewportClient->ReassertVisibleCursorIfNeeded();
			}
			return;
		}

		// Fast-path: when Slate mouse-move events are arriving normally, skip expensive
		// per-frame viewport/window resolution in Tick completely.
		const FVector2D CursorPos = Cursor->GetPosition();
		if (LastMouseMoveEventFrame + 1 >= GFrameCounter)
		{
			LastGameplayCursorPos = CursorPos;
			return;
		}

		TSharedPtr<SViewport> ViewportWidget;
		if (!ResolveActiveGameViewport(SlateApp, ViewportClient, true, ViewportWidget))
		{
			LastGameplayCursorPos.Reset();
			return;
		}

#if WITH_EDITOR
		if (GIsEditor && !SlateApp.IsActive())
		{
			LastGameplayCursorPos.Reset();
			return;
		}
#endif

#if !PLATFORM_MAC
		if (ViewportWidget->HasMouseCapture())
		{
			LastGameplayCursorPos = CursorPos;
			PendingRecenterPos.Reset();
			return;
		}
#endif

		if (ShouldSuppressRecenterSpike(CursorPos))
		{
			LastGameplayCursorPos = CursorPos;
			return;
		}

		if (!LastGameplayCursorPos.IsSet())
		{
			LastGameplayCursorPos = CursorPos;
			return;
		}

		const FVector2D Delta = CursorPos - LastGameplayCursorPos.GetValue();
		LastGameplayCursorPos = CursorPos;
		if (Delta.IsNearlyZero(1.0e-4) || Delta.SizeSquared() > FMath::Square(300.0))
		{
			return;
		}

		ForwardUncapturedLookDelta(SlateApp, CurrentWorld, ViewportWidget.ToSharedRef(), Delta, CursorPos);
	}

	virtual bool HandleKeyDownEvent(FSlateApplication& SlateApp, const FKeyEvent& InKeyEvent) override
	{
		if (InKeyEvent.IsRepeat())
		{
			return false;
		}

		const FKey Key = InKeyEvent.GetKey();
		if (!IsEscapeOrBackKey(Key))
		{
			return false;
		}

		UGameSystemViewportClient* ViewportClient = OwnerViewportClient.Get();
		if (!IsValid(ViewportClient))
		{
			return false;
		}

		TSharedPtr<SViewport> ViewportWidget;
		if (!ResolveActiveGameViewport(SlateApp, ViewportClient, false, ViewportWidget))
		{
			return false;
		}

		const TSharedPtr<SWindow> GameWindow = SlateApp.FindWidgetWindow(ViewportWidget.ToSharedRef());
		// UMG widgets added via AddToViewport()/AddToPlayerScreen() live inside the game viewport's
		// parent overlay (sibling of SViewport), not as children of SViewport itself.
		const TSharedPtr<SWidget> ViewportContainer = ViewportWidget->GetParentWidget();
		const auto IsWidgetInsideViewportOrGameWindow = [&SlateApp, &ViewportWidget, &ViewportContainer, &GameWindow](const TSharedPtr<SWidget>& Widget)
		{
			if (!Widget.IsValid())
			{
				return false;
			}
			if (GameWindow.IsValid() && Widget == GameWindow)
			{
				return true;
			}
			if (ViewportContainer.IsValid() && Widget == ViewportContainer)
			{
				return true;
			}
			FWidgetPath WidgetPath;
			if (!SlateApp.FindPathToWidget(Widget.ToSharedRef(), WidgetPath))
			{
				return false;
			}
			return WidgetPath.ContainsWidget(ViewportWidget.Get())
				|| (ViewportContainer.IsValid() && WidgetPath.ContainsWidget(ViewportContainer.Get()));
		};

#if WITH_EDITOR
		// Only guard against stealing Escape from unrelated Unreal Editor panels when actually running inside PIE.
		// If the game viewport is visible and its window is active, allow Escape through even if a
		// just-closed widget cleared Slate keyboard focus.
		if (GIsEditor)
		{
			if (!ViewportWidget->GetVisibility().IsVisible())
			{
				return false;
			}
			if (const TSharedPtr<SWidget> FocusedWidget = SlateApp.GetKeyboardFocusedWidget(); FocusedWidget.IsValid())
			{
				const bool bGameWindowActive = GameWindow.IsValid() && SlateApp.GetActiveTopLevelWindow() == GameWindow;
				if (!IsWidgetInsideViewportOrGameWindow(FocusedWidget) && !bGameWindowActive)
				{
					return false;
				}
			}
		}
#endif

		const bool bHandled = ViewportClient->HandleEscapeOrBackKey(Key);
		if (bHandled)
		{
			// Closing a PIE menu can bump Slate keyboard focus to an outer Editor container.
			// Clear leaked focus without focusing SViewport itself so UMG buttons stay clickable
			// and consecutive Escape presses continue to work immediately.
			const TSharedPtr<SWidget> PostFocus = SlateApp.GetKeyboardFocusedWidget();
			if (PostFocus.IsValid() && !IsWidgetInsideViewportOrGameWindow(PostFocus))
			{
				SlateApp.ClearKeyboardFocus(EFocusCause::SetDirectly);
			}
		}
		return bHandled;
	}

	virtual bool HandleMouseMoveEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent) override
	{
		// When gameplay starts right after world loading on macOS packaged builds (first play),
		// FSceneViewport may not emit MouseX/MouseY axis deltas yet. Forward cursor deltas
		// whenever native look input did not already drive the camera on the current/previous frame.
		UGameSystemViewportClient* ViewportClient = OwnerViewportClient.Get();
		if (!IsValid(ViewportClient))
		{
			LastGameplayCursorPos.Reset();
			return false;
		}

		UWorld* CurrentWorld = ViewportClient->GetWorld();
		if (!IsValid(CurrentWorld) || CurrentWorld->bIsTearingDown || ShouldViewportKeepCursorVisible(CurrentWorld))
		{
			LastGameplayCursorPos.Reset();
			return false;
		}

		TSharedPtr<SViewport> ViewportWidget;
		if (!ResolveActiveGameViewport(SlateApp, ViewportClient, true, ViewportWidget))
		{
			LastGameplayCursorPos.Reset();
			return false;
		}

#if WITH_EDITOR
		if (GIsEditor)
		{
			if (!SlateApp.IsActive())
			{
				LastGameplayCursorPos.Reset();
				return false;
			}
			if (SlateApp.HasAnyMouseCaptor() && !ViewportWidget->HasMouseCapture())
			{
				LastGameplayCursorPos.Reset();
				return false;
			}
			if (const TSharedPtr<SWidget> FocusedWidget = SlateApp.GetKeyboardFocusedWidget(); FocusedWidget.IsValid())
			{
				const TSharedPtr<SWindow> GameWindow = SlateApp.FindWidgetWindow(ViewportWidget.ToSharedRef());
				if (FocusedWidget != GameWindow)
				{
					FWidgetPath FocusedPath;
					if (SlateApp.FindPathToWidget(FocusedWidget.ToSharedRef(), FocusedPath)
						&& !FocusedPath.ContainsWidget(ViewportWidget.Get()))
					{
						LastGameplayCursorPos.Reset();
						return false;
					}
				}
			}
		}
#endif

		LastMouseMoveEventFrame = GFrameCounter;
		const FVector2D CurrentPos = MouseEvent.GetScreenSpacePosition();

#if !PLATFORM_MAC
		// When the game viewport already owns native mouse capture on Windows/Linux, FSceneViewport
		// handles raw mouse deltas and cursor locking directly. Never run uncaptured fallback or
		// manual cursor warping on top of it (which causes reverse-direction jumps and stutters).
		if (ViewportWidget->HasMouseCapture())
		{
			LastGameplayCursorPos = CurrentPos;
			PendingRecenterPos.Reset();
			return false;
		}
#endif

		if (ShouldSuppressRecenterSpike(CurrentPos))
		{
			LastGameplayCursorPos = CurrentPos;
			return false;
		}

		FVector2D Delta = MouseEvent.GetCursorDelta();
		if (Delta.IsNearlyZero(1.0e-4) && LastGameplayCursorPos.IsSet())
		{
			Delta = CurrentPos - LastGameplayCursorPos.GetValue();
		}
		LastGameplayCursorPos = CurrentPos;

		// Reject synthetic OS cursor-warp spikes (e.g., focus re-entry or center recenter) so they never reverse the camera.
		if (Delta.IsNearlyZero(1.0e-4) || Delta.SizeSquared() > FMath::Square(300.0))
		{
			return false;
		}

		ForwardUncapturedLookDelta(SlateApp, CurrentWorld, ViewportWidget.ToSharedRef(), Delta, CurrentPos);
		return false;
	}

private:
	static bool ResolveActiveGameViewport(
		FSlateApplication& SlateApp,
		UGameSystemViewportClient* ViewportClient,
		const bool bRequireVisible,
		TSharedPtr<SViewport>& OutViewportWidget)
	{
		OutViewportWidget = ViewportClient->GetGameViewportWidget();
		if (!OutViewportWidget.IsValid())
		{
			return false;
		}
		if (bRequireVisible && !OutViewportWidget->GetVisibility().IsVisible())
		{
			return false;
		}

		TSharedPtr<SWindow> GameWindow = SlateApp.FindWidgetWindow(OutViewportWidget.ToSharedRef());
		if (!GameWindow.IsValid() || GameWindow->IsWindowMinimized())
		{
			return false;
		}

		// On macOS packaged/standalone builds (especially first launch or fullscreen Space
		// transitions), GetActiveTopLevelWindow() can return nullptr even while the game
		// window is focused and receiving keyboard/mouse events; only bail if a DIFFERENT
		// top-level window is active.
		if (const TSharedPtr<SWindow> ActiveWindow = SlateApp.GetActiveTopLevelWindow();
			ActiveWindow.IsValid() && ActiveWindow != GameWindow)
		{
			// In PIE, respect external Editor windows. In Standalone/Packaged, only bail for
			// unrelated top-level windows when mouse-look polling is active (bRequireVisible).
#if WITH_EDITOR
			if (GIsEditor || bRequireVisible)
#else
			if (bRequireVisible)
#endif
			{
				return false;
			}
		}
		return true;
	}

	bool ShouldSuppressRecenterSpike(const FVector2D& CurrentPos)
	{
		if (PendingRecenterPos.IsSet() && FVector2D::DistSquared(CurrentPos, PendingRecenterPos.GetValue()) <= 25.0)
		{
			PendingRecenterPos.Reset();
			RecenterIgnoreUntilFrame = 0;
			return true;
		}
		if (RecenterIgnoreUntilFrame >= GFrameCounter)
		{
			return true;
		}
		PendingRecenterPos.Reset();
		return false;
	}

	void ForwardUncapturedLookDelta(
		FSlateApplication& SlateApp,
		UWorld* CurrentWorld,
		const TSharedRef<SViewport>& ViewportWidget,
		const FVector2D& Delta,
		const FVector2D& CursorPos)
	{
		// Only drive uncaptured fallback when native look has genuinely stalled (30+ frames, not a brief pause),
		// so normal mouse pauses never trigger double-input or reverse-axis fallback.
		if (APlayerCharacterController* PlayerPC = Cast<APlayerCharacterController>(CurrentWorld->GetFirstPlayerController());
			IsValid(PlayerPC) && !PlayerPC->IsUIInputMode() && !PlayerPC->HasActiveModalOrOverlayUI() && !PlayerPC->IsTouchInterfaceEnabled())
		{
			const uint64 LastNativeFrame = PlayerPC->GetLastNativeLookFrame();
			const bool bNativeLookActive = (LastNativeFrame != 0) && (LastNativeFrame + 30 >= GFrameCounter);
			if (!bNativeLookActive)
			{
				constexpr double UncapturedLookScale = 0.18;
				PlayerPC->Input_Look(FVector2D(Delta.X * UncapturedLookScale, Delta.Y * UncapturedLookScale));
				RecenterIfNearViewportEdge(SlateApp, ViewportWidget, CursorPos);
			}
		}
	}

	void RecenterIfNearViewportEdge(FSlateApplication& SlateApp, const TSharedRef<SViewport>& ViewportWidget, const FVector2D& CurrentPos)
	{
		// Only recenter when uncaptured AND approaching the viewport border so 360-degree turn never stalls,
		// while recording a short grace window so the synthetic OS warp event back to Center is discarded.
		const FGeometry& Geo = ViewportWidget->GetCachedGeometry();
		const FVector2D AbsPos = Geo.GetAbsolutePosition();
		const FVector2D AbsSize = Geo.GetAbsoluteSize();
		constexpr double EdgeMargin = 14.0;
		if (AbsSize.X > 64.0 && AbsSize.Y > 64.0
			&& (CurrentPos.X <= AbsPos.X + EdgeMargin || CurrentPos.X >= AbsPos.X + AbsSize.X - EdgeMargin
				|| CurrentPos.Y <= AbsPos.Y + EdgeMargin || CurrentPos.Y >= AbsPos.Y + AbsSize.Y - EdgeMargin))
		{
			const FVector2D Center = AbsPos + (AbsSize * 0.5);
			PendingRecenterPos = Center;
			RecenterIgnoreUntilFrame = GFrameCounter + 2;
			SlateApp.SetCursorPos(Center);
			LastGameplayCursorPos = Center;
		}
	}

	TWeakObjectPtr<UGameSystemViewportClient> OwnerViewportClient;
	TOptional<FVector2D> LastGameplayCursorPos;
	TOptional<FVector2D> PendingRecenterPos;
	uint64 RecenterIgnoreUntilFrame = 0;
	uint64 LastMouseMoveEventFrame = 0;
};

void UGameSystemViewportClient::Init(FWorldContext& WorldContext, UGameInstance* OwningGameInstance, bool bCreateNewAudioDevice)
{
	Super::Init(WorldContext, OwningGameInstance, bCreateNewAudioDevice);

	if (FSlateApplication::IsInitialized())
	{
		if (!AppActivationDelegateHandle.IsValid())
		{
			AppActivationDelegateHandle = FSlateApplication::Get().OnApplicationActivationStateChanged().AddUObject(
				this, &UGameSystemViewportClient::HandleApplicationActivationStateChanged);
		}
		if (!EscapeInputProcessor.IsValid())
		{
			EscapeInputProcessor = MakeShared<FGameSystemEscapeInputProcessor>(this);
			FSlateApplication::Get().RegisterInputPreProcessor(EscapeInputProcessor, 0);
		}
	}
	if (!ViewportResizedDelegateHandle.IsValid())
	{
		ViewportResizedDelegateHandle = FViewport::ViewportResizedEvent.AddUObject(
			this, &UGameSystemViewportClient::HandleViewportResized);
	}
	ReassertVisibleCursorIfNeeded();
}

void UGameSystemViewportClient::BeginDestroy()
{
	if (EscapeInputProcessor.IsValid())
	{
		if (FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().UnregisterInputPreProcessor(EscapeInputProcessor);
		}
		EscapeInputProcessor.Reset();
	}
	if (ViewportResizedDelegateHandle.IsValid())
	{
		FViewport::ViewportResizedEvent.Remove(ViewportResizedDelegateHandle);
		ViewportResizedDelegateHandle.Reset();
	}
	if (UWorld* CurrentWorld = GetWorld(); IsValid(CurrentWorld))
	{
		CurrentWorld->GetTimerManager().ClearTimer(WindowedSizeSaveTimerHandle);
	}
	if (AppActivationDelegateHandle.IsValid())
	{
		if (FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().OnApplicationActivationStateChanged().Remove(AppActivationDelegateHandle);
		}
		AppActivationDelegateHandle.Reset();
	}

	Super::BeginDestroy();
}

bool UGameSystemViewportClient::HandleEscapeOrBackKey(const FKey& Key)
{
	UWorld* CurrentWorld = GetWorld();
	if (!IsValid(CurrentWorld))
	{
		return false;
	}

	if (AMainGameMode* MainGM = Cast<AMainGameMode>(CurrentWorld->GetAuthGameMode()); IsValid(MainGM))
	{
		if (MainGM->HandleEscapeOrBackInput(Key))
		{
			ReassertVisibleCursorIfNeeded();
			return true;
		}
	}

	if (APlayerCharacterController* PlayerPC = Cast<APlayerCharacterController>(CurrentWorld->GetFirstPlayerController()); IsValid(PlayerPC))
	{
		if (PlayerPC->HandleEscapeOrBackInput(Key))
		{
			// Only force-reassert cursor visibility when UI/Pause is now active;
			// gameplay capture is managed directly by ApplyGameInputMode().
			if (ShouldViewportKeepCursorVisible(CurrentWorld))
			{
				ReassertVisibleCursorIfNeeded();
			}
			return true;
		}
	}

	if (UMultiplayerWorldSubSystem* Multiplayer = UMultiplayerWorldSubSystem::Get(CurrentWorld);
		IsValid(Multiplayer) && Multiplayer->CanCancelConnection())
	{
		Multiplayer->CancelClientConnection(CurrentWorld);
		ReassertVisibleCursorIfNeeded();
		return true;
	}

	return false;
}

void UGameSystemViewportClient::HandleViewportResized(FViewport* ResizedViewport, const uint32 Unused)
{
	(void)Unused;
#if WITH_EDITOR
	if (GIsEditor) return;
#endif
	if (IsRunningCommandlet() || !ResizedViewport || ResizedViewport != Viewport)
	{
		return;
	}

	UWorld* CurrentWorld = GetWorld();
	if (!IsValid(CurrentWorld))
	{
		return;
	}

	UGameManagerSubSystem* Manager = UGameManagerSubSystem::FindGameManager(CurrentWorld);
	UGameSettings* LocalSettings = IsValid(Manager) ? Manager->GetGameSettings() : nullptr;
	if (!IsValid(LocalSettings) || !LocalSettings->CaptureLiveWindowedSize())
	{
		return;
	}

	// Debounce disk write while the user drags the window border.
	TWeakObjectPtr<UGameSettings> WeakSettings(LocalSettings);
	CurrentWorld->GetTimerManager().SetTimer(
		WindowedSizeSaveTimerHandle,
		[WeakSettings]()
		{
			if (UGameSettings* Settings = WeakSettings.Get())
			{
				Settings->CaptureLiveWindowedSize();
				Settings->SaveSettingsData();
			}
		},
		0.4f,
		false);
}

void UGameSystemViewportClient::HandleApplicationActivationStateChanged(const bool bIsActive)
{
	if (EscapeInputProcessor.IsValid())
	{
		StaticCastSharedPtr<FGameSystemEscapeInputProcessor>(EscapeInputProcessor)->ResetCursorTracking();
	}

	if (bIsActive)
	{
		ReassertVisibleCursorIfNeeded();
		// On macOS, fullscreen Space / window activation animations finish 1+ frames after the
		// activation callback. Re-run once on the next tick so menu buttons remain clickable.
		if (UWorld* CurrentWorld = GetWorld())
		{
			TWeakObjectPtr<UGameSystemViewportClient> WeakSelf(this);
			CurrentWorld->GetTimerManager().SetTimerForNextTick([WeakSelf]()
			{
				if (UGameSystemViewportClient* Self = WeakSelf.Get())
				{
					Self->ReassertVisibleCursorIfNeeded();
				}
			});
		}
	}
}

bool UGameSystemViewportClient::InputKey(const FInputKeyEventArgs& EventArgs)
{
	// Handles the F11 key press cleanly without double-toggling.
	if (EventArgs.Key == EKeys::F11 && EventArgs.Event == IE_Pressed)
	{
		UGameManagerSubSystem::ToggleFullscreen();
		ReassertVisibleCursorIfNeeded();
		return true;
	}

	// Secondary fallback for Escape / Back if the Slate input preprocessor did not intercept it
	// (e.g., during macOS fullscreen/Space transitions). APlayerCharacterController's 80 ms
	// wall-clock debounce prevents any double-toggle.
	if (IsEscapeOrBackKey(EventArgs.Key) && EventArgs.Event == IE_Pressed)
	{
		if (HandleEscapeOrBackKey(EventArgs.Key))
		{
			return true;
		}
	}

	// On macOS/Windows packaged builds, never allow viewport mouse capture to swallow UI clicks.
	if (EventArgs.Key.IsMouseButton() && ShouldViewportKeepCursorVisible(GetWorld()))
	{
		ReassertVisibleCursorIfNeeded();
	}

	return Super::InputKey(EventArgs);
}

EMouseCursor::Type UGameSystemViewportClient::GetCursor(FViewport* InViewport, int32 X, int32 Y)
{
	const EMouseCursor::Type BaseCursor = Super::GetCursor(InViewport, X, Y);
	if (BaseCursor == EMouseCursor::None && ShouldViewportKeepCursorVisible(GetWorld()))
	{
		return EMouseCursor::Default;
	}
	return BaseCursor;
}

void UGameSystemViewportClient::ReceivedFocus(FViewport* InViewport)
{
	Super::ReceivedFocus(InViewport);
	ReassertVisibleCursorIfNeeded();
}

void UGameSystemViewportClient::CapturedMouseMove(FViewport* InViewport, int32 X, int32 Y)
{
	if (ShouldViewportKeepCursorVisible(GetWorld()))
	{
		ReassertVisibleCursorIfNeeded();
		return;
	}
	if (InViewport)
	{
		InViewport->LockMouseToViewport(true);
	}
	Super::CapturedMouseMove(InViewport, X, Y);
}

bool UGameSystemViewportClient::HideCursorDuringCapture() const
{
	if (ShouldViewportKeepCursorVisible(GetWorld()))
	{
		return false;
	}
	return Super::HideCursorDuringCapture();
}

void UGameSystemViewportClient::ReassertVisibleCursorIfNeeded()
{
	if (ShouldViewportKeepCursorVisible(GetWorld()))
	{
		SetMouseCaptureMode(EMouseCaptureMode::NoCapture);
		SetMouseLockMode(EMouseLockMode::DoNotLock);
		SetHideCursorDuringCapture(false);
		if (Viewport)
		{
			Viewport->CaptureMouse(false);
			Viewport->LockMouseToViewport(false);
		}
		if (FSlateApplication::IsInitialized())
		{
			const TSharedPtr<SViewport> ViewportWidget = GetGameViewportWidget();
			if (ViewportWidget.IsValid() && ViewportWidget->HasMouseCapture())
			{
				FSlateApplication::Get().ReleaseAllPointerCapture();
			}
		}
	}
	else if (const UWorld* CurrentWorld = GetWorld();
		IsValid(CurrentWorld) && Cast<APlayerCharacterController>(CurrentWorld->GetFirstPlayerController()) != nullptr)
	{
		SetMouseCaptureMode(EMouseCaptureMode::CapturePermanently_IncludingInitialMouseDown);
		SetMouseLockMode(EMouseLockMode::LockOnCapture);
		SetHideCursorDuringCapture(true);
		if (Viewport)
		{
			const TSharedPtr<SViewport> ViewportWidget = GetGameViewportWidget();
			const bool bHasSlateCapture = ViewportWidget.IsValid() && ViewportWidget->HasMouseCapture();
			if (bHasSlateCapture)
			{
				Viewport->CaptureMouse(true);
				Viewport->LockMouseToViewport(true);
			}
			else
			{
				Viewport->LockMouseToViewport(false);
			}
		}
	}
	if (FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().QueryCursor();
	}
}
