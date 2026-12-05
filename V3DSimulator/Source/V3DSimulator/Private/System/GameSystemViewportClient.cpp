/**
 * @file GameSystemViewportClient.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "System/GameSystemViewportClient.h"
#include "Character/PlayerCharacterController.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/PlayerController.h"
#include "System/GameManagerSubSystem.h"

namespace
{
	bool ShouldViewportKeepCursorVisible(const UWorld* World)
	{
		if (!IsValid(World))
		{
			return false;
		}
		const APlayerController* PC = World->GetFirstPlayerController();
		if (!IsValid(PC))
		{
			return false;
		}
		if (PC->ShouldShowMouseCursor())
		{
			return true;
		}
		if (const APlayerCharacterController* V3DPC = Cast<APlayerCharacterController>(PC))
		{
			return V3DPC->HasActiveModalOrOverlayUI();
		}
		return false;
	}
}

bool UGameSystemViewportClient::InputKey(const FInputKeyEventArgs &EventArgs)
{
	// Handles the F11 key press.
	if (EventArgs.Key == EKeys::F11 && EventArgs.Event == IE_Pressed)
	{
		UGameManagerSubSystem::ToggleFullscreen();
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

void UGameSystemViewportClient::ReassertVisibleCursorIfNeeded()
{
	if (ShouldViewportKeepCursorVisible(GetWorld()))
	{
		SetMouseCaptureMode(EMouseCaptureMode::NoCapture);
		SetMouseLockMode(EMouseLockMode::DoNotLock);
		SetHideCursorDuringCapture(false);
	}
	else if (const UWorld* World = GetWorld(); IsValid(World) && IsValid(World->GetFirstPlayerController()))
	{
		SetMouseCaptureMode(EMouseCaptureMode::CapturePermanently_IncludingInitialMouseDown);
		SetMouseLockMode(EMouseLockMode::LockAlways);
		SetHideCursorDuringCapture(true);
	}
	if (FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().QueryCursor();
	}
}