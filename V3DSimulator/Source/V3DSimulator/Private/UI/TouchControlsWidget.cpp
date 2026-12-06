// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file TouchControlsWidget.cpp
 * Implementation of the native multi-touch gameplay HUD overlay.
 */

#include "UI/TouchControlsWidget.h"

#include "Blueprint/WidgetTree.h"
#include "Character/PlayerCharacterController.h"
#include "Character/CharacterController.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/PlatformTime.h"
#include "UI/CreatorHUDWidget.h"
#include "Components/Border.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/TextBlock.h"
#include "Setting/GameSettings.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateBrush.h"
#include "System/GameManagerSubSystem.h"

namespace TouchControlsPalette
{
    const FLinearColor StickBaseFill(0.06f, 0.08f, 0.12f, 0.44f);
    const FLinearColor StickBaseOutline(0.75f, 0.84f, 0.96f, 0.48f);
    const FLinearColor StickKnobFill(0.88f, 0.93f, 1.00f, 0.78f);
    const FLinearColor StickKnobOutline(1.00f, 1.00f, 1.00f, 0.90f);

    const FLinearColor ActionIdleFill(0.07f, 0.10f, 0.15f, 0.56f);
    const FLinearColor ActionIdleOutline(0.72f, 0.82f, 0.95f, 0.55f);
    const FLinearColor ActionPressedFill(0.20f, 0.52f, 0.90f, 0.82f);
    const FLinearColor ActionPressedOutline(0.85f, 0.95f, 1.00f, 0.95f);

    const FLinearColor PrimaryIdleFill(0.10f, 0.34f, 0.62f, 0.68f);
    const FLinearColor PrimaryIdleOutline(0.50f, 0.80f, 1.00f, 0.80f);

    const FLinearColor ToggleActiveFill(0.14f, 0.62f, 0.46f, 0.82f);
    const FLinearColor ToggleActiveOutline(0.65f, 1.00f, 0.84f, 0.95f);

    const FLinearColor AimActiveFill(0.82f, 0.50f, 0.12f, 0.85f);
    const FLinearColor AimActiveOutline(1.00f, 0.86f, 0.55f, 0.96f);

    const FLinearColor TopBarFill(0.06f, 0.09f, 0.14f, 0.62f);
    const FLinearColor TopBarOutline(0.76f, 0.85f, 0.96f, 0.58f);

    const FLinearColor TextColor(0.95f, 0.97f, 1.00f, 0.96f);
}

UTouchControlsWidget::UTouchControlsWidget(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
    SetIsFocusable(false);
    SetVisibility(ESlateVisibility::Collapsed);
}

TSharedRef<SWidget> UTouchControlsWidget::RebuildWidget()
{
    if (WidgetTree && !IsValid(RootCanvasPanel))
    {
        BuildTouchLayout();
    }
    return Super::RebuildWidget();
}

void UTouchControlsWidget::NativeConstruct()
{
    Super::NativeConstruct();
    if (!IsValid(RootCanvasPanel))
    {
        BuildTouchLayout();
    }
    CachedPC = Cast<APlayerCharacterController>(GetOwningPlayer());
    CachedManager = UGameManagerSubSystem::FindGameManager(CachedPC.Get());
    if (const APlayerCharacterController* PC = ResolvePlayerController())
    {
        if (const UGameManagerSubSystem* Manager = ResolveGameManager(PC))
        {
            if (const UGameSettings* Settings = Manager->GetGameSettings())
            {
                ApplyTouchScale(Settings->GetClampedTouchButtonScale());
            }
        }
    }
    UpdateStickKnobVisual();
    RefreshButtonVisuals(true);
}

void UTouchControlsWidget::NativeDestruct()
{
    ResetTransientTouchInputs(true);
    Super::NativeDestruct();
}

