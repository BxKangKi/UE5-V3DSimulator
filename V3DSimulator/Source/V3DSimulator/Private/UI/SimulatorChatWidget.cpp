// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#include "UI/SimulatorChatWidget.h"
#include "UI/WidgetStyleSafety.h"
#include "UI/HUDStyle.h"
#include "Character/PlayerCharacterController.h"
#include "System/GameManagerSubSystem.h"
#include "Blueprint/WidgetTree.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/Border.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Components/TextBlock.h"
#include "Components/SizeBox.h"
#include "InputCoreTypes.h"
#include "Components/ScrollBox.h"
#include "Components/Button.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Engine/World.h"
#include "TimerManager.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/Input/IVirtualKeyboardEntry.h"

namespace
{
    constexpr float InteractivePanelAlpha = 0.56f;
    constexpr float PassivePanelAlpha = 0.30f;
}

USimulatorChatWidget::USimulatorChatWidget()
{
    BackgroundColor = FLinearColor::Transparent;
    PanelSize = FVector2D(460, 270);
    PanelPadding = 14.f;
    PanelColor = FLinearColor(.82f, .87f, .92f, InteractivePanelAlpha);
    BodyFontSize = 18;
    TitleFontSize = 24;
    FontOutlineSize = 0;
    SetIsFocusable(true);
}

void USimulatorChatWidget::BuildNativeLayout()
{
    ChatPanelBorder = AddPanel(PanelSize, FVector2D(24, -24), FVector2D(0, 1), FVector2D(0, 1));
    ContentBoundsBox = WidgetTree->ConstructWidget<USizeBox>();
    ContentBoundsBox->SetWidthOverride(FMath::Max(120.f, static_cast<float>(PanelSize.X) - PanelPadding * 2.f));
    ContentBoundsBox->SetMaxDesiredHeight(FMath::Max(80.f, static_cast<float>(PanelSize.Y) - PanelPadding * 2.f));
    ChatPanelBorder->SetContent(ContentBoundsBox);

    UVerticalBox* Box = WidgetTree->ConstructWidget<UVerticalBox>();
    ContentBoundsBox->SetContent(Box);

    TitleLabel = AddText(Box, NSLOCTEXT("SimulatorChat", "Title", "CHAT / COMMANDS"));
    OutputScroll = WidgetTree->ConstructWidget<UScrollBox>();
    V3DHUDStyle::ConfigureScrollBox(OutputScroll, 3.0f);
    if (UVerticalBoxSlot* ScrollSlot = Box->AddChildToVerticalBox(OutputScroll))
    {
        ScrollSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
    }
    Output = AddText(OutputScroll, History.IsEmpty()
        ? FText::FromString(TEXT("Press T to chat  |  /help  |  Esc: close"))
        : FText::FromString(FString::Join(History, TEXT("\n"))));
    if (Output)
    {
        Output->SetWrappingPolicy(ETextWrappingPolicy::AllowPerCharacterWrapping);
    }

    InputRow = WidgetTree->ConstructWidget<UHorizontalBox>();
    Box->AddChildToVerticalBox(InputRow);

    Input = WidgetTree->ConstructWidget<UEditableTextBox>();
    Input->SetHintText(FText::FromString(TEXT("Type message or /command...")));
    Input->SetClearKeyboardFocusOnCommit(false);
    Input->VirtualKeyboardTrigger = EVirtualKeyboardTrigger::OnFocusByPointer;
    Input->VirtualKeyboardDismissAction = EVirtualKeyboardDismissAction::TextCommitOnDismiss;
    if (UHorizontalBoxSlot* InputSlot = InputRow->AddChildToHorizontalBox(Input))
    {
        InputSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
        InputSlot->SetPadding(FMargin(0.f, 0.f, 8.f, 0.f));
    }

    SendButton = AddButton(InputRow, NSLOCTEXT("SimulatorChat", "Send", "Send"));
    CloseButton = AddButton(InputRow, NSLOCTEXT("SimulatorChat", "Close", "Close"));

    RefreshPassiveVisibility();
}

void USimulatorChatWidget::ApplyNativeStyle()
{
    PanelColor.A = bInteractiveMode ? InteractivePanelAlpha : PassivePanelAlpha;
    Super::ApplyNativeStyle();
    if (Input)
    {
        const V3DHUDStyle::FAuthoringPalette Palette = V3DHUDStyle::GetAuthoringPalette(V3DHUDStyle::IsDarkMode(this));
        V3DHUDStyle::ApplyEditableTextBox(*Input, Palette, FontObject, BodyFontSize, FontOutlineSize);
    }
    ApplyChatPanelTransparency();
}

