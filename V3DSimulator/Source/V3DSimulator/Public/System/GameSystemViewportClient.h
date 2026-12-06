/**
 * @file GameSystemViewportClient.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "Engine/GameViewportClient.h"
#include "GameSystemViewportClient.generated.h"

class IInputProcessor;

UCLASS()
class V3DSIMULATOR_API UGameSystemViewportClient : public UGameViewportClient
{
	GENERATED_BODY()

public:
	virtual void Init(struct FWorldContext& WorldContext, UGameInstance* OwningGameInstance, bool bCreateNewAudioDevice = true) override;
	virtual void BeginDestroy() override;
	virtual bool InputKey(const FInputKeyEventArgs& EventArgs) override;
	virtual EMouseCursor::Type GetCursor(FViewport* InViewport, int32 X, int32 Y) override;
	virtual void ReceivedFocus(FViewport* InViewport) override;
	virtual void CapturedMouseMove(FViewport* InViewport, int32 X, int32 Y) override;
	virtual bool HideCursorDuringCapture() const override;
	void ReassertVisibleCursorIfNeeded();

private:
	void HandleApplicationActivationStateChanged(bool bIsActive);
	bool HandleEscapeOrBackKey(const FKey& Key);

	friend class FGameSystemEscapeInputProcessor;

	FDelegateHandle AppActivationDelegateHandle;
	TSharedPtr<IInputProcessor> EscapeInputProcessor;
};