void UTouchControlsWidget::BuildTouchLayout()
{
    if (!WidgetTree)
    {
        return;
    }

    RootCanvasPanel = WidgetTree->ConstructWidget<UCanvasPanel>(UCanvasPanel::StaticClass(), TEXT("TouchControlsRootCanvas"));
    if (!IsValid(RootCanvasPanel))
    {
        return;
    }
    RootCanvasPanel->SetVisibility(ESlateVisibility::Visible);
    WidgetTree->RootWidget = RootCanvasPanel;

    // 0. Full-viewport transparent hit-catcher so empty canvas space always registers in Slate's hit-test grid
    //    for camera drag and reliable top-bar / action-button routing across desktop and mobile platforms.
    TouchBackdropBorder = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("TouchBackdropHitCatcher"));
    if (IsValid(TouchBackdropBorder))
    {
        TouchBackdropBorder->SetVisibility(ESlateVisibility::Visible);
        TouchBackdropBorder->SetBrushColor(FLinearColor::Transparent);
        TouchBackdropBorder->SetPadding(FMargin(0.0f));
        if (UCanvasPanelSlot* BackdropSlot = RootCanvasPanel->AddChildToCanvas(TouchBackdropBorder))
        {
            BackdropSlot->SetAnchors(FAnchors(0.0f, 0.0f, 1.0f, 1.0f));
            BackdropSlot->SetOffsets(FMargin(0.0f));
            BackdropSlot->SetZOrder(-1);
        }
    }

    // 1. Bottom-Left: Virtual Analog Stick (Movement)
    StickBaseBorder = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("TouchStickBase"));
    if (IsValid(StickBaseBorder))
    {
        StickBaseBorder->SetVisibility(ESlateVisibility::Visible);
        StickBaseBorder->SetPadding(FMargin(0.0f));

        if (UCanvasPanelSlot* BaseSlot = RootCanvasPanel->AddChildToCanvas(StickBaseBorder))
        {
            BaseSlot->SetAnchors(FAnchors(0.0f, 1.0f, 0.0f, 1.0f));
            BaseSlot->SetAlignment(FVector2D(0.0f, 1.0f));
            BaseSlot->SetPosition(FVector2D(56.0f, -52.0f));
            BaseSlot->SetSize(FVector2D(BaseStickDiameter, BaseStickDiameter));
            BaseSlot->SetZOrder(2);
        }

        if (UCanvasPanel* StickInnerCanvas = WidgetTree->ConstructWidget<UCanvasPanel>(UCanvasPanel::StaticClass(), TEXT("TouchStickInnerCanvas")))
        {
            StickInnerCanvas->SetVisibility(ESlateVisibility::HitTestInvisible);
            StickBaseBorder->SetContent(StickInnerCanvas);

            StickKnobBorder = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("TouchStickKnob"));
            if (IsValid(StickKnobBorder))
            {
                StickKnobBorder->SetVisibility(ESlateVisibility::HitTestInvisible);
                StickKnobSlot = StickInnerCanvas->AddChildToCanvas(StickKnobBorder);
                if (IsValid(StickKnobSlot))
                {
                    StickKnobSlot->SetAnchors(FAnchors(0.5f, 0.5f, 0.5f, 0.5f));
                    StickKnobSlot->SetAlignment(FVector2D(0.5f, 0.5f));
                    StickKnobSlot->SetSize(FVector2D(BaseStickKnobDiameter, BaseStickKnobDiameter));
                    StickKnobSlot->SetPosition(FVector2D::ZeroVector);
                }
            }
        }
    }

    // 2. Top-Center: Pause & Chat pill buttons
    const FAnchors TopCenterAnchor(0.5f, 0.0f, 0.5f, 0.0f);
    PauseBorder = CreateActionButton(
        RootCanvasPanel,
        TEXT("TouchPauseButton"),
        TopCenterAnchor,
        FVector2D(1.0f, 0.0f),
        FVector2D(84.0f, 40.0f),
        FVector2D(-8.0f, 16.0f),
        14.0f,
        NSLOCTEXT("TouchHUD", "Pause", "PAUSE"),
        PauseLabel);

    ChatBorder = CreateActionButton(
        RootCanvasPanel,
        TEXT("TouchChatButton"),
        TopCenterAnchor,
        FVector2D(0.0f, 0.0f),
        FVector2D(84.0f, 40.0f),
        FVector2D(8.0f, 16.0f),
        14.0f,
        NSLOCTEXT("TouchHUD", "Chat", "CHAT"),
        ChatLabel);

    // 3. Bottom-Right Thumb Arc:
    //    - JUMP / UP (large primary thumb slot: press/hold continuous jump, double-tap to fly; hold UP while flying/swimming)
    //    - AIM / RMB toggle (upper thumb slot: tap toggles right-click aim ON/OFF)
    //    - INTERACT / USE (enter/exit vehicle & interact)
    //    - CROUCH / DOWN (toggle on ground; hold DOWN while flying or swimming)
    //    - Screen tap anywhere outside buttons/hotbar triggers LMB (fire / place / use)
    const FAnchors BottomRightAnchor(1.0f, 1.0f, 1.0f, 1.0f);
    const FVector2D BottomRightAlign(1.0f, 1.0f);

    JumpBorder = CreateActionButton(
        RootCanvasPanel,
        TEXT("TouchJumpButton"),
        BottomRightAnchor,
        BottomRightAlign,
        FVector2D(94.0f, 94.0f),
        FVector2D(-56.0f, -138.0f),
        47.0f,
        NSLOCTEXT("TouchHUD", "Jump", "JUMP"),
        JumpLabel);

    AimToggleBorder = CreateActionButton(
        RootCanvasPanel,
        TEXT("TouchAimToggleButton"),
        BottomRightAnchor,
        BottomRightAlign,
        FVector2D(82.0f, 82.0f),
        FVector2D(-62.0f, -256.0f),
        41.0f,
        NSLOCTEXT("TouchHUD", "AimOff", "AIM"),
        AimToggleLabel);

    InteractBorder = CreateActionButton(
        RootCanvasPanel,
        TEXT("TouchInteractButton"),
        BottomRightAnchor,
        BottomRightAlign,
        FVector2D(78.0f, 78.0f),
        FVector2D(-178.0f, -190.0f),
        39.0f,
        NSLOCTEXT("TouchHUD", "Interact", "USE"),
        InteractLabel);

    CrouchToggleBorder = CreateActionButton(
        RootCanvasPanel,
        TEXT("TouchCrouchToggleButton"),
        BottomRightAnchor,
        BottomRightAlign,
        FVector2D(78.0f, 78.0f),
        FVector2D(-180.0f, -64.0f),
        39.0f,
        NSLOCTEXT("TouchHUD", "CrouchOff", "CROUCH"),
        CrouchToggleLabel);

    ApplyTouchScale(AppliedScale);
}

void UTouchControlsWidget::ApplyTouchScale(const float NewScale)
{
    const float SafeScale = FMath::IsFinite(NewScale) ? FMath::Clamp(NewScale, 0.5f, 2.0f) : 1.0f;
    AppliedScale = SafeScale;

    const float StickSize = BaseStickDiameter * SafeScale;
    const float KnobSize = BaseStickKnobDiameter * SafeScale;
    const int32 FontSize = FMath::Clamp(FMath::RoundToInt(14.0f * SafeScale), 9, 28);
    const int32 TopFontSize = FMath::Clamp(FMath::RoundToInt(13.0f * SafeScale), 9, 24);
    const FSlateFontInfo ScaledFont = FCoreStyle::GetDefaultFontStyle("Bold", FontSize);
    const FSlateFontInfo ScaledTopFont = FCoreStyle::GetDefaultFontStyle("Bold", TopFontSize);

    if (IsValid(StickBaseBorder))
    {
        ApplyRoundedStyle(
            StickBaseBorder,
            TouchControlsPalette::StickBaseFill,
            TouchControlsPalette::StickBaseOutline,
            StickSize * 0.5f,
            2.5f);
        if (UCanvasPanelSlot* BaseSlot = Cast<UCanvasPanelSlot>(StickBaseBorder->Slot))
        {
            BaseSlot->SetPosition(FVector2D(56.0f, -52.0f));
            BaseSlot->SetSize(FVector2D(StickSize, StickSize));
        }
    }

    if (IsValid(StickKnobBorder))
    {
        ApplyRoundedStyle(
            StickKnobBorder,
            TouchControlsPalette::StickKnobFill,
            TouchControlsPalette::StickKnobOutline,
            KnobSize * 0.5f,
            0.0f);
    }
    if (IsValid(StickKnobSlot))
    {
        StickKnobSlot->SetSize(FVector2D(KnobSize, KnobSize));
    }

    auto ScaleSquareButton = [SafeScale, &ScaledFont](UBorder* Border, UTextBlock* Label, float BaseSize, const FVector2D& BaseOffset)
    {
        if (IsValid(Border))
        {
            if (UCanvasPanelSlot* SlotPtr = Cast<UCanvasPanelSlot>(Border->Slot))
            {
                const float ScaledSize = BaseSize * SafeScale;
                SlotPtr->SetSize(FVector2D(ScaledSize, ScaledSize));
                SlotPtr->SetPosition(FVector2D(BaseOffset.X * SafeScale, BaseOffset.Y * SafeScale));
            }
        }
        if (IsValid(Label))
        {
            Label->SetFont(ScaledFont);
        }
    };

    auto ScaleTopPill = [this, SafeScale, &ScaledTopFont](UBorder* Border, UTextBlock* Label, float BaseX)
    {
        if (IsValid(Border))
        {
            if (UCanvasPanelSlot* SlotPtr = Cast<UCanvasPanelSlot>(Border->Slot))
            {
                SlotPtr->SetSize(FVector2D(86.0f * SafeScale, 40.0f * SafeScale));
                SlotPtr->SetPosition(FVector2D(BaseX * SafeScale, 16.0f));
            }
            ApplyRoundedStyle(Border, TouchControlsPalette::TopBarFill, TouchControlsPalette::TopBarOutline, 14.0f * SafeScale, 0.0f);
        }
        if (IsValid(Label))
        {
            Label->SetFont(ScaledTopFont);
        }
    };

    ScaleTopPill(PauseBorder, PauseLabel, -8.0f);
    ScaleTopPill(ChatBorder, ChatLabel, 8.0f);

    ScaleSquareButton(JumpBorder, JumpLabel, 94.0f, FVector2D(-56.0f, -138.0f));
    ScaleSquareButton(AimToggleBorder, AimToggleLabel, 82.0f, FVector2D(-62.0f, -256.0f));
    ScaleSquareButton(InteractBorder, InteractLabel, 78.0f, FVector2D(-178.0f, -190.0f));
    ScaleSquareButton(CrouchToggleBorder, CrouchToggleLabel, 78.0f, FVector2D(-180.0f, -64.0f));

    UpdateStickKnobVisual();
    RefreshButtonVisuals(true);
}