void USimulatorChatWidget::NativeConstruct()
{
    Super::NativeConstruct();
    SetIsFocusable(bInteractiveMode);
    if (Input) Input->OnTextCommitted.AddUniqueDynamic(this, &USimulatorChatWidget::Commit);
    if (SendButton) SendButton->OnClicked.AddUniqueDynamic(this, &USimulatorChatWidget::HandleSendClicked);
    if (CloseButton) CloseButton->OnClicked.AddUniqueDynamic(this, &USimulatorChatWidget::HandleCloseClicked);
    RefreshPassiveVisibility();
}

void USimulatorChatWidget::NativeDestruct()
{
    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(PassiveHideTimerHandle);
    }
    if (Input) Input->OnTextCommitted.RemoveDynamic(this, &USimulatorChatWidget::Commit);
    if (SendButton) SendButton->OnClicked.RemoveDynamic(this, &USimulatorChatWidget::HandleSendClicked);
    if (CloseButton) CloseButton->OnClicked.RemoveDynamic(this, &USimulatorChatWidget::HandleCloseClicked);
    Super::NativeDestruct();
}

void USimulatorChatWidget::SetInteractiveMode(bool bInteractive)
{
    bInteractiveMode = bInteractive;
    if (bInteractiveMode)
    {
        if (UWorld* World = GetWorld())
        {
            World->GetTimerManager().ClearTimer(PassiveHideTimerHandle);
        }
        SetIsFocusable(true);
        SetVisibility(ESlateVisibility::Visible);
        if (!IsInViewport())
        {
            AddToViewport(1000);
        }
    }
    else
    {
        SetIsFocusable(false);
    }
    RefreshPassiveVisibility();
}

void USimulatorChatWidget::ApplyChatPanelTransparency()
{
    if (!IsValid(ChatPanelBorder))
    {
        return;
    }
    const V3DHUDStyle::FAuthoringPalette Palette = V3DHUDStyle::GetAuthoringPalette(V3DHUDStyle::IsDarkMode(this));
    const float TargetAlpha = bInteractiveMode ? InteractivePanelAlpha : PassivePanelAlpha;
    PanelColor = FLinearColor(Palette.Panel.R, Palette.Panel.G, Palette.Panel.B, TargetAlpha);
    ChatPanelBorder->SetBrushColor(PanelColor);
}

