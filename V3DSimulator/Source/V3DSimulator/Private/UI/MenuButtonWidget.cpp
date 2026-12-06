// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#include "UI/MenuButtonWidget.h"
#include "UI/NativeWidgetTreeNames.h"
#include "UI/HUDStyle.h"
#include "UI/WidgetStyleSafety.h"

#include "Components/Border.h"
#include "Components/Button.h"
#include "Components/ButtonSlot.h"
#include "Components/ScaleBox.h"
#include "Components/ScaleBoxSlot.h"
#include "Components/TextBlock.h"
#include "Blueprint/WidgetTree.h"
#include "Blueprint/DragDropOperation.h"
#include "Blueprint/WidgetBlueprintLibrary.h"
#include "Components/Image.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"
#include "Components/SizeBox.h"
#include "Engine/Texture2D.h"

UMenuButtonWidget::UMenuButtonWidget(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
}

TSharedRef<SWidget> UMenuButtonWidget::RebuildWidget()
{
    const bool bBuildNativeTree = bUseNativeLayout && IsValid(WidgetTree)
        && (!IsValid(NativeScaleRoot) || WidgetTree->RootWidget != NativeScaleRoot);
    if (bBuildNativeTree)
    {
        WidgetTree = NewObject<UWidgetTree>(this, NAME_None, RF_Transient);
        NativeScaleRoot = WidgetTree->ConstructWidget<UScaleBox>();
        // The enclosing HUD scales for resolution; this root must not distort its fonts.
        NativeScaleRoot->SetStretch(EStretch::None);
        WidgetTree->RootWidget = NativeScaleRoot;
        NativeRoot = WidgetTree->ConstructWidget<USizeBox>();
        UScaleBoxSlot* ScaleSlot = CastChecked<UScaleBoxSlot>(NativeScaleRoot->AddChild(NativeRoot));
        ScaleSlot->SetHorizontalAlignment(HAlign_Fill);
        ScaleSlot->SetVerticalAlignment(VAlign_Fill);
        NativeButton = WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(),
            TEXT("Button"));
        NativeRoot->SetContent(NativeButton);
        NativeContentOverlay = WidgetTree->ConstructWidget<UOverlay>(UOverlay::StaticClass(),
            TEXT("ContentOverlay"));
        NativeButton->SetContent(NativeContentOverlay);

        NativeIcon = WidgetTree->ConstructWidget<UImage>(UImage::StaticClass(),
            TEXT("Icon"));
        NativeIcon->SetVisibility(ESlateVisibility::Collapsed);
        if (UOverlaySlot* IconSlot = NativeContentOverlay->AddChildToOverlay(NativeIcon))
        {
            IconSlot->SetHorizontalAlignment(HAlign_Fill);
            IconSlot->SetVerticalAlignment(VAlign_Fill);
        }

        NativeLabel = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(),
            TEXT("Label"));
        NativeLabel->SetJustification(ETextJustify::Center);
        NativeLabel->SetVisibility(ESlateVisibility::HitTestInvisible);
        if (UOverlaySlot* LabelSlot = NativeContentOverlay->AddChildToOverlay(NativeLabel))
        {
            LabelSlot->SetHorizontalAlignment(HAlign_Fill);
            LabelSlot->SetVerticalAlignment(VAlign_Center);
        }

        NativeHoldProgressTrack = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(),
            TEXT("HoldProgressTrack"));
        NativeHoldProgressTrack->SetVisibility(ESlateVisibility::Collapsed);
        NativeHoldProgressTrack->SetPadding(FMargin(0.0f));
        NativeHoldProgressTrack->SetBrushColor(FLinearColor(0.04f, 0.06f, 0.10f, 0.82f));
        if (UOverlaySlot* TrackSlot = NativeContentOverlay->AddChildToOverlay(NativeHoldProgressTrack))
        {
            TrackSlot->SetHorizontalAlignment(HAlign_Fill);
            TrackSlot->SetVerticalAlignment(VAlign_Bottom);
            TrackSlot->SetPadding(FMargin(2.0f, 0.0f, 2.0f, 2.0f));
        }

        USizeBox* ProgressHeightBox = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(),
            TEXT("HoldProgressHeight"));
        ProgressHeightBox->SetHeightOverride(5.0f);
        ProgressHeightBox->SetVisibility(ESlateVisibility::HitTestInvisible);
        NativeHoldProgressTrack->SetContent(ProgressHeightBox);

        NativeHoldProgressFill = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(),
            TEXT("HoldProgressFill"));
        NativeHoldProgressFill->SetVisibility(ESlateVisibility::HitTestInvisible);
        NativeHoldProgressFill->SetPadding(FMargin(0.0f));
        NativeHoldProgressFill->SetBrushColor(FLinearColor(0.98f, 0.56f, 0.16f, 0.96f));
        NativeHoldProgressFill->SetRenderTransformPivot(FVector2D(0.0f, 0.5f));
        NativeHoldProgressFill->SetRenderScale(FVector2D(0.0f, 1.0f));
        ProgressHeightBox->SetContent(NativeHoldProgressFill);
        DisplayedHoldProgress = 0.0f;
    }
    BindNativeControls();
    ApplyNativeStyle();
    if (bBuildNativeTree)
    {
        V3DNativeWidgetTree::StabilizeNames(WidgetTree);
        V3DNativeWidgetTree::BindBlueprintWidgets(this);
    }
    return Super::RebuildWidget();
}