UBorder* UTouchControlsWidget::CreateActionButton(
    UCanvasPanel* RootCanvas,
    const FName WidgetName,
    const FAnchors& Anchors,
    const FVector2D& Alignment,
    const FVector2D& Size,
    const FVector2D& Position,
    const float CornerRadius,
    const FText& Label,
    TObjectPtr<UTextBlock>& OutLabel)
{
    if (!WidgetTree || !IsValid(RootCanvas))
    {
        return nullptr;
    }

    UBorder* ButtonBorder = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), WidgetName);
    if (!IsValid(ButtonBorder))
    {
        return nullptr;
    }

    // Visible ensures each button reliably registers in Slate's hit-test grid while letting
    // unhandled pointer events bubble up to UTouchControlsWidget's handlers.
    ButtonBorder->SetVisibility(ESlateVisibility::Visible);
    ButtonBorder->SetHorizontalAlignment(HAlign_Center);
    ButtonBorder->SetVerticalAlignment(VAlign_Center);
    ButtonBorder->SetPadding(FMargin(4.0f));
    ApplyRoundedStyle(
        ButtonBorder,
        TouchControlsPalette::ActionIdleFill,
        TouchControlsPalette::ActionIdleOutline,
        CornerRadius,
        0.0f);

    if (UCanvasPanelSlot* SlotPtr = RootCanvas->AddChildToCanvas(ButtonBorder))
    {
        SlotPtr->SetAnchors(Anchors);
        SlotPtr->SetAlignment(Alignment);
        SlotPtr->SetPosition(Position);
        SlotPtr->SetSize(Size);
        SlotPtr->SetZOrder(2);
    }

    OutLabel = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass());
    if (IsValid(OutLabel))
    {
        OutLabel->SetVisibility(ESlateVisibility::HitTestInvisible);
        OutLabel->SetText(Label);
        OutLabel->SetJustification(ETextJustify::Center);
        OutLabel->SetColorAndOpacity(FSlateColor(TouchControlsPalette::TextColor));
        FSlateFontInfo FontInfo = FCoreStyle::GetDefaultFontStyle("Bold", 14);
        OutLabel->SetFont(FontInfo);
        ButtonBorder->SetContent(OutLabel);
    }

    return ButtonBorder;
}

void UTouchControlsWidget::ApplyRoundedStyle(
    UBorder* Border,
    const FLinearColor& FillColor,
    const FLinearColor& OutlineColor,
    const float CornerRadius,
    const float OutlineWidth) const
{
    if (!IsValid(Border))
    {
        return;
    }

    FSlateBrush Brush;
    Brush.DrawAs = ESlateBrushDrawType::RoundedBox;
    Brush.TintColor = FSlateColor(FillColor);
    Brush.OutlineSettings.CornerRadii = FVector4(CornerRadius, CornerRadius, CornerRadius, CornerRadius);
    Brush.OutlineSettings.RoundingType = ESlateBrushRoundingType::FixedRadius;
    Brush.OutlineSettings.Color = FSlateColor(OutlineColor);
    Brush.OutlineSettings.Width = OutlineWidth;
    Border->SetBrush(Brush);
}

APlayerCharacterController* UTouchControlsWidget::ResolvePlayerController() const
{
    if (APlayerCharacterController* PC = CachedPC.Get(); IsValid(PC))
    {
        return PC;
    }
    APlayerCharacterController* Found = Cast<APlayerCharacterController>(GetOwningPlayer());
    CachedPC = Found;
    return Found;
}

UGameManagerSubSystem* UTouchControlsWidget::ResolveGameManager(const APlayerCharacterController* PC)
{
    if (UGameManagerSubSystem* Manager = CachedManager.Get(); IsValid(Manager))
    {
        return Manager;
    }
    UGameManagerSubSystem* Found = IsValid(PC) ? UGameManagerSubSystem::FindGameManager(PC) : nullptr;
    CachedManager = Found;
    return Found;
}

bool UTouchControlsWidget::HasActiveCapturedPointer() const
{
    return StickPointerId != INDEX_NONE
        || JumpPointerId != INDEX_NONE
        || LookPointerId != INDEX_NONE
        || CrouchPointerId != INDEX_NONE
        || HotbarPointerId != INDEX_NONE;
}

bool UTouchControlsWidget::IsPointerIdActive(const int32 PointerId) const
{
    return PointerId != INDEX_NONE && (PointerId == StickPointerId
        || PointerId == JumpPointerId
        || PointerId == LookPointerId
        || PointerId == CrouchPointerId
        || PointerId == HotbarPointerId);
}

int32 UTouchControlsWidget::ResolveMousePathPointerId(const FPointerEvent& InMouseEvent)
{
    // Keep primary mouse / single-pointer remote touch (PointerIndex 0) on -2 so that even if a
    // remote desktop client toggles IsTouchEvent() between Down, Move, and Up, the pointer ID stays
    // consistent. Map secondary touch-flagged mouse pointers (PointerIndex > 0) to distinct negative IDs.
    if (InMouseEvent.IsTouchEvent() && InMouseEvent.GetPointerIndex() > 0)
    {
        return -100 - static_cast<int32>(InMouseEvent.GetPointerIndex());
    }
    return -2;
}

