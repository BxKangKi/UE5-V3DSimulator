// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file TouchControlsWidget.h
 * Native multi-touch and pointer-friendly gameplay overlay with:
 * - Bottom-left analog movement stick
 * - Top-center Pause and Chat buttons
 * - Screen tap = LMB (fire / place / use); screen drag = camera look
 * - Bottom-right Jump/UP (large primary thumb slot; hold to jump continuously, double-tap to Fly),
 *   Aim/RMB toggle (upper thumb slot), Crouch/DOWN (toggle on ground; hold DOWN while flying/swimming),
 *   and Interact (USE) buttons
 * - Dynamic scale support (0.5x - 2.0x).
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

    virtual FReply NativeOnPreviewMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;
    virtual FReply NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;
    virtual FReply NativeOnMouseButtonDoubleClick(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;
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
        AimToggle,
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
    bool IsPointerIdActive(int32 PointerId) const;
    static int32 ResolveMousePathPointerId(const FPointerEvent& InMouseEvent);
    FReply BuildPointerDownReply(bool bNeedsCapture);
    bool IsControlledCharacterVerticalMovement(const APlayerCharacterController* PC) const;
    bool ShouldIgnoreSynthesizedMouseEvent(const FPointerEvent& InMouseEvent, int32 CandidatePointerId) const;
    void UpdateStickFromScreenPosition(const FVector2D& ScreenPosition);
    void UpdateStickKnobVisual();
    void ClearHotbarHoldState(const APlayerCharacterController* PC);
    void RefreshButtonVisuals(bool bForceRebuild = false);
    APlayerCharacterController* ResolvePlayerController() const;
    class UGameManagerSubSystem* ResolveGameManager(const APlayerCharacterController* PC);

    UPROPERTY(Transient) TObjectPtr<UCanvasPanel> RootCanvasPanel;
    UPROPERTY(Transient) TObjectPtr<UBorder> TouchBackdropBorder;
    UPROPERTY(Transient) TObjectPtr<UBorder> StickBaseBorder;
    UPROPERTY(Transient) TObjectPtr<UBorder> StickKnobBorder;
    UPROPERTY(Transient) TObjectPtr<UCanvasPanelSlot> StickKnobSlot;

    UPROPERTY(Transient) TObjectPtr<UBorder> AimToggleBorder;
    UPROPERTY(Transient) TObjectPtr<UTextBlock> AimToggleLabel;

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
    int32 LookPointerId = INDEX_NONE;
    int32 CrouchPointerId = INDEX_NONE;
    int32 HotbarPointerId = INDEX_NONE;
    int32 HotbarHoldSlotIndex = INDEX_NONE;

    FVector2D StickAxis = FVector2D::ZeroVector;
    FVector2D LastLookScreenPos = FVector2D::ZeroVector;
    mutable TWeakObjectPtr<APlayerCharacterController> CachedPC;
    TWeakObjectPtr<class UGameManagerSubSystem> CachedManager;
    double LastRealTouchEventTime = -10.0;
    double LookPressStartTime = -10.0;
    float LookTotalDragDistancePx = 0.0f;
    float AppliedScale = 1.0f;
    float HotbarHoldElapsed = 0.0f;
    float InteractHighlightRemaining = 0.0f;
    bool bHotbarHoldDropped = false;
    bool bHasSentNonZeroStick = false;
    bool bCrouchToggled = false;
    bool bTouchSprintActive = false;
    bool bLastAimActiveVisual = false;
    bool bLastVerticalMovementVisual = false;
    bool bLastJumpPressedVisual = false;
    bool bLastInteractPressedVisual = false;
    bool bLastDownPressedVisual = false;
    bool bLastCrouchToggledVisual = false;
    bool bHasInitializedVisualState = false;
    bool bShouldReleaseCaptureOnDown = false;

    static constexpr float BaseStickDiameter = 192.0f;
    static constexpr float BaseStickKnobDiameter = 74.0f;
    static constexpr float BaseStickMaxRadius = 62.0f;
    static constexpr float StickDeadZone = 0.08f;
    static constexpr float TouchLookScale = 0.18f;
    static constexpr float HotbarHoldDropThresholdSeconds = 0.50f;
    static constexpr float InteractHighlightDurationSeconds = 0.14f;
    static constexpr float ScreenTapMaxDragPx = 14.0f;
    static constexpr double ScreenTapMaxDurationSeconds = 0.45;
    static constexpr double SynthesizedMouseIgnoreWindowSeconds = 0.35;
};