void UMenuButtonWidget::SynchronizeProperties()
{
    Super::SynchronizeProperties();
    BindNativeControls();
    ApplyNativeStyle();
}

void UMenuButtonWidget::NativePreConstruct()
{
    Super::NativePreConstruct();
    BindNativeControls();
    ApplyNativeStyle();
}

void UMenuButtonWidget::NativeConstruct()
{
    Super::NativeConstruct();
    BindNativeControls();
    ApplyNativeStyle();
    // Blueprint Construct may assign custom controls. Only discover an unambiguous fallback.
    if (!IsValid(WidgetTree)) return;
    TArray<UWidget*> Widgets;
    WidgetTree->GetAllWidgets(Widgets);
    UButton* OnlyButton = nullptr;
    UTextBlock* OnlyLabel = nullptr;
    int32 ButtonCount = 0;
    int32 LabelCount = 0;
    for (UWidget* Widget : Widgets)
    {
        if (UButton* Button = Cast<UButton>(Widget)) { OnlyButton = Button; ++ButtonCount; }
        if (UTextBlock* Label = Cast<UTextBlock>(Widget)) { OnlyLabel = Label; ++LabelCount; }
    }
    if (!AssignedButton.IsValid() && ButtonCount == 1) SetButton(OnlyButton);
    if (!AssignedLabel.IsValid() && LabelCount == 1) SetLabelTextBlock(OnlyLabel);
}

void UMenuButtonWidget::NativeDestruct()
{
    if (UButton* Button = AssignedButton.Get())
    {
        Button->OnClicked.RemoveDynamic(this, &UMenuButtonWidget::HandleNativeButtonClicked);
        Button->OnPressed.RemoveDynamic(this, &UMenuButtonWidget::HandleNativeButtonPressed);
        Button->OnReleased.RemoveDynamic(this, &UMenuButtonWidget::HandleNativeButtonReleased);
    }
    bPressHolding = false;
    bLongPressFired = false;
    PressHoldElapsed = 0.0f;
    SetHoldProgress(0.0f);

    AssignedButton.Reset();
    AssignedLabel.Reset();
    Super::NativeDestruct();
}

void UMenuButtonWidget::SetButton(UButton* InButton)
{
    if (bUseNativeLayout && IsValid(NativeRoot) && InButton && InButton != NativeButton) return;
    if (AssignedButton.Get() == InButton) return;
    if (UButton* ExistingButton = AssignedButton.Get())
    {
        ExistingButton->OnClicked.RemoveDynamic(this, &UMenuButtonWidget::HandleNativeButtonClicked);
        ExistingButton->OnPressed.RemoveDynamic(this, &UMenuButtonWidget::HandleNativeButtonPressed);
        ExistingButton->OnReleased.RemoveDynamic(this, &UMenuButtonWidget::HandleNativeButtonReleased);
    }

    AssignedButton = InButton;
    if (IsValid(InButton))
    {
        InButton->OnClicked.RemoveDynamic(this, &UMenuButtonWidget::HandleNativeButtonClicked);
        InButton->OnClicked.AddDynamic(this, &UMenuButtonWidget::HandleNativeButtonClicked);
        InButton->OnPressed.RemoveDynamic(this, &UMenuButtonWidget::HandleNativeButtonPressed);
        InButton->OnPressed.AddDynamic(this, &UMenuButtonWidget::HandleNativeButtonPressed);
        InButton->OnReleased.RemoveDynamic(this, &UMenuButtonWidget::HandleNativeButtonReleased);
        InButton->OnReleased.AddDynamic(this, &UMenuButtonWidget::HandleNativeButtonReleased);
    }
}