FReply UTouchControlsWidget::BuildPointerDownReply(const bool bNeedsCapture)
{
    if (bShouldReleaseCaptureOnDown)
    {
        return FReply::Handled().ReleaseMouseCapture();
    }
    return bNeedsCapture ? FReply::Handled().CaptureMouse(TakeWidget()) : FReply::Handled();
}

void UTouchControlsWidget::ClearHotbarHoldState(const APlayerCharacterController* PC)
{
    HotbarPointerId = INDEX_NONE;
    HotbarHoldSlotIndex = INDEX_NONE;
    HotbarHoldElapsed = 0.0f;
    bHotbarHoldDropped = false;
    if (IsValid(PC))
    {
        if (UCreatorHUDWidget* CreatorHUD = Cast<UCreatorHUDWidget>(PC->GetCreatorHUDWidget()); IsValid(CreatorHUD))
        {
            CreatorHUD->ClearAllToolbarHoldProgress();
        }
    }
}

bool UTouchControlsWidget::IsControlledCharacterVerticalMovement(const APlayerCharacterController* PC) const
{
    if (!IsValid(PC))
    {
        return false;
    }
    if (const ACharacterController* CharCtrl = Cast<ACharacterController>(PC->GetPawn()))
    {
        if (const UCharacterMovementComponent* MoveComp = CharCtrl->GetCharacterMovement())
        {
            return MoveComp->IsFlying() || MoveComp->IsSwimming();
        }
    }
    return false;
}

bool UTouchControlsWidget::ShouldIgnoreSynthesizedMouseEvent(const FPointerEvent& InMouseEvent, const int32 CandidatePointerId) const
{
    (void)InMouseEvent;
    // Never suppress mouse-path events for a pointer that is already active on the mouse path.
    if (IsPointerIdActive(CandidatePointerId))
    {
        return false;
    }
    // Only suppress OS-synthesized duplicate mouse events right after a genuine NativeOnTouch*
    // callback ran. Remote desktop / Windows touch injection can deliver touch solely via
    // MouseButtonDown with IsTouchEvent() == true without ever invoking NativeOnTouchStarted,
    // so IsTouchEvent() alone must NOT discard the event.
    const double Now = FPlatformTime::Seconds();
    return LastRealTouchEventTime > 0.0 && (Now - LastRealTouchEventTime) < SynthesizedMouseIgnoreWindowSeconds;
}

UTouchControlsWidget::ETouchControlZone UTouchControlsWidget::HitTestScreenPosition(const FVector2D& ScreenPosition) const
{
    auto IsInsideWidget = [&ScreenPosition](const UWidget* Widget, float ExtraPaddingPx = 0.0f) -> bool
    {
        if (!IsValid(Widget))
        {
            return false;
        }
        const FGeometry Geo = Widget->GetCachedGeometry();
        const FVector2D LocalSize(Geo.GetLocalSize());
        if (LocalSize.X <= 1.0f || LocalSize.Y <= 1.0f)
        {
            return false;
        }
        const FVector2D LocalPos(Geo.AbsoluteToLocal(FVector2f(ScreenPosition)));
        return LocalPos.X >= -ExtraPaddingPx
            && LocalPos.Y >= -ExtraPaddingPx
            && LocalPos.X <= LocalSize.X + ExtraPaddingPx
            && LocalPos.Y <= LocalSize.Y + ExtraPaddingPx;
    };

    if (IsInsideWidget(PauseBorder, 8.0f * AppliedScale))
    {
        return ETouchControlZone::Pause;
    }
    if (IsInsideWidget(ChatBorder, 8.0f * AppliedScale))
    {
        return ETouchControlZone::Chat;
    }
    if (IsInsideWidget(StickBaseBorder, 20.0f * AppliedScale))
    {
        return ETouchControlZone::Stick;
    }
    if (IsInsideWidget(JumpBorder, 8.0f * AppliedScale))
    {
        return ETouchControlZone::Jump;
    }
    if (IsInsideWidget(AimToggleBorder, 8.0f * AppliedScale))
    {
        return ETouchControlZone::AimToggle;
    }
    if (IsInsideWidget(InteractBorder, 10.0f * AppliedScale))
    {
        return ETouchControlZone::Interact;
    }
    if (IsInsideWidget(CrouchToggleBorder, 8.0f * AppliedScale))
    {
        return ETouchControlZone::Crouch;
    }
    return ETouchControlZone::CameraLook;
}