void USimulatorChatWidget::RefreshPassiveVisibility()
{
    if (InputRow)
    {
        InputRow->SetVisibility(bInteractiveMode ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
    }
    if (TitleLabel)
    {
        TitleLabel->SetVisibility(bInteractiveMode ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
    }

    if (IsValid(ChatPanelBorder))
    {
        const float PadX = bInteractiveMode ? PanelPadding : 10.f;
        const float PadY = bInteractiveMode ? PanelPadding : 6.f;
        ChatPanelBorder->SetPadding(FMargin(PadX, PadY));

        if (UCanvasPanelSlot* CanvasSlot = Cast<UCanvasPanelSlot>(ChatPanelBorder->Slot))
        {
            // Passive mode shrinks tightly around chat text (bounded by ContentBoundsBox <= PanelSize).
            CanvasSlot->SetAutoSize(!bInteractiveMode);
            if (bInteractiveMode)
            {
                CanvasSlot->SetSize(PanelSize);
            }
        }
    }

    if (IsValid(ContentBoundsBox))
    {
        const float FixedW = FMath::Max(120.f, static_cast<float>(PanelSize.X) - (bInteractiveMode ? PanelPadding * 2.f : 20.f));
        const float MaxH = FMath::Max(60.f, static_cast<float>(PanelSize.Y) - (bInteractiveMode ? PanelPadding * 2.f : 12.f));
        ContentBoundsBox->SetWidthOverride(FixedW);
        ContentBoundsBox->SetMaxDesiredHeight(MaxH);
    }

    if (IsValid(OutputScroll))
    {
        OutputScroll->SetScrollBarVisibility(bInteractiveMode ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
        if (UVerticalBoxSlot* ScrollSlot = Cast<UVerticalBoxSlot>(OutputScroll->Slot))
        {
            ScrollSlot->SetSize(FSlateChildSize(bInteractiveMode ? ESlateSizeRule::Fill : ESlateSizeRule::Automatic));
        }
    }

    ApplyChatPanelTransparency();
    SetRenderOpacity(bInteractiveMode ? 1.0f : 0.92f);
}

void USimulatorChatWidget::HandlePassiveHideTimer()
{
    if (!bInteractiveMode)
    {
        SetVisibility(ESlateVisibility::Collapsed);
    }
}

void USimulatorChatWidget::FocusInput()
{
    if (!IsValid(Input)) return;
    Input->SetKeyboardFocus();
#if PLATFORM_ANDROID || PLATFORM_IOS
    if (FSlateApplication::IsInitialized())
    {
        FSlateApplication::Get().SetKeyboardFocus(Input->TakeWidget(), EFocusCause::Mouse);
    }
#endif
}

void USimulatorChatWidget::AppendMessage(const FString& Message)
{
    TArray<FString> SplitLines;
    Message.Left(1024).ParseIntoArrayLines(SplitLines, false);
    if (SplitLines.IsEmpty())
    {
        History.Add(Message.Left(1024));
    }
    else
    {
        for (const FString& SplitLine : SplitLines)
        {
            History.Add(SplitLine);
        }
    }
    const int32 MaxLines = FMath::Clamp(MaxHistoryLines, 1, 64);
    if (History.Num() > MaxLines)
    {
        History.RemoveAt(0, History.Num() - MaxLines, EAllowShrinking::No);
    }
    if (Output)
    {
        Output->SetText(FText::FromString(FString::Join(History, TEXT("\n"))));
    }
    if (OutputScroll)
    {
        OutputScroll->ScrollToEnd();
    }

    // Never pop up the passive chat overlay while the world is still loading.
    if (const UGameManagerSubSystem* Manager = UGameManagerSubSystem::FindGameManager(this);
        IsValid(Manager) && Manager->IsWorldLoading())
    {
        return;
    }

    if (!bInteractiveMode)
    {
        if (!IsInViewport())
        {
            AddToViewport(990);
        }
        RefreshPassiveVisibility();
        SetVisibility(ESlateVisibility::HitTestInvisible);
        if (UWorld* World = GetWorld())
        {
            World->GetTimerManager().SetTimer(
                PassiveHideTimerHandle,
                this,
                &USimulatorChatWidget::HandlePassiveHideTimer,
                FMath::Clamp(PassiveDisplaySeconds, 1.0f, 30.0f),
                false);
        }
    }
}

void USimulatorChatWidget::SubmitCurrentInput()
{
    if (!IsValid(Input)) return;
    const FString Line = Input->GetText().ToString().Left(512).TrimStartAndEnd();
    Input->SetText(FText::GetEmpty());
    if (Line.IsEmpty()) return;
    AppendMessage(TEXT("> ") + Line);
    if (auto* Controller = Cast<APlayerCharacterController>(GetOwningPlayer()))
    {
        if (Line.StartsWith(TEXT("/")))
        {
            if (!Controller->SubmitChatCommand(Line))
            {
                AppendMessage(TEXT("Unknown command. Try /help."));
            }
        }
        else
        {
            Controller->SubmitChatCommand(Line);
        }
    }
    FocusInput();
}

void USimulatorChatWidget::Commit(const FText& Text, ETextCommit::Type Method)
{
    if (Method != ETextCommit::OnEnter || !IsValid(Input)) return;
    SubmitCurrentInput();
}

void USimulatorChatWidget::HandleSendClicked()
{
    SubmitCurrentInput();
}

void USimulatorChatWidget::HandleCloseClicked()
{
    if (auto* Controller = Cast<APlayerCharacterController>(GetOwningPlayer()))
    {
        Controller->CloseSimulationChat();
    }
}

FReply USimulatorChatWidget::NativeOnPreviewKeyDown(const FGeometry& Geometry, const FKeyEvent& Event)
{
    if (Event.GetKey() == EKeys::Escape)
    {
        if (auto* Controller = Cast<APlayerCharacterController>(GetOwningPlayer())) Controller->CloseSimulationChat();
        return FReply::Handled();
    }
    return Super::NativeOnPreviewKeyDown(Geometry, Event);
}