void UMenuButtonWidget::SetLabelTextBlock(UTextBlock* InTextBlock)
{
    if (bUseNativeLayout && IsValid(NativeRoot) && InTextBlock && InTextBlock != NativeLabel) return;
    AssignedLabel = InTextBlock;
    if (IsValid(InTextBlock))
    {
        InTextBlock->SetText(DisplayLabel.IsEmpty() ? PreviewLabel : FText::FromString(DisplayLabel));
    }
}

void UMenuButtonWidget::ConfigureButton(const FString& InButtonKey, const FString& InDisplayLabel)
{
    ButtonKey = InButtonKey.TrimStartAndEnd();
    DisplayLabel = InDisplayLabel.TrimStartAndEnd();
    if (DisplayLabel.IsEmpty())
    {
        DisplayLabel = ButtonKey;
    }

    if (UTextBlock* Label = AssignedLabel.Get())
    {
        Label->SetText(FText::FromString(DisplayLabel));
    }

#if WITH_EDITOR
    if (!IsDesignTime()) BP_OnButtonConfigured(ButtonKey, DisplayLabel);
#else
    BP_OnButtonConfigured(ButtonKey, DisplayLabel);
#endif
    BindNativeControls();
    ApplyNativeStyle();
}

void UMenuButtonWidget::SetIconTexture(UTexture2D* InIconTexture, const bool bOverlayLabel)
{
    if (IconTexture.Get() == InIconTexture && bOverlayLabelOnIcon == bOverlayLabel)
    {
        return;
    }
    IconTexture = InIconTexture;
    bOverlayLabelOnIcon = bOverlayLabel;
    ApplyNativeStyle();
}

void UMenuButtonWidget::TriggerClick()
{
#if WITH_EDITOR
    if (!IsDesignTime() && GetIsEnabled() && !ButtonKey.IsEmpty())
#else
    if (GetIsEnabled() && !ButtonKey.IsEmpty())
#endif
    {
        OnButtonClicked.Broadcast(ButtonKey);
    }
}

void UMenuButtonWidget::SetInstantTouchClickMode(const bool bInstant)
{
    bInstantTouchClickMode = bInstant;
    UButton* Button = IsValid(NativeButton) ? NativeButton.Get() : AssignedButton.Get();
    if (IsValid(Button))
    {
        const bool bUseDownClick = bInstant && !bLongPressEnabled;
        Button->SetClickMethod(bUseDownClick ? EButtonClickMethod::MouseDown : EButtonClickMethod::DownAndUp);
        Button->SetTouchMethod(bUseDownClick ? EButtonTouchMethod::Down : EButtonTouchMethod::DownAndUp);
        SetIsFocusable(!bInstant);
    }
}

void UMenuButtonWidget::SetLongPressEnabled(const bool bEnable, const float InThresholdSeconds)
{
    bLongPressEnabled = bEnable;
    LongPressThresholdSeconds = FMath::Clamp(InThresholdSeconds, 0.20f, 2.0f);
    if (!bEnable)
    {
        bPressHolding = false;
        bLongPressFired = false;
        PressHoldElapsed = 0.0f;
        SetHoldProgress(0.0f);
    }
    SetInstantTouchClickMode(bInstantTouchClickMode);
}

void UMenuButtonWidget::SetHoldProgress(const float Progress01)
{
    const float Clamped = FMath::IsFinite(Progress01) ? FMath::Clamp(Progress01, 0.0f, 1.0f) : 0.0f;
    if (FMath::IsNearlyEqual(Clamped, DisplayedHoldProgress, 0.002f))
    {
        return;
    }
    DisplayedHoldProgress = Clamped;

    if (!IsValid(NativeHoldProgressTrack) || !IsValid(NativeHoldProgressFill))
    {
        return;
    }

    if (Clamped <= KINDA_SMALL_NUMBER)
    {
        if (NativeHoldProgressTrack->GetVisibility() != ESlateVisibility::Collapsed)
        {
            NativeHoldProgressTrack->SetVisibility(ESlateVisibility::Collapsed);
        }
        NativeHoldProgressFill->SetRenderScale(FVector2D(0.0f, 1.0f));
        return;
    }

    if (NativeHoldProgressTrack->GetVisibility() != ESlateVisibility::HitTestInvisible)
    {
        NativeHoldProgressTrack->SetVisibility(ESlateVisibility::HitTestInvisible);
    }
    NativeHoldProgressFill->SetRenderScale(FVector2D(Clamped, 1.0f));
    const FLinearColor FillColor = FMath::Lerp(
        FLinearColor(0.98f, 0.68f, 0.16f, 0.96f),
        FLinearColor(0.95f, 0.24f, 0.18f, 0.98f),
        Clamped);
    NativeHoldProgressFill->SetBrushColor(FillColor);
}