bool UTouchControlsWidget::HandlePointerDown(const int32 PointerId, const FVector2D& ScreenPosition, bool& OutNeedsCapture)
{
    OutNeedsCapture = false;
    bShouldReleaseCaptureOnDown = false;
    APlayerCharacterController* PC = ResolvePlayerController();
    if (!IsValid(PC))
    {
        return false;
    }

    const ETouchControlZone Zone = HitTestScreenPosition(ScreenPosition);

    // Always prioritize Pause and Chat immediately so no held button or stale capture can block them.
    if (Zone == ETouchControlZone::Pause)
    {
        ResetTransientTouchInputs(false);
        bShouldReleaseCaptureOnDown = true;
        if (FSlateApplication::IsInitialized())
        {
            FSlateApplication::Get().ReleaseAllPointerCapture();
        }
        PC->Input_PausePressed();
        return true;
    }
    if (Zone == ETouchControlZone::Chat)
    {
        ResetTransientTouchInputs(false);
        bShouldReleaseCaptureOnDown = true;
        if (FSlateApplication::IsInitialized())
        {
            FSlateApplication::Get().ReleaseAllPointerCapture();
        }
        PC->Input_ChatPressed();
        return true;
    }

    // Recover cleanly if a previous pointer release was missed before reusing the same PointerId.
    if (IsPointerIdActive(PointerId))
    {
        HandlePointerUp(PointerId);
    }

    // Forward taps & long-presses on CreatorHUD's Inventory & Hotbar buttons when not hitting a dedicated touch button.
    if (Zone == ETouchControlZone::CameraLook)
    {
        if (UCreatorHUDWidget* CreatorHUD = Cast<UCreatorHUDWidget>(PC->GetCreatorHUDWidget()); IsValid(CreatorHUD))
        {
            if (CreatorHUD->IsTouchInventoryButtonAtScreenPosition(ScreenPosition))
            {
                CreatorHUD->ToggleItemListFromUI();
                OutNeedsCapture = false;
                return true;
            }
            const int32 SlotIndex = CreatorHUD->HitTestToolbarSlotAtScreenPosition(ScreenPosition);
            if (SlotIndex != INDEX_NONE)
            {
                CreatorHUD->SelectToolbarSlotFromUI(SlotIndex);
                if (HotbarPointerId == INDEX_NONE && CreatorHUD->HasItemInToolbarSlot(SlotIndex))
                {
                    HotbarPointerId = PointerId;
                    HotbarHoldSlotIndex = SlotIndex;
                    HotbarHoldElapsed = 0.0f;
                    bHotbarHoldDropped = false;
                    CreatorHUD->SetToolbarSlotHoldProgress(SlotIndex, 0.0f);
                    OutNeedsCapture = true;
                }
                else
                {
                    OutNeedsCapture = false;
                }
                return true;
            }
        }
    }

    switch (Zone)
    {
    case ETouchControlZone::Stick:
        if (StickPointerId == INDEX_NONE)
        {
            StickPointerId = PointerId;
            UpdateStickFromScreenPosition(ScreenPosition);
            OutNeedsCapture = true;
            return true;
        }
        return false;

    case ETouchControlZone::Jump:
        if (JumpPointerId == INDEX_NONE)
        {
            JumpPointerId = PointerId;
            PC->Input_JumpStarted();
            RefreshButtonVisuals();
            OutNeedsCapture = true;
            return true;
        }
        return false;

    case ETouchControlZone::AimToggle:
        // One-shot RMB / Aim toggle: never hold pointer capture so UI or aim transitions cannot stall input.
        PC->Input_SecondaryToggle();
        RefreshButtonVisuals();
        OutNeedsCapture = false;
        return true;

    case ETouchControlZone::Interact:
        // One-shot tap action: never hold pointer capture so vehicle enter/exit or UI transitions
        // cannot leave capture stuck or swallow subsequent taps.
        InteractHighlightRemaining = InteractHighlightDurationSeconds;
        RefreshButtonVisuals();
        PC->Input_InteractPressed();
        OutNeedsCapture = false;
        return true;

    case ETouchControlZone::Crouch:
        if (IsControlledCharacterVerticalMovement(PC))
        {
            // While flying or swimming, Down is strictly hold-only (not a toggle).
            if (CrouchPointerId == INDEX_NONE)
            {
                CrouchPointerId = PointerId;
                PC->Input_CrouchStarted();
                RefreshButtonVisuals();
                OutNeedsCapture = true;
                return true;
            }
            return false;
        }
        // Grounded crouch remains a toggle.
        bCrouchToggled = !bCrouchToggled;
        if (bCrouchToggled)
        {
            PC->Input_CrouchStarted();
        }
        else
        {
            PC->Input_CrouchCompleted();
        }
        RefreshButtonVisuals();
        return true;

    case ETouchControlZone::CameraLook:
        if (LookPointerId == INDEX_NONE)
        {
            LookPointerId = PointerId;
            LastLookScreenPos = ScreenPosition;
            LookTotalDragDistancePx = 0.0f;
            LookPressStartTime = FPlatformTime::Seconds();
            OutNeedsCapture = true;
            return true;
        }
        return false;

    default:
        return false;
    }
}

bool UTouchControlsWidget::HandlePointerMove(const int32 PointerId, const FVector2D& ScreenPosition)
{
    if (PointerId == StickPointerId)
    {
        UpdateStickFromScreenPosition(ScreenPosition);
        return true;
    }

    if (PointerId == HotbarPointerId)
    {
        if (const APlayerCharacterController* PC = ResolvePlayerController(); IsValid(PC))
        {
            const UCreatorHUDWidget* CreatorHUD = Cast<UCreatorHUDWidget>(PC->GetCreatorHUDWidget());
            if (!IsValid(CreatorHUD) || CreatorHUD->HitTestToolbarSlotAtScreenPosition(ScreenPosition) != HotbarHoldSlotIndex)
            {
                ClearHotbarHoldState(PC);
            }
        }
        else
        {
            ClearHotbarHoldState(nullptr);
        }
        return true;
    }

    if (PointerId == LookPointerId)
    {
        const FVector2D Delta = ScreenPosition - LastLookScreenPos;
        LastLookScreenPos = ScreenPosition;
        if (FMath::IsFinite(Delta.X) && FMath::IsFinite(Delta.Y))
        {
            LookTotalDragDistancePx += Delta.Size();
            if (APlayerCharacterController* PC = ResolvePlayerController();
                IsValid(PC) && !PC->IsAutoFollowCameraEnabled())
            {
                PC->Input_Look(FVector2D(Delta.X * TouchLookScale, -Delta.Y * TouchLookScale));
            }
        }
        return true;
    }

    return false;
}

bool UTouchControlsWidget::HandlePointerUp(const int32 PointerId)
{
    bool bHandled = false;
    APlayerCharacterController* PC = ResolvePlayerController();

    if (PointerId == StickPointerId)
    {
        StickPointerId = INDEX_NONE;
        StickAxis = FVector2D::ZeroVector;
        UpdateStickKnobVisual();
        if (IsValid(PC))
        {
            if (bTouchSprintActive)
            {
                PC->Input_SprintCompleted();
            }
            if (bHasSentNonZeroStick)
            {
                PC->Input_Move(FVector2D::ZeroVector);
            }
        }
        bTouchSprintActive = false;
        bHasSentNonZeroStick = false;
        bHandled = true;
    }

    if (PointerId == JumpPointerId)
    {
        JumpPointerId = INDEX_NONE;
        if (IsValid(PC))
        {
            PC->Input_JumpCompleted();
        }
        RefreshButtonVisuals();
        bHandled = true;
    }



    if (PointerId == CrouchPointerId)
    {
        CrouchPointerId = INDEX_NONE;
        if (IsValid(PC))
        {
            PC->Input_CrouchCompleted();
        }
        RefreshButtonVisuals();
        bHandled = true;
    }

    if (PointerId == HotbarPointerId)
    {
        ClearHotbarHoldState(PC);
        bHandled = true;
    }

    if (PointerId == LookPointerId)
    {
        const double HeldSeconds = FPlatformTime::Seconds() - LookPressStartTime;
        const float MaxTapDrag = ScreenTapMaxDragPx * AppliedScale;
        const bool bWasScreenTap = LookTotalDragDistancePx <= MaxTapDrag
            && HeldSeconds >= 0.0 && HeldSeconds <= ScreenTapMaxDurationSeconds;
        LookPointerId = INDEX_NONE;
        LookTotalDragDistancePx = 0.0f;
        LookPressStartTime = -10.0;
        if (bWasScreenTap && IsValid(PC))
        {
            // Screen tap acts as Left-Click (fire / place / primary action).
            PC->Input_PrimaryPressed();
        }
        bHandled = true;
    }

    return bHandled;
}

