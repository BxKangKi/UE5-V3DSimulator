// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file TouchControlsWidget.h
 * Native multi-touch and pointer-friendly gameplay overlay with:
 * - Bottom-left analog movement stick
 * - Top-center Pause and Chat buttons
 * - Bottom-right LMB (hold to toggle Aim, tap while aiming to place & release Aim),
 *   Jump (double-tap to Fly), Crouch toggle, and Interact buttons
 * - Dynamic scale support (0.5x - 2.0x) and optional background-drag camera look.
 */

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "TouchControlsWidget.generated.h"

class APlayerCharacterController;
class UBorder;
class UCanvasPanel;
class UCanvasPanelSlot;
class UTextBlock;

UCLASS(Blueprintable, BlueprintType)
class V3DSIMULATOR_API UTouchControlsWidget : public UUserWidget
{
    GENERATED_BODY()

public:
    UTouchControlsWidget(const FObjectInitializer& ObjectInitializer);

    /** Releases active stick/jump/look pointers safely when hidden, paused, or entering UI mode. */
    void ResetTransientTouchInputs(bool bResetCrouchToggle = false);

    /** Scales the analog stick and all action buttons dynamically (0.5x - 2.0x). */
    void ApplyTouchScale(float NewScale);

protected:
    virtual TSharedRef<SWidget> RebuildWidget() override;
    virtual void NativeConstruct() override;
    virtual void NativeDestruct() override;
    virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;

    virtual FReply NativeOnTouchStarted(const FGeometry& InGeometry, const FPointerEvent& InGestureEvent) override;
    virtual FReply NativeOnTouchMoved(const FGeometry& InGeometry, const FPointerEvent& InGestureEvent) override;
    virtual FReply NativeOnTouchEnded(const FGeometry& InGeometry, const FPointerEvent& InGestureEvent) override;

    virtual FReply NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;
    virtual FReply NativeOnMouseMove(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;
    virtual FReply NativeOnMouseButtonUp(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;
    virtual void NativeOnMouseCaptureLost(const FCaptureLostEvent& CaptureLostEvent) override;

private:
    enum class ETouchControlZone : uint8
    {
        None,
        Stick,
        Jump,
        Crouch,
        Interact,
        LeftClick,
        Pause,
        Chat,
        CameraLook
    };

    void BuildTouchLayout();
    UBorder* CreateActionButton(
        UCanvasPanel* RootCanvas,
        const FName WidgetName,
        const FAnchors& Anchors,
        const FVector2D& Alignment,
        const FVector2D& Size,
        const FVector2D& Position,
        float CornerRadius,
        const FText& Label,
        TObjectPtr<UTextBlock>& OutLabel);
    void ApplyRoundedStyle(UBorder* Border, const FLinearColor& FillColor, const FLinearColor& OutlineColor, float CornerRadius, float OutlineWidth = 2.0f) const;
    ETouchControlZone HitTestScreenPosition(const FVector2D& ScreenPosition) const;
    bool HandlePointerDown(int32 PointerId, const FVector2D& ScreenPosition, bool& OutNeedsCapture);
    bool HandlePointerMove(int32 PointerId, const FVector2D& ScreenPosition);
    bool HandlePointerUp(int32 PointerId);
    bool HasActiveCapturedPointer() const;
    bool IsControlledCharacterFlying(const APlayerCharacterController* PC) const;
    void UpdateStickFromScreenPosition(const FVector2D& ScreenPosition);
    void UpdateStickKnobVisual();
    void RefreshButtonVisuals();
    APlayerCharacterController* ResolvePlayerController() const;

    UPROPERTY(Transient) TObjectPtr<UCanvasPanel> RootCanvasPanel;
    UPROPERTY(Transient) TObjectPtr<UBorder> StickBaseBorder;
    UPROPERTY(Transient) TObjectPtr<UBorder> StickKnobBorder;
    UPROPERTY(Transient) TObjectPtr<UCanvasPanelSlot> StickKnobSlot;

    UPROPERTY(Transient) TObjectPtr<UBorder> LeftClickBorder;
    UPROPERTY(Transient) TObjectPtr<UTextBlock> LeftClickLabel;

    UPROPERTY(Transient) TObjectPtr<UBorder> JumpBorder;
    UPROPERTY(Transient) TObjectPtr<UTextBlock> JumpLabel;

    UPROPERTY(Transient) TObjectPtr<UBorder> CrouchToggleBorder;
    UPROPERTY(Transient) TObjectPtr<UTextBlock> CrouchToggleLabel;

    UPROPERTY(Transient) TObjectPtr<UBorder> InteractBorder;
    UPROPERTY(Transient) TObjectPtr<UTextBlock> InteractLabel;

    UPROPERTY(Transient) TObjectPtr<UBorder> PauseBorder;
    UPROPERTY(Transient) TObjectPtr<UTextBlock> PauseLabel;

    UPROPERTY(Transient) TObjectPtr<UBorder> ChatBorder;
    UPROPERTY(Transient) TObjectPtr<UTextBlock> ChatLabel;

    int32 StickPointerId = INDEX_NONE;
    int32 JumpPointerId = INDEX_NONE;
    int32 LeftClickPointerId = INDEX_NONE;
    int32 LookPointerId = INDEX_NONE;
    int32 CrouchPointerId = INDEX_NONE;
    int32 InteractPointerId = INDEX_NONE;

    FVector2D StickAxis = FVector2D::ZeroVector;
    FVector2D LastLookScreenPos = FVector2D::ZeroVector;
    TWeakObjectPtr<APlayerCharacterController> CachedPC;
    TWeakObjectPtr<class UGameManagerSubSystem> CachedManager;
    float AppliedScale = 1.0f;
    float LeftClickHoldElapsed = 0.0f;
    bool bLeftClickHoldTriggeredAim = false;
    bool bLeftClickStartedWhileAiming = false;
    bool bHasSentNonZeroStick = false;
    bool bCrouchToggled = false;
    bool bTouchSprintActive = false;
    bool bLastAimActiveVisual = false;
    bool bLastFlyingVisual = false;
    bool bShouldReleaseCaptureOnDown = false;

    static constexpr float BaseStickDiameter = 192.0f;
    static constexpr float BaseStickKnobDiameter = 74.0f;
    static constexpr float BaseStickMaxRadius = 62.0f;
    static constexpr float StickDeadZone = 0.08f;
    static constexpr float TouchLookScale = 0.18f;
    static constexpr float LeftClickHoldAimThresholdSeconds = 0.35f;
};