void UMenuButtonWidget::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
    Super::NativeTick(MyGeometry, InDeltaTime);
    if (bLongPressEnabled && bPressHolding && !bLongPressFired && FMath::IsFinite(InDeltaTime) && InDeltaTime > 0.0f)
    {
        PressHoldElapsed += InDeltaTime;
        const float SafeThreshold = FMath::Max(0.05f, LongPressThresholdSeconds);
        SetHoldProgress(PressHoldElapsed / SafeThreshold);
        if (PressHoldElapsed >= LongPressThresholdSeconds)
        {
            bLongPressFired = true;
            bPressHolding = false;
            SetHoldProgress(0.0f);
#if WITH_EDITOR
            if (!IsDesignTime() && GetIsEnabled() && !ButtonKey.IsEmpty())
#else
            if (GetIsEnabled() && !ButtonKey.IsEmpty())
#endif
            {
                OnButtonLongPressed.Broadcast(ButtonKey);
            }
        }
    }
}

FReply UMenuButtonWidget::NativeOnTouchStarted(const FGeometry& InGeometry, const FPointerEvent& InGestureEvent)
{
    if (bLongPressEnabled && GetIsEnabled() && !ButtonKey.IsEmpty())
    {
        bPressHolding = true;
        bLongPressFired = false;
        PressHoldElapsed = 0.0f;
        SetHoldProgress(0.0f);
        return FReply::Handled().CaptureMouse(TakeWidget());
    }
    if (bInstantTouchClickMode && GetIsEnabled() && !ButtonKey.IsEmpty())
    {
        TriggerClick();
        return FReply::Handled();
    }
    return Super::NativeOnTouchStarted(InGeometry, InGestureEvent);
}

FReply UMenuButtonWidget::NativeOnTouchEnded(const FGeometry& InGeometry, const FPointerEvent& InGestureEvent)
{
    if (bLongPressEnabled)
    {
        const bool bShouldClick = bPressHolding && !bLongPressFired;
        bPressHolding = false;
        PressHoldElapsed = 0.0f;
        SetHoldProgress(0.0f);
        if (bShouldClick)
        {
            TriggerClick();
        }
        bLongPressFired = false;
        return FReply::Handled().ReleaseMouseCapture();
    }
    return Super::NativeOnTouchEnded(InGeometry, InGestureEvent);
}

void UMenuButtonWidget::HandleNativeButtonPressed()
{
    if (bLongPressEnabled && GetIsEnabled() && !ButtonKey.IsEmpty())
    {
        bPressHolding = true;
        bLongPressFired = false;
        PressHoldElapsed = 0.0f;
        SetHoldProgress(0.0f);
    }
}

void UMenuButtonWidget::HandleNativeButtonReleased()
{
    bPressHolding = false;
    PressHoldElapsed = 0.0f;
    SetHoldProgress(0.0f);
}

void UMenuButtonWidget::HandleNativeButtonClicked()
{
    if (bLongPressEnabled && bLongPressFired)
    {
        bLongPressFired = false;
        return;
    }
    TriggerClick();
}


void UMenuButtonWidget::BindNativeControls()
{
    if (!bUseNativeLayout || !IsValid(NativeRoot)) return;
    SetButton(NativeButton);
    SetLabelTextBlock(NativeLabel);
    if (bInstantTouchClickMode)
    {
        SetInstantTouchClickMode(true);
    }
}