void UTouchControlsWidget::UpdateStickFromScreenPosition(const FVector2D& ScreenPosition)
{
    if (!IsValid(StickBaseBorder))
    {
        return;
    }

    const FGeometry Geo = StickBaseBorder->GetCachedGeometry();
    const FVector2D LocalSize(Geo.GetLocalSize());
    if (LocalSize.X <= 1.0f || LocalSize.Y <= 1.0f)
    {
        return;
    }

    const FVector2D LocalPos(Geo.AbsoluteToLocal(FVector2f(ScreenPosition)));
    const FVector2D Center = LocalSize * 0.5f;
    const FVector2D Offset = LocalPos - Center;
    const float Radius = FMath::Max(1.0f, BaseStickMaxRadius * AppliedScale);
    const FVector2D ClampedOffset = Offset.GetClampedToMaxSize(Radius);

    FVector2D Normalized(ClampedOffset.X / Radius, -ClampedOffset.Y / Radius);
    const float Mag = Normalized.Size();
    if (Mag < StickDeadZone || !FMath::IsFinite(Mag))
    {
        StickAxis = FVector2D::ZeroVector;
    }
    else
    {
        const float RescaledMag = FMath::Clamp((Mag - StickDeadZone) / (1.0f - StickDeadZone), 0.0f, 1.0f);
        StickAxis = (Normalized / Mag) * RescaledMag;
    }

    UpdateStickKnobVisual();
}

void UTouchControlsWidget::UpdateStickKnobVisual()
{
    if (!IsValid(StickKnobSlot))
    {
        return;
    }
    const float MaxRadius = BaseStickMaxRadius * AppliedScale;
    const FVector2D VisualPos(StickAxis.X * MaxRadius, -StickAxis.Y * MaxRadius);
    StickKnobSlot->SetPosition(VisualPos);
}

void UTouchControlsWidget::RefreshButtonVisuals(const bool bForceRebuild)
{
    const APlayerCharacterController* PC = ResolvePlayerController();
    const UGameManagerSubSystem* Manager = ResolveGameManager(PC);
    const bool bAimActive = IsValid(Manager) && Manager->IsPlacementAimActive();

    const bool bVerticalNow = IsControlledCharacterVerticalMovement(PC);
    const bool bJumpPressed = JumpPointerId != INDEX_NONE;
    const bool bInteractPressed = InteractHighlightRemaining > 0.0f;
    const bool bDownPressed = CrouchPointerId != INDEX_NONE;

    const bool bInit = !bHasInitializedVisualState || bForceRebuild;

    if (bInit || bJumpPressed != bLastJumpPressedVisual || bVerticalNow != bLastVerticalMovementVisual)
    {
        if (IsValid(JumpBorder) && (bInit || bJumpPressed != bLastJumpPressedVisual))
        {
            ApplyRoundedStyle(
                JumpBorder,
                bJumpPressed ? TouchControlsPalette::ActionPressedFill : TouchControlsPalette::PrimaryIdleFill,
                bJumpPressed ? TouchControlsPalette::ActionPressedOutline : TouchControlsPalette::PrimaryIdleOutline,
                47.0f * AppliedScale,
                2.5f);
        }
        if (IsValid(JumpLabel) && (bInit || bVerticalNow != bLastVerticalMovementVisual))
        {
            JumpLabel->SetText(bVerticalNow
                ? NSLOCTEXT("TouchHUD", "FlyUp", "UP")
                : NSLOCTEXT("TouchHUD", "Jump", "JUMP"));
        }
    }

    if (bInit || bAimActive != bLastAimActiveVisual)
    {
        if (IsValid(AimToggleBorder))
        {
            const FLinearColor Fill = bAimActive
                ? TouchControlsPalette::AimActiveFill
                : TouchControlsPalette::ActionIdleFill;
            const FLinearColor Outline = bAimActive
                ? TouchControlsPalette::AimActiveOutline
                : TouchControlsPalette::ActionIdleOutline;
            ApplyRoundedStyle(AimToggleBorder, Fill, Outline, 41.0f * AppliedScale, bAimActive ? 2.5f : 0.0f);
        }
        if (IsValid(AimToggleLabel))
        {
            AimToggleLabel->SetText(bAimActive
                ? NSLOCTEXT("TouchHUD", "AimOn", "AIM\nON")
                : NSLOCTEXT("TouchHUD", "AimOff", "AIM"));
        }
    }

    if (bInit || bInteractPressed != bLastInteractPressedVisual)
    {
        if (IsValid(InteractBorder))
        {
            ApplyRoundedStyle(
                InteractBorder,
                bInteractPressed ? TouchControlsPalette::ActionPressedFill : TouchControlsPalette::ActionIdleFill,
                bInteractPressed ? TouchControlsPalette::ActionPressedOutline : TouchControlsPalette::ActionIdleOutline,
                39.0f * AppliedScale,
                bInteractPressed ? 2.5f : 0.0f);
        }
    }

    if (bInit || bVerticalNow != bLastVerticalMovementVisual
        || bDownPressed != bLastDownPressedVisual || bCrouchToggled != bLastCrouchToggledVisual)
    {
        if (IsValid(CrouchToggleBorder))
        {
            const FLinearColor CrouchFill = bVerticalNow
                ? (bDownPressed ? TouchControlsPalette::ActionPressedFill : TouchControlsPalette::ActionIdleFill)
                : (bCrouchToggled ? TouchControlsPalette::ToggleActiveFill : TouchControlsPalette::ActionIdleFill);
            const FLinearColor CrouchOutline = bVerticalNow
                ? (bDownPressed ? TouchControlsPalette::ActionPressedOutline : TouchControlsPalette::ActionIdleOutline)
                : (bCrouchToggled ? TouchControlsPalette::ToggleActiveOutline : TouchControlsPalette::ActionIdleOutline);
            ApplyRoundedStyle(
                CrouchToggleBorder,
                CrouchFill,
                CrouchOutline,
                39.0f * AppliedScale,
                (bVerticalNow ? bDownPressed : bCrouchToggled) ? 2.5f : 0.0f);
        }
        if (IsValid(CrouchToggleLabel))
        {
            if (bVerticalNow)
            {
                CrouchToggleLabel->SetText(NSLOCTEXT("TouchHUD", "FlyDown", "DOWN"));
            }
            else
            {
                CrouchToggleLabel->SetText(bCrouchToggled
                    ? NSLOCTEXT("TouchHUD", "CrouchOn", "CROUCH\nON")
                    : NSLOCTEXT("TouchHUD", "CrouchOff", "CROUCH"));
            }
        }
    }

    bLastAimActiveVisual = bAimActive;
    bLastVerticalMovementVisual = bVerticalNow;
    bLastJumpPressedVisual = bJumpPressed;
    bLastInteractPressedVisual = bInteractPressed;
    bLastDownPressedVisual = bDownPressed;
    bLastCrouchToggledVisual = bCrouchToggled;
    bHasInitializedVisualState = true;
}