void UMenuButtonWidget::ApplyNativeStyle()
{
    if (!bUseNativeLayout || !IsValid(NativeRoot)) return;
    NativeRoot->SetMinDesiredWidth(FMath::Clamp(FMath::IsFinite(ButtonMinSize.X) ? ButtonMinSize.X : 200.0, 1.0, 16384.0));
    NativeRoot->SetMinDesiredHeight(FMath::Clamp(FMath::IsFinite(ButtonMinSize.Y) ? ButtonMinSize.Y : 64.0, 1.0, 16384.0));
    if (IsValid(NativeButton))
    {
        if (!IsValid(FontObject))
        {
            FontObject = V3DHUDStyle::FindFontRuntime();
        }
        V3DHUDStyle::ApplyButton(*NativeButton, BackgroundColor, AccentColor);
        if (UButtonSlot* ButtonSlot = Cast<UButtonSlot>(NativeContentOverlay ? NativeContentOverlay->Slot : nullptr))
        {
            ButtonSlot->SetPadding(ContentPadding);
            ButtonSlot->SetHorizontalAlignment(HAlign_Fill);
            ButtonSlot->SetVerticalAlignment(VAlign_Fill);
        }
    }
    const bool bHasIcon = IsValid(IconTexture);
    if (IsValid(NativeIcon))
    {
        if (bHasIcon)
        {
            NativeIcon->SetBrushFromTexture(IconTexture.Get(), false);
            NativeIcon->SetVisibility(ESlateVisibility::HitTestInvisible);
            if (UOverlaySlot* IconSlot = Cast<UOverlaySlot>(NativeIcon->Slot))
            {
                IconSlot->SetHorizontalAlignment(HAlign_Center);
                IconSlot->SetVerticalAlignment(bOverlayLabelOnIcon ? VAlign_Center : VAlign_Top);
                IconSlot->SetPadding(bOverlayLabelOnIcon ? FMargin(2.0f) : FMargin(4.0f, 4.0f, 4.0f, 20.0f));
            }
            const float IconExtent = bOverlayLabelOnIcon
                ? FMath::Max(24.0f, FMath::Min(ButtonMinSize.X, ButtonMinSize.Y) - 8.0f)
                : FMath::Max(32.0f, FMath::Min(ButtonMinSize.X - 16.0f, ButtonMinSize.Y - 26.0f));
            FSlateBrush Brush = NativeIcon->GetBrush();
            Brush.ImageSize = FVector2f(IconExtent, IconExtent);
            NativeIcon->SetBrush(Brush);
        }
        else
        {
            NativeIcon->SetVisibility(ESlateVisibility::Collapsed);
        }
    }
    if (IsValid(NativeLabel))
    {
        FSlateFontInfo Font = NativeLabel->GetFont();
        V3DHUDStyle::ApplyFont(Font, FontObject, FMath::Clamp(FontSize, 8, 96), bHasIcon ? FMath::Max(FontOutlineSize, 1) : FontOutlineSize);
        NativeLabel->SetFont(Font);
        NativeLabel->SetColorAndOpacity(FSlateColor(TextColor));
        NativeLabel->SetText(DisplayLabel.IsEmpty() ? PreviewLabel : FText::FromString(DisplayLabel));
        if (UOverlaySlot* LabelSlot = Cast<UOverlaySlot>(NativeLabel->Slot))
        {
            if (bHasIcon && bOverlayLabelOnIcon)
            {
                LabelSlot->SetHorizontalAlignment(HAlign_Left);
                LabelSlot->SetVerticalAlignment(VAlign_Top);
                LabelSlot->SetPadding(FMargin(2.0f, 0.0f, 2.0f, 0.0f));
                NativeLabel->SetJustification(ETextJustify::Left);
            }
            else if (bHasIcon)
            {
                LabelSlot->SetHorizontalAlignment(HAlign_Fill);
                LabelSlot->SetVerticalAlignment(VAlign_Bottom);
                LabelSlot->SetPadding(FMargin(2.0f, 0.0f, 2.0f, 2.0f));
                NativeLabel->SetJustification(ETextJustify::Center);
            }
            else
            {
                LabelSlot->SetHorizontalAlignment(HAlign_Fill);
                LabelSlot->SetVerticalAlignment(VAlign_Center);
                LabelSlot->SetPadding(FMargin(0.0f));
                NativeLabel->SetJustification(ETextJustify::Center);
            }
        }
    }
}

void UMenuButtonWidget::ApplyButtonTheme(FLinearColor InTextColor, FLinearColor InBackgroundColor,
    FLinearColor InAccentColor, int32 InFontSize, float InMinHeight)
{
    TextColor = InTextColor;
    BackgroundColor = InBackgroundColor;
    AccentColor = InAccentColor;
    FontSize = FMath::Clamp(InFontSize, 8, 96);
    ButtonMinSize.Y = FMath::Clamp(FMath::IsFinite(InMinHeight) ? InMinHeight : 64.f, 1.f, 16384.f);
    ApplyNativeStyle();
}

void UMenuButtonWidget::SetHighlightRing(const bool bEnable, const FLinearColor& RingColor, const float Thickness)
{
    UButton* ActiveButton = AssignedButton.Get();
    if (!IsValid(ActiveButton))
    {
        ActiveButton = NativeButton.Get();
    }
    if (!IsValid(ActiveButton))
    {
        return;
    }

    FButtonStyle Style = ActiveButton->GetStyle();
    auto ApplyRing = [bEnable, &RingColor, Thickness](FSlateBrush& Brush)
    {
        Brush.DrawAs = ESlateBrushDrawType::RoundedBox;
        Brush.OutlineSettings.CornerRadii = FVector4(7.f, 7.f, 7.f, 7.f);
        Brush.OutlineSettings.RoundingType = ESlateBrushRoundingType::FixedRadius;
        Brush.OutlineSettings.Color = FSlateColor(bEnable ? RingColor : FLinearColor::Transparent);
        Brush.OutlineSettings.Width = bEnable ? Thickness : 0.f;
    };
    ApplyRing(Style.Normal);
    ApplyRing(Style.Hovered);
    ApplyRing(Style.Pressed);
    V3DWidgetStyle::SetOwnedStyle(*ActiveButton, Style);
}

FReply UMenuButtonWidget::NativeOnPreviewMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
    if (bDragDropEnabled && InMouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
    {
        return UWidgetBlueprintLibrary::DetectDragIfPressed(InMouseEvent, this, EKeys::LeftMouseButton).NativeReply;
    }
    return Super::NativeOnPreviewMouseButtonDown(InGeometry, InMouseEvent);
}

void UMenuButtonWidget::NativeOnDragDetected(
    const FGeometry& InGeometry, const FPointerEvent& InMouseEvent, UDragDropOperation*& OutOperation)
{
    Super::NativeOnDragDetected(InGeometry, InMouseEvent, OutOperation);
    if (!bDragDropEnabled || ButtonKey.IsEmpty())
    {
        return;
    }
    UDragDropOperation* Op = NewObject<UDragDropOperation>(this);
    if (!IsValid(Op))
    {
        return;
    }
    Op->Tag = ButtonKey;
    Op->Payload = this;
    Op->Pivot = EDragPivot::CenterCenter;

    if (IsValid(IconTexture))
    {
        UImage* DragImg = NewObject<UImage>(Op);
        if (IsValid(DragImg))
        {
            DragImg->SetBrushFromTexture(IconTexture, false);
            DragImg->SetDesiredSizeOverride(FVector2D(52.f, 52.f));
            DragImg->SetColorAndOpacity(FLinearColor(1.f, 1.f, 1.f, 0.88f));
            Op->DefaultDragVisual = DragImg;
        }
    }
    else
    {
        UBorder* DragBadge = NewObject<UBorder>(Op);
        UTextBlock* DragLabel = NewObject<UTextBlock>(Op);
        if (IsValid(DragBadge) && IsValid(DragLabel))
        {
            DragBadge->SetBrushColor(FLinearColor(0.14f, 0.24f, 0.42f, 0.88f));
            DragBadge->SetPadding(FMargin(8.f, 4.f));
            DragLabel->SetText(FText::FromString(DisplayLabel));
            DragLabel->SetColorAndOpacity(FSlateColor(FLinearColor::White));
            DragBadge->SetContent(DragLabel);
            Op->DefaultDragVisual = DragBadge;
        }
    }
    OutOperation = Op;
}

bool UMenuButtonWidget::NativeOnDrop(
    const FGeometry& InGeometry, const FDragDropEvent& InDragDropEvent, UDragDropOperation* InOperation)
{
    if (bDragDropEnabled && IsValid(InOperation) && !InOperation->Tag.IsEmpty()
        && !ButtonKey.IsEmpty() && InOperation->Tag != ButtonKey)
    {
        OnButtonDropped.Broadcast(InOperation->Tag, ButtonKey);
        return true;
    }
    return Super::NativeOnDrop(InGeometry, InDragDropEvent, InOperation);
}