void UTouchControlsWidget::ResetTransientTouchInputs(const bool bResetCrouchToggle)
{
    APlayerCharacterController* PC = ResolvePlayerController();
    if (StickPointerId != INDEX_NONE || bHasSentNonZeroStick)
    {
        StickPointerId = INDEX_NONE;
        StickAxis = FVector2D::ZeroVector;
        UpdateStickKnobVisual();
        if (IsValid(PC))
        {
            if (bTouchSprintActive)
            {
                PC->Input_SprintCompleted();
            }
            PC->Input_Move(FVector2D::ZeroVector);
        }
        bTouchSprintActive = false;
        bHasSentNonZeroStick = false;
    }

    if (JumpPointerId != INDEX_NONE)
    {
        JumpPointerId = INDEX_NONE;
        if (IsValid(PC))
        {
            PC->Input_JumpCompleted();
        }
    }

    if (CrouchPointerId != INDEX_NONE)
    {
        CrouchPointerId = INDEX_NONE;
        if (IsValid(PC))
        {
            PC->Input_CrouchCompleted();
        }
    }
    InteractHighlightRemaining = 0.0f;
    LookPointerId = INDEX_NONE;
    LookTotalDragDistancePx = 0.0f;
    LookPressStartTime = -10.0;
    ClearHotbarHoldState(PC);

    if (bResetCrouchToggle && bCrouchToggled)
    {
        bCrouchToggled = false;
        if (IsValid(PC))
        {
            PC->Input_CrouchCompleted();
        }
    }

    RefreshButtonVisuals();
}

void UTouchControlsWidget::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
    Super::NativeTick(MyGeometry, InDeltaTime);

    if (GetVisibility() == ESlateVisibility::Collapsed || GetVisibility() == ESlateVisibility::Hidden)
    {
        return;
    }

    const float SafeDelta = (FMath::IsFinite(InDeltaTime) && InDeltaTime > 0.0f) ? InDeltaTime : 0.0f;
    bool bNeedsVisualRefresh = false;

    if (InteractHighlightRemaining > 0.0f && SafeDelta > 0.0f)
    {
        InteractHighlightRemaining = FMath::Max(0.0f, InteractHighlightRemaining - SafeDelta);
        if (InteractHighlightRemaining <= 0.0f)
        {
            bNeedsVisualRefresh = true;
        }
    }

    if (APlayerCharacterController* PC = ResolvePlayerController(); IsValid(PC))
    {
        if (StickPointerId != INDEX_NONE)
        {
            PC->Input_Move(StickAxis);
            bHasSentNonZeroStick = true;

            // Automatically sprint when the virtual analog stick is pushed near maximum deflection in ANY direction (360 deg).
            const float StickMag = StickAxis.Size();
            const bool bShouldSprint = bTouchSprintActive
                ? (StickMag >= 0.78f)
                : (StickMag >= 0.88f);
            if (bShouldSprint != bTouchSprintActive)
            {
                bTouchSprintActive = bShouldSprint;
                if (bTouchSprintActive)
                {
                    PC->Input_SprintStarted();
                }
                else
                {
                    PC->Input_SprintCompleted();
                }
            }
        }

        // Keep Jump held continuously (re-jumping on landing & ascending while flying/swimming),
        // matching keyboard Spacebar hold behavior even across transient state resets.
        if (JumpPointerId != INDEX_NONE)
        {
            if (ACharacterController* CharCtrl = Cast<ACharacterController>(PC->GetPawn()); IsValid(CharCtrl))
            {
                CharCtrl->MaintainJumpHold();
            }
        }

        // Hold a populated Hotbar slot (>= 0.50s) to drop its item, showing live fill progress on the slot.
        if (HotbarPointerId != INDEX_NONE && HotbarHoldSlotIndex != INDEX_NONE && !bHotbarHoldDropped && SafeDelta > 0.0f)
        {
            UCreatorHUDWidget* CreatorHUD = Cast<UCreatorHUDWidget>(PC->GetCreatorHUDWidget());
            if (!IsValid(CreatorHUD) || !CreatorHUD->HasItemInToolbarSlot(HotbarHoldSlotIndex))
            {
                ClearHotbarHoldState(PC);
            }
            else
            {
                HotbarHoldElapsed += SafeDelta;
                const float Progress = FMath::Clamp(HotbarHoldElapsed / HotbarHoldDropThresholdSeconds, 0.0f, 1.0f);
                CreatorHUD->SetToolbarSlotHoldProgress(HotbarHoldSlotIndex, Progress);
                if (HotbarHoldElapsed >= HotbarHoldDropThresholdSeconds)
                {
                    bHotbarHoldDropped = true;
                    CreatorHUD->DropToolbarSlotFromUI(HotbarHoldSlotIndex);
                }
            }
        }

        if (UGameManagerSubSystem* Manager = ResolveGameManager(PC); IsValid(Manager))
        {
            if (const UGameSettings* Settings = Manager->GetGameSettings())
            {
                const float DesiredScale = Settings->GetClampedTouchButtonScale();
                if (!FMath::IsNearlyEqual(DesiredScale, AppliedScale, 0.005f))
                {
                    ApplyTouchScale(DesiredScale);
                    bNeedsVisualRefresh = false;
                }
            }

            const bool bAimNow = Manager->IsPlacementAimActive();
            const bool bVerticalNow = IsControlledCharacterVerticalMovement(PC);
            if (bVerticalNow != bLastVerticalMovementVisual)
            {
                if (bVerticalNow && bCrouchToggled)
                {
                    bCrouchToggled = false;
                    PC->Input_CrouchCompleted();
                }
                else if (!bVerticalNow && CrouchPointerId != INDEX_NONE)
                {
                    CrouchPointerId = INDEX_NONE;
                    PC->Input_CrouchCompleted();
                }
                bNeedsVisualRefresh = true;
            }
            if (bAimNow != bLastAimActiveVisual)
            {
                bNeedsVisualRefresh = true;
            }
        }
    }

    if (bNeedsVisualRefresh)
    {
        RefreshButtonVisuals();
    }
}

FReply UTouchControlsWidget::NativeOnTouchStarted(const FGeometry& InGeometry, const FPointerEvent& InGestureEvent)
{
    LastRealTouchEventTime = FPlatformTime::Seconds();
    const int32 PointerId = static_cast<int32>(InGestureEvent.GetPointerIndex());
    bool bNeedsCapture = false;
    if (HandlePointerDown(PointerId, InGestureEvent.GetScreenSpacePosition(), bNeedsCapture))
    {
        // Capture this touch pointer in Slate when continuous tracking (stick/look/jump/crouch/hotbar hold)
        // is required so NativeOnTouchMoved and NativeOnTouchEnded stay routed reliably across native and remote touch.
        return BuildPointerDownReply(bNeedsCapture);
    }
    return FReply::Unhandled();
}

FReply UTouchControlsWidget::NativeOnTouchMoved(const FGeometry& InGeometry, const FPointerEvent& InGestureEvent)
{
    LastRealTouchEventTime = FPlatformTime::Seconds();
    const int32 PointerId = static_cast<int32>(InGestureEvent.GetPointerIndex());
    if (HandlePointerMove(PointerId, InGestureEvent.GetScreenSpacePosition()))
    {
        return FReply::Handled();
    }
    return FReply::Unhandled();
}

FReply UTouchControlsWidget::NativeOnTouchEnded(const FGeometry& InGeometry, const FPointerEvent& InGestureEvent)
{
    LastRealTouchEventTime = FPlatformTime::Seconds();
    const int32 PointerId = static_cast<int32>(InGestureEvent.GetPointerIndex());
    const bool bWasTracked = HandlePointerUp(PointerId);
    // In Slate, ReleaseMouseCapture() on a touch event releases capture only for this PointerIndex.
    return bWasTracked ? FReply::Handled().ReleaseMouseCapture() : FReply::Handled();
}

FReply UTouchControlsWidget::NativeOnPreviewMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
    if (InMouseEvent.GetEffectingButton() != EKeys::LeftMouseButton && !InMouseEvent.IsTouchEvent())
    {
        return FReply::Unhandled();
    }
    const int32 PointerId = ResolveMousePathPointerId(InMouseEvent);
    if (ShouldIgnoreSynthesizedMouseEvent(InMouseEvent, PointerId))
    {
        return FReply::Handled();
    }

    // Intercept top-bar Pause/Chat and one-shot Interact during preview so child borders or stale
    // focus states can never swallow clicks or remote touches on PAUSE or USE.
    const ETouchControlZone Zone = HitTestScreenPosition(InMouseEvent.GetScreenSpacePosition());
    if (Zone == ETouchControlZone::Pause || Zone == ETouchControlZone::Chat
        || Zone == ETouchControlZone::Interact || Zone == ETouchControlZone::AimToggle)
    {
        bool bNeedsCapture = false;
        if (HandlePointerDown(PointerId, InMouseEvent.GetScreenSpacePosition(), bNeedsCapture))
        {
            return BuildPointerDownReply(bNeedsCapture);
        }
    }
    return FReply::Unhandled();
}

FReply UTouchControlsWidget::NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
    if (InMouseEvent.GetEffectingButton() != EKeys::LeftMouseButton && !InMouseEvent.IsTouchEvent())
    {
        return FReply::Unhandled();
    }
    const int32 PointerId = ResolveMousePathPointerId(InMouseEvent);
    if (ShouldIgnoreSynthesizedMouseEvent(InMouseEvent, PointerId))
    {
        return FReply::Handled();
    }
    bool bNeedsCapture = false;
    if (HandlePointerDown(PointerId, InMouseEvent.GetScreenSpacePosition(), bNeedsCapture))
    {
        return BuildPointerDownReply(bNeedsCapture);
    }
    return FReply::Unhandled();
}

FReply UTouchControlsWidget::NativeOnMouseButtonDoubleClick(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
    // Treat rapid double-clicks identically to fresh presses so consecutive Jump/LMB/Hotbar taps
    // and double-tap-to-fly are never swallowed by Slate's double-click routing.
    return NativeOnMouseButtonDown(InGeometry, InMouseEvent);
}

FReply UTouchControlsWidget::NativeOnMouseMove(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
    const int32 PointerId = ResolveMousePathPointerId(InMouseEvent);
    if (ShouldIgnoreSynthesizedMouseEvent(InMouseEvent, PointerId))
    {
        return FReply::Handled();
    }
    if (HandlePointerMove(PointerId, InMouseEvent.GetScreenSpacePosition()))
    {
        return FReply::Handled();
    }
    return FReply::Unhandled();
}

FReply UTouchControlsWidget::NativeOnMouseButtonUp(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
    if (InMouseEvent.GetEffectingButton() != EKeys::LeftMouseButton && !InMouseEvent.IsTouchEvent())
    {
        return FReply::Unhandled();
    }
    const int32 PointerId = ResolveMousePathPointerId(InMouseEvent);
    if (ShouldIgnoreSynthesizedMouseEvent(InMouseEvent, PointerId))
    {
        return FReply::Handled();
    }
    HandlePointerUp(PointerId);
    if (InMouseEvent.IsTouchEvent() || !HasActiveCapturedPointer())
    {
        return FReply::Handled().ReleaseMouseCapture();
    }
    return FReply::Handled();
}

void UTouchControlsWidget::NativeOnMouseCaptureLost(const FCaptureLostEvent& CaptureLostEvent)
{
    Super::NativeOnMouseCaptureLost(CaptureLostEvent);
    // Release ONLY the specific pointer that lost capture so simultaneous multi-touch fingers
    // (e.g. left stick + right camera look + jump) are never wiped when another finger lifts.
    const int32 LostPointerIndex = static_cast<int32>(CaptureLostEvent.PointerIndex);
    bool bReleasedAny = HandlePointerUp(LostPointerIndex);
    if (!bReleasedAny)
    {
        const int32 MousePathId = (LostPointerIndex > 0) ? (-100 - LostPointerIndex) : -2;
        bReleasedAny = HandlePointerUp(MousePathId);
    }
    if (!bReleasedAny && !HasActiveCapturedPointer())
    {
        RefreshButtonVisuals();
    }
}
