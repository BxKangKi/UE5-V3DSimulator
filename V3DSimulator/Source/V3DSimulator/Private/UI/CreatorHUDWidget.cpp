// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file CreatorHUDWidget.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "UI/CreatorHUDWidget.h"
#include "InputCoreTypes.h"
#include "Character/PlayerCharacterController.h"
#include "Setting/GameSettings.h"

#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/Button.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/ScrollBox.h"
#include "Components/ScrollBoxSlot.h"
#include "UI/HUDStyle.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "Components/UniformGridPanel.h"
#include "Components/UniformGridSlot.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "System/GameUpdateSubSystem.h"
#include "UI/MenuButtonWidget.h"
#include "Engine/Texture2D.h"

UCreatorHUDWidget::UCreatorHUDWidget()
{
    BackgroundColor = FLinearColor::Transparent;
    SetIsFocusable(true);
    PanelSize = FVector2D(1080, 760);
    PanelPadding = 16.f;
    PanelColor = FLinearColor(.82f, .87f, .92f, .92f);
    BodyFontSize = 18;
    TitleFontSize = 30;
    FontOutlineSize = 0;
    ButtonHeight = 44.f;
}

void UCreatorHUDWidget::BuildNativeLayout()
{
    NativeToolbarButtons.Reset();
    NativeToolbarSizes.Reset();
    NativeInventoryButtons.Reset();
    VisibleInventorySignature.Reset();

    NativeStatusPanel = AddPanel(StatusPanelSize, StatusPanelOffset, FVector2D::ZeroVector, FVector2D::ZeroVector);
    UVerticalBox* StatusBox = WidgetTree->ConstructWidget<UVerticalBox>();
    NativeStatusPanel->SetContent(StatusBox);
    AddText(StatusBox, NSLOCTEXT("CreatorHUD", "Title", "V3D CREATOR"), true);
    NativeStatus = AddText(StatusBox, FText::FromString(TEXT("Creator mode\nSlot 1 / 7\nSelect an item to begin")));
    NativePlacement = AddText(StatusBox, FText::FromString(TEXT("X 0  Y 0  Z 0\nPlacement: SURFACE\nSnap: ON (100 cm)")));

    NativeMessage = AddText(StatusBox, FText::GetEmpty());

    NativeToolbarPanel = AddPanel(FVector2D(7.f * (GetToolbarSlotExtent() + 6.f) + 12.f, GetToolbarSlotExtent() + 18.f), ToolbarOffset, FVector2D(.5, 1), FVector2D(.5, 1));
    UHorizontalBox* ToolbarRow = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("CreatorToolbarRow"));
    NativeToolbar = WidgetTree->ConstructWidget<UUniformGridPanel>(UUniformGridPanel::StaticClass(), TEXT("CreatorToolbarGrid"));
    NativeToolbar->SetSlotPadding(FMargin(3));
    ToolbarRow->AddChildToHorizontalBox(NativeToolbar);

    // Touch-only Inventory button right next to the 7-slot hotbar.
    const float InitSlotExtent = GetToolbarSlotExtent();
    NativeTouchInventoryButton = Cast<UMenuButtonWidget>(UUserWidget::CreateWidgetInstance(*this, UMenuButtonWidget::StaticClass(), NAME_None));
    if (IsValid(NativeTouchInventoryButton))
    {
        NativeTouchInventoryButton->SetIsFocusable(false);
        NativeTouchInventoryButton->ButtonMinSize = FVector2D(InitSlotExtent, InitSlotExtent);
        NativeTouchInventoryButton->ContentPadding = FMargin(2);
        NativeTouchInventoryButton->FontObject = FontObject;
        NativeTouchInventoryButton->FontOutlineSize = FontOutlineSize;
        NativeTouchInventoryButton->ApplyButtonTheme(TextColor, ButtonColor, HoveredButtonTint, FMath::Clamp(BodyFontSize, 14, 18), InitSlotExtent);
        NativeTouchInventoryButton->ConfigureButton(TEXT("Inventory:0"), TEXT("..."));
        NativeTouchInventoryButton->OnButtonClicked.AddUniqueDynamic(this, &UCreatorHUDWidget::HandleNativeAction);
        NativeTouchInventorySize = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), TEXT("TouchInventorySizeBox"));
        if (IsValid(NativeTouchInventorySize))
        {
            NativeTouchInventorySize->SetWidthOverride(InitSlotExtent);
            NativeTouchInventorySize->SetHeightOverride(InitSlotExtent);
            NativeTouchInventorySize->SetContent(NativeTouchInventoryButton);
            NativeTouchInventorySize->SetVisibility(ESlateVisibility::Collapsed);
            if (UHorizontalBoxSlot* InvSlot = ToolbarRow->AddChildToHorizontalBox(NativeTouchInventorySize))
            {
                InvSlot->SetPadding(FMargin(6.0f, 3.0f, 3.0f, 3.0f));
                InvSlot->SetVerticalAlignment(VAlign_Center);
            }
        }
    }
    NativeToolbarPanel->SetContent(ToolbarRow);

    // Center-screen Aiming Crosshair (+), visible only while placement aiming is active.
    if (UCanvasPanel* RootCanvas = Cast<UCanvasPanel>(NativeToolbarPanel->GetParent()))
    {
        NativeAimCrosshair = WidgetTree->ConstructWidget<UCanvasPanel>(UCanvasPanel::StaticClass(), TEXT("AimCrosshairCanvas"));
        if (IsValid(NativeAimCrosshair))
        {
            NativeAimCrosshair->SetVisibility(ESlateVisibility::Collapsed);
            if (UCanvasPanelSlot* CrossSlot = RootCanvas->AddChildToCanvas(NativeAimCrosshair))
            {
                CrossSlot->SetAnchors(FAnchors(0.5f, 0.5f, 0.5f, 0.5f));
                CrossSlot->SetAlignment(FVector2D(0.5f, 0.5f));
                CrossSlot->SetPosition(FVector2D::ZeroVector);
                CrossSlot->SetSize(FVector2D(36.0f, 36.0f));
                CrossSlot->SetZOrder(20);
            }
            const FLinearColor CrossColor(1.0f, 0.92f, 0.65f, 0.92f);
            auto AddCrossBar = [&](const FName Name, const FVector2D& Pos, const FVector2D& Size)
            {
                if (UBorder* Bar = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), Name))
                {
                    Bar->SetVisibility(ESlateVisibility::HitTestInvisible);
                    Bar->SetBrushColor(CrossColor);
                    if (UCanvasPanelSlot* BarSlot = NativeAimCrosshair->AddChildToCanvas(Bar))
                    {
                        BarSlot->SetAnchors(FAnchors(0.5f, 0.5f, 0.5f, 0.5f));
                        BarSlot->SetAlignment(FVector2D(0.5f, 0.5f));
                        BarSlot->SetPosition(Pos);
                        BarSlot->SetSize(Size);
                    }
                }
            };
            AddCrossBar(TEXT("AimCrossTop"), FVector2D(0.0f, -9.0f), FVector2D(2.5f, 10.0f));
            AddCrossBar(TEXT("AimCrossBottom"), FVector2D(0.0f, 9.0f), FVector2D(2.5f, 10.0f));
            AddCrossBar(TEXT("AimCrossLeft"), FVector2D(-9.0f, 0.0f), FVector2D(10.0f, 2.5f));
            AddCrossBar(TEXT("AimCrossRight"), FVector2D(9.0f, 0.0f), FVector2D(10.0f, 2.5f));
        }
    }

    NativeItemsPanel = AddPanel(PanelSize, FVector2D::ZeroVector);
    if (UCanvasPanelSlot* ItemsPanelSlot = Cast<UCanvasPanelSlot>(NativeItemsPanel->Slot)) ItemsPanelSlot->SetZOrder(10);
    NativeItemsPanel->SetVisibility(ESlateVisibility::Collapsed);
    UVerticalBox* ItemsBox = WidgetTree->ConstructWidget<UVerticalBox>();
    NativeItemsPanel->SetContent(ItemsBox);
    NativeInventoryTitle = AddText(ItemsBox, NSLOCTEXT("CreatorHUD", "Browser", "Inventory"), true);
    AddText(ItemsBox, NSLOCTEXT("CreatorHUD", "BrowserHelp", "Choose an item for the selected toolbar slot."));
    UHorizontalBox* TabRow = WidgetTree->ConstructWidget<UHorizontalBox>();
    ItemsBox->AddChildToVerticalBox(TabRow);
    NativeCreativeTabButton = AddButton(TabRow, NSLOCTEXT("CreatorHUD", "CreativeTab", "Creative Catalog"));
    NativeCreativeTabButton->OnClicked.AddUniqueDynamic(this, &UCreatorHUDWidget::ShowCreativeInventoryTab);
    NativeSurvivalTabButton = AddButton(TabRow, NSLOCTEXT("CreatorHUD", "SurvivalTab", "Survival Inventory"));
    NativeSurvivalTabButton->OnClicked.AddUniqueDynamic(this, &UCreatorHUDWidget::ShowSurvivalInventoryTab);
    NativeItemsScroll = WidgetTree->ConstructWidget<UScrollBox>();
    V3DHUDStyle::ConfigureScrollBox(NativeItemsScroll, 3.0f);
    ItemsBox->AddChildToVerticalBox(NativeItemsScroll)->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
    NativeItemGrid = WidgetTree->ConstructWidget<UUniformGridPanel>();
    NativeItemGrid->SetSlotPadding(FMargin(3.0f));
    if (UScrollBoxSlot* GridScrollSlot = Cast<UScrollBoxSlot>(NativeItemsScroll->AddChild(NativeItemGrid)))
    {
        GridScrollSlot->SetHorizontalAlignment(HAlign_Left);
        GridScrollSlot->SetVerticalAlignment(VAlign_Top);
        GridScrollSlot->SetPadding(FMargin(4.0f));
    }
    UHorizontalBox* Paging = WidgetTree->ConstructWidget<UHorizontalBox>();
    ItemsBox->AddChildToVerticalBox(Paging);
    NativePreviousPage = AddButton(Paging, NSLOCTEXT("CreatorHUD", "Previous", "Previous"));
    NativePreviousPage->OnClicked.AddUniqueDynamic(this, &UCreatorHUDWidget::PreviousItemPage);
    NativePageText = AddText(Paging, FText::GetEmpty());
    if (UHorizontalBoxSlot* PageTextSlot = Cast<UHorizontalBoxSlot>(NativePageText->Slot))
    {
        PageTextSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
        PageTextSlot->SetVerticalAlignment(VAlign_Center);
    }
    NativePageText->SetJustification(ETextJustify::Center);
    NativeNextPage = AddButton(Paging, NSLOCTEXT("CreatorHUD", "Next", "Next"));
    NativeNextPage->OnClicked.AddUniqueDynamic(this, &UCreatorHUDWidget::NextItemPage);
    AddButton(Paging, NSLOCTEXT("CreatorHUD", "Close", "Close"))->OnClicked.AddUniqueDynamic(this, &UCreatorHUDWidget::ToggleItemListFromUI);
    BindNativeWidgets();
    BuildToolbarButtons();
    RefreshToolbar();
    RefreshItemList();
}

void UCreatorHUDWidget::BindNativeWidgets()
{
    AssignedToolbarGrid = NativeToolbar;
    AssignedItemListScrollBox = NativeItemsScroll;
    AssignedItemListPanel = NativeItemsPanel;
    AssignedStatusText = NativeStatus;
    AssignedPlacementText = NativePlacement;
    AssignedMessageText = NativeMessage;
}

void UCreatorHUDWidget::ApplyNativeStyle()
{
    Super::ApplyNativeStyle();
    const auto UpdatePanel = [](UBorder* Panel, const FVector2D& Size, const FVector2D& Position)
    {
        if (Panel && FMath::IsFinite(Size.X) && FMath::IsFinite(Size.Y))
            if (UCanvasPanelSlot* PanelCanvasSlot = Cast<UCanvasPanelSlot>(Panel->Slot))
            {
                PanelCanvasSlot->SetSize(FVector2D(FMath::Clamp(Size.X, 100., 16384.), FMath::Clamp(Size.Y, 100., 16384.)));
                if (FMath::IsFinite(Position.X) && FMath::IsFinite(Position.Y)) PanelCanvasSlot->SetPosition(Position);
            }
    };
    UpdatePanel(NativeStatusPanel, StatusPanelSize, StatusPanelOffset);
    const float SlotExtent = GetToolbarSlotExtent();
    if (NativeToolbarPanel)
    {
        // Exact bounds prevent the shared panel's 100px minimum and stale Blueprint defaults
        // from stretching the square slots into the previous full-width toolbar.
        NativeToolbarPanel->SetPadding(FMargin(6));
        if (UCanvasPanelSlot* ToolbarPanelSlot = Cast<UCanvasPanelSlot>(NativeToolbarPanel->Slot))
        {
            ToolbarPanelSlot->SetSize(FVector2D(7.f * (SlotExtent + 6.f) + 12.f, SlotExtent + 18.f));
            ToolbarPanelSlot->SetPosition(FVector2D(FMath::IsFinite(ToolbarOffset.X) ? ToolbarOffset.X : 0.,
                FMath::IsFinite(ToolbarOffset.Y) ? ToolbarOffset.Y : -16.));
        }
    }
    for (USizeBox* Size : NativeToolbarSizes)
        if (Size)
        {
            Size->SetWidthOverride(SlotExtent);
            Size->SetHeightOverride(SlotExtent);
        }
    if (NativeMessage) NativeMessage->SetColorAndOpacity(FSlateColor(MutedTextColor));
    for (UMenuButtonWidget* Button : NativeToolbarButtons)
        if (Button)
        {
            Button->ButtonMinSize = FVector2D(SlotExtent, SlotExtent);
            Button->ContentPadding = FMargin(2);
            Button->FontObject = FontObject;
            Button->FontOutlineSize = FontOutlineSize;
            Button->ApplyButtonTheme(TextColor, ButtonColor, HoveredButtonTint, FMath::Clamp(BodyFontSize, 10, 12), SlotExtent);
        }
    const float InventoryTileExtent = 88.f;
    for (UMenuButtonWidget* Button : NativeInventoryButtons)
        if (Button)
        {
            Button->ButtonMinSize = FVector2D(InventoryTileExtent, InventoryTileExtent);
            Button->FontObject = FontObject;
            Button->FontOutlineSize = FontOutlineSize;
            Button->ApplyButtonTheme(TextColor, ButtonColor, HoveredButtonTint, FMath::Clamp(BodyFontSize - 6, 10, 13), InventoryTileExtent);
        }
    ApplyStatusVisibility();
    UpdatePlacementRegistration();
    RefreshToolbar();
#if WITH_EDITOR
    if (IsDesignTime() && NativeItemGrid) RefreshItemList();
#endif
}

float UCreatorHUDWidget::GetToolbarSlotExtent() const
{
    return FMath::Clamp(FMath::IsFinite(ToolbarSlotHeight) ? ToolbarSlotHeight : 54.f, 32.f, 96.f);
}

void UCreatorHUDWidget::BuildToolbarButtons()
{
    if (!NativeToolbar || NativeToolbarButtons.Num() == 7) return;
    NativeToolbar->ClearChildren();
    NativeToolbarButtons.Reset();
    NativeToolbarSizes.Reset();
    for (int32 Index = 0; Index < 7; ++Index)
    {
        UMenuButtonWidget* Button = Cast<UMenuButtonWidget>(UUserWidget::CreateWidgetInstance(*this, UMenuButtonWidget::StaticClass(), NAME_None));
        if (!Button) continue;
        const float SlotExtent = GetToolbarSlotExtent();
        Button->ButtonMinSize = FVector2D(SlotExtent, SlotExtent);
        Button->ContentPadding = FMargin(2);
        Button->FontObject = FontObject;
        Button->FontOutlineSize = FontOutlineSize;
        Button->ApplyButtonTheme(TextColor, ButtonColor, HoveredButtonTint, FMath::Clamp(BodyFontSize, 10, 12), SlotExtent);
        Button->ConfigureButton(FString::Printf(TEXT("Toolbar:%d"), Index), FString::FromInt(Index + 1));
        Button->SetClipping(EWidgetClipping::ClipToBounds);
        Button->OnButtonClicked.AddUniqueDynamic(this, &UCreatorHUDWidget::HandleNativeAction);
        Button->OnButtonLongPressed.AddUniqueDynamic(this, &UCreatorHUDWidget::HandleNativeLongPress);
        Button->OnButtonDropped.AddUniqueDynamic(this, &UCreatorHUDWidget::HandleNativeDrop);
        USizeBox* Size = WidgetTree->ConstructWidget<USizeBox>();
        Size->SetWidthOverride(SlotExtent);
        Size->SetHeightOverride(SlotExtent);
        Size->SetContent(Button);
        UUniformGridSlot* GridSlot = NativeToolbar->AddChildToUniformGrid(Size, 0, Index);
        GridSlot->SetHorizontalAlignment(HAlign_Center);
        GridSlot->SetVerticalAlignment(VAlign_Center);
        NativeToolbarButtons.Add(Button);
        NativeToolbarSizes.Add(Size);
    }
}

void UCreatorHUDWidget::ClearNativeInventory()
{
    for (UMenuButtonWidget* Button : NativeInventoryButtons)
        if (Button)
        {
            Button->OnButtonClicked.RemoveDynamic(this, &UCreatorHUDWidget::HandleNativeAction);
            Button->OnButtonLongPressed.RemoveDynamic(this, &UCreatorHUDWidget::HandleNativeLongPress);
            Button->OnButtonDropped.RemoveDynamic(this, &UCreatorHUDWidget::HandleNativeDrop);
        }
    NativeInventoryButtons.Reset();
    if (NativeItemGrid) NativeItemGrid->ClearChildren();
}

void UCreatorHUDWidget::HandleNativeAction(const FString& Key)
{
    FString Prefix, IndexText;
    if (!Key.Split(TEXT(":"), &Prefix, &IndexText) || !IndexText.IsNumeric()) return;
    const int32 Index = FCString::Atoi(*IndexText);
    if (Prefix == TEXT("Toolbar")) SelectToolbarSlotFromUI(Index);
    else if (Prefix == TEXT("Item")) SelectAvailableItemFromUI(Index);
    else if (Prefix == TEXT("SurvivalItem"))
    {
        if (UGameManagerSubSystem* Manager = GetGameManager())
        {
            Manager->SelectSurvivalInventoryItemForCurrentToolbarSlot(Index, true);
        }
    }
    else if (Prefix == TEXT("Inventory")) ToggleItemListFromUI();
}

void UCreatorHUDWidget::HandleNativeLongPress(const FString& Key)
{
    FString Prefix, IndexText;
    if (!Key.Split(TEXT(":"), &Prefix, &IndexText) || !IndexText.IsNumeric()) return;
    const int32 Index = FCString::Atoi(*IndexText);
    UGameManagerSubSystem* Manager = GetGameManager();
    if (!IsValid(Manager)) return;

    if (Prefix == TEXT("Toolbar"))
    {
        Manager->SelectToolbarSlot(Index);
        Manager->ThrowAwaySelectedToolbarItem();
    }
    else if (Prefix == TEXT("SurvivalItem"))
    {
        Manager->ThrowAwaySurvivalInventorySlot(Index);
    }
}

void UCreatorHUDWidget::HandleNativeDrop(const FString& SourceKey, const FString& TargetKey)
{
    UGameManagerSubSystem* Manager = GetGameManager();
    if (!IsValid(Manager) || !Manager->IsItemListWindowOpen())
    {
        return;
    }

    FString SrcPrefix, SrcIdxText, DstPrefix, DstIdxText;
    if (!SourceKey.Split(TEXT(":"), &SrcPrefix, &SrcIdxText) || !SrcIdxText.IsNumeric()) return;
    if (!TargetKey.Split(TEXT(":"), &DstPrefix, &DstIdxText) || !DstIdxText.IsNumeric()) return;

    const int32 SrcIdx = FCString::Atoi(*SrcIdxText);
    const int32 DstIdx = FCString::Atoi(*DstIdxText);

    if (SrcPrefix == TEXT("Toolbar") && DstPrefix == TEXT("Toolbar"))
    {
        Manager->SwapToolbarSlots(SrcIdx, DstIdx);
    }
    else if (SrcPrefix == TEXT("Item") && DstPrefix == TEXT("Toolbar"))
    {
        Manager->AssignAvailableItemToToolbarSlot(SrcIdx, DstIdx);
    }
    else if (SrcPrefix == TEXT("SurvivalItem") && DstPrefix == TEXT("Toolbar"))
    {
        Manager->AssignSurvivalInventoryItemToToolbarSlot(SrcIdx, DstIdx);
    }
    else if (SrcPrefix == TEXT("SurvivalItem") && DstPrefix == TEXT("SurvivalItem"))
    {
        Manager->SwapSurvivalInventorySlots(SrcIdx, DstIdx);
    }
}

void UCreatorHUDWidget::ShowCreativeInventoryTab()
{
    if (!bShowingSurvivalInventoryTab) return;
    bShowingSurvivalInventoryTab = false;
    CurrentItemPage = 0;
    VisibleInventorySignature.Reset();
    RefreshItemList();
}

void UCreatorHUDWidget::ShowSurvivalInventoryTab()
{
    if (bShowingSurvivalInventoryTab) return;
    bShowingSurvivalInventoryTab = true;
    CurrentItemPage = 0;
    VisibleInventorySignature.Reset();
    RefreshItemList();
}

void UCreatorHUDWidget::PreviousItemPage()
{
    CurrentItemPage = FMath::Max(0, CurrentItemPage - 1);
    RefreshItemList();
}

void UCreatorHUDWidget::NextItemPage()
{
    ++CurrentItemPage;
    RefreshItemList();
}

static FString MakeKindLabel(EToolbarItemKind Kind)
{
    switch (Kind)
    {
    case EToolbarItemKind::Static:
        return TEXT("Static");
    case EToolbarItemKind::Weapon:
        return TEXT("Weapon");
    case EToolbarItemKind::Vehicle:
        return TEXT("Vehicle");
    case EToolbarItemKind::Prop:
        return TEXT("Prop");
    default:
        return TEXT("None");
    }
}

static void SetTextIfChanged(UTextBlock* TextBlock, const FText& NewText)
{
    if (IsValid(TextBlock) && !TextBlock->GetText().EqualTo(NewText))
    {
        TextBlock->SetText(NewText);
    }
}

void UCreatorHUDWidget::SetToolbarGrid(UUniformGridPanel* InToolbarGrid)
{
    if (!AcceptWidgetAssignment(InToolbarGrid)) return;
    AssignedToolbarGrid = InToolbarGrid;
    RefreshToolbar();
}

void UCreatorHUDWidget::SetItemListScrollBox(UScrollBox* InItemListScrollBox)
{
    if (!AcceptWidgetAssignment(InItemListScrollBox)) return;
    AssignedItemListScrollBox = InItemListScrollBox;
    RefreshItemList();
}

void UCreatorHUDWidget::SetItemListPanel(UBorder* InItemListPanel)
{
    if (!AcceptWidgetAssignment(InItemListPanel)) return;
    AssignedItemListPanel = InItemListPanel;
    RefreshItemList();
}

void UCreatorHUDWidget::SetStatusText(UTextBlock* InStatusText)
{
    if (!AcceptWidgetAssignment(InStatusText)) return;
    AssignedStatusText = InStatusText;
    RefreshStatus();
}

void UCreatorHUDWidget::SetPlacementText(UTextBlock* InPlacementText)
{
    if (!AcceptWidgetAssignment(InPlacementText)) return;
    AssignedPlacementText = InPlacementText;
    RefreshStatus();
}

void UCreatorHUDWidget::SetMessageText(UTextBlock* InMessageText)
{
    if (!AcceptWidgetAssignment(InMessageText)) return;
    AssignedMessageText = InMessageText;
    RefreshStatus();
}

void UCreatorHUDWidget::NativeConstruct()
{
    Super::NativeConstruct();
#if WITH_EDITOR
    if (IsDesignTime()) return;
#endif
    bHUDConstructed = true;
    RefreshManagerReference();
    BindManagerEvents();
    UpdatePlacementRegistration();

    RefreshStatus();
    RefreshToolbar();
    RefreshItemList();
}

void UCreatorHUDWidget::UpdatePlacementRegistration()
{
#if WITH_EDITOR
    if (!bHUDConstructed || IsDesignTime()) return;
#else
    if (!bHUDConstructed) return;
#endif
    UGameUpdateSubSystem* GameUpdate = UGameUpdateSubSystem::Get(this);
    if (!GameUpdate) return;
    if (!bShowStatusDetails || !AssignedPlacementText.IsValid())
    {
        GameUpdate->UnregisterUpdate(GameUpdateTickHandle);
        GameUpdateTickHandle = INDEX_NONE;
        PlacementRefreshElapsed = 0.f;
    }
    else if (GameUpdateTickHandle == INDEX_NONE)
    {
        GameUpdateTickHandle = GameUpdate->RegisterUpdate(
            this,
            [WeakThis = TWeakObjectPtr<UCreatorHUDWidget>(this)](const float DeltaSeconds)
            {
                if (UCreatorHUDWidget* StrongThis = WeakThis.Get())
                {
                    StrongThis->UpdateFromGameUpdate(DeltaSeconds);
                }
            },
            60);
    }
}

FReply UCreatorHUDWidget::NativeOnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent)
{
    if (!InKeyEvent.IsRepeat()
        && (InKeyEvent.GetKey() == EKeys::Escape || InKeyEvent.GetKey() == EKeys::Gamepad_FaceButton_Right))
    {
        if (UGameManagerSubSystem* Manager = GetGameManager(); IsValid(Manager) && Manager->IsItemListWindowOpen())
        {
            Manager->SetItemListWindowOpen(false);
            return FReply::Handled();
        }
    }
    return Super::NativeOnKeyDown(InGeometry, InKeyEvent);
}

void UCreatorHUDWidget::NativeDestruct()
{
    bHUDConstructed = false;
    ClearAllToolbarHoldProgress();
    if (UGameUpdateSubSystem* GameUpdate = UGameUpdateSubSystem::Get(this))
    {
        GameUpdate->UnregisterUpdate(GameUpdateTickHandle);
    }
    GameUpdateTickHandle = INDEX_NONE;

    UnbindManagerEvents();
    CachedGameManager = nullptr;
    PlacementRefreshElapsed = 0.f;
    ClearNativeInventory();
    NativeToolbarButtons.Empty();
    NativeToolbarSizes.Empty();
    NativeInventoryButtons.Empty();
    VisibleInventorySignature.Empty();
    Super::NativeDestruct();
}

void UCreatorHUDWidget::UpdateFromGameUpdate(float DeltaSeconds)
{
    if (!FMath::IsFinite(DeltaSeconds) || DeltaSeconds <= 0.f) return;
    if (!bShowStatusDetails || !IsVisible() || !IsValid(AssignedPlacementText.Get())
        || !AssignedPlacementText->IsVisible())
    {
        return;
    }

    PlacementRefreshElapsed += FMath::Max(DeltaSeconds, 0.f);
    const float Interval = FMath::Clamp(FMath::IsFinite(PlacementTextRefreshInterval) ? PlacementTextRefreshInterval : .1f, .05f, 1.f);
    if (PlacementRefreshElapsed < Interval) return;
    PlacementRefreshElapsed = FMath::Fmod(PlacementRefreshElapsed, Interval);
    // Coordinates update at 10 Hz by default; buttons/messages remain event driven.
    SetTextIfChanged(AssignedPlacementText.Get(), GetPlacementInfoText());
}

void UCreatorHUDWidget::RefreshManagerReference()
{
#if WITH_EDITOR
    if (IsDesignTime()) return;
#endif
    UnbindManagerEvents();
    CachedGameManager = UGameManagerSubSystem::FindGameManager(this);
    BindManagerEvents();
}

namespace CreatorHUDHitTest
{
    static bool IsScreenPosInsideWidget(const UWidget* Widget, const FVector2D& ScreenPosition, const float PadPx)
    {
        if (!IsValid(Widget) || !Widget->IsVisible() || !FMath::IsFinite(ScreenPosition.X) || !FMath::IsFinite(ScreenPosition.Y))
        {
            return false;
        }
        const FGeometry Geo = Widget->GetCachedGeometry();
        const FVector2D Size(Geo.GetLocalSize());
        if (Size.X <= 1.0f || Size.Y <= 1.0f)
        {
            return false;
        }
        const FVector2D Local(Geo.AbsoluteToLocal(FVector2f(ScreenPosition)));
        return Local.X >= -PadPx && Local.Y >= -PadPx && Local.X <= Size.X + PadPx && Local.Y <= Size.Y + PadPx;
    }
}

bool UCreatorHUDWidget::IsTouchInventoryButtonAtScreenPosition(const FVector2D& ScreenPosition) const
{
    if (!IsVisible() || !IsUsingNativeLayout())
    {
        return false;
    }
    return CreatorHUDHitTest::IsScreenPosInsideWidget(NativeTouchInventoryButton, ScreenPosition, 8.0f);
}

int32 UCreatorHUDWidget::HitTestToolbarSlotAtScreenPosition(const FVector2D& ScreenPosition) const
{
    if (!IsVisible() || !IsUsingNativeLayout())
    {
        return INDEX_NONE;
    }
    for (int32 Index = 0; Index < NativeToolbarButtons.Num(); ++Index)
    {
        if (CreatorHUDHitTest::IsScreenPosInsideWidget(NativeToolbarButtons[Index], ScreenPosition, 4.0f))
        {
            return Index;
        }
    }
    return INDEX_NONE;
}

bool UCreatorHUDWidget::HasItemInToolbarSlot(const int32 SlotIndex) const
{
    if (!NativeToolbarButtons.IsValidIndex(SlotIndex))
    {
        return false;
    }
    const UGameManagerSubSystem* Manager = GetGameManager();
    if (!IsValid(Manager))
    {
        return false;
    }
    const FToolbarItem Item = Manager->GetToolbarItemAtSlot(SlotIndex);
    return Item.Kind != EToolbarItemKind::None && !Item.ModelReference.IsEmpty();
}

void UCreatorHUDWidget::SetToolbarSlotHoldProgress(const int32 SlotIndex, const float Progress01)
{
    const float Clamped = FMath::IsFinite(Progress01) ? FMath::Clamp(Progress01, 0.0f, 1.0f) : 0.0f;
    for (int32 Index = 0; Index < NativeToolbarButtons.Num(); ++Index)
    {
        if (UMenuButtonWidget* Button = NativeToolbarButtons[Index]; IsValid(Button))
        {
            Button->SetHoldProgress(Index == SlotIndex ? Clamped : 0.0f);
        }
    }
}

void UCreatorHUDWidget::ClearAllToolbarHoldProgress()
{
    for (UMenuButtonWidget* Button : NativeToolbarButtons)
    {
        if (IsValid(Button))
        {
            Button->SetHoldProgress(0.0f);
        }
    }
}

bool UCreatorHUDWidget::DropToolbarSlotFromUI(const int32 SlotIndex)
{
    ClearAllToolbarHoldProgress();
    if (!NativeToolbarButtons.IsValidIndex(SlotIndex))
    {
        return false;
    }
    UGameManagerSubSystem* Manager = GetGameManager();
    if (!IsValid(Manager))
    {
        return false;
    }
    Manager->SelectToolbarSlot(SlotIndex);
    return Manager->ThrowAwaySelectedToolbarItem();
}

void UCreatorHUDWidget::RefreshToolbar()
{
    if (!IsUsingNativeLayout()) return;
    BuildToolbarButtons();
    UGameManagerSubSystem* Manager = GetGameManager();
    const bool bAiming = IsValid(Manager) && Manager->IsPlacementAimActive();
    const UGameSettings* Settings = IsValid(Manager) ? Manager->GetGameSettings() : nullptr;
    const bool bTouchMode = IsValid(Settings) && Settings->bEnableTouchInterface;
    const bool bInventoryOpen = IsValid(Manager) && Manager->IsItemListWindowOpen();

    if (IsValid(NativeAimCrosshair))
    {
        const ESlateVisibility CrossVis = bAiming ? ESlateVisibility::HitTestInvisible : ESlateVisibility::Collapsed;
        if (NativeAimCrosshair->GetVisibility() != CrossVis)
        {
            NativeAimCrosshair->SetVisibility(CrossVis);
        }
    }

    if (IsValid(NativeTouchInventoryButton))
    {
        NativeTouchInventoryButton->SetIsFocusable(false);
        NativeTouchInventoryButton->SetVisibility(bTouchMode ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
        NativeTouchInventoryButton->SetInstantTouchClickMode(bTouchMode);
    }
    if (IsValid(NativeTouchInventorySize))
    {
        const float SlotExtent = GetToolbarSlotExtent();
        NativeTouchInventorySize->SetWidthOverride(SlotExtent);
        NativeTouchInventorySize->SetHeightOverride(SlotExtent);
        const ESlateVisibility InvVis = bTouchMode ? ESlateVisibility::Visible : ESlateVisibility::Collapsed;
        if (NativeTouchInventorySize->GetVisibility() != InvVis)
        {
            NativeTouchInventorySize->SetVisibility(InvVis);
        }
    }

    if (IsValid(NativeToolbarPanel))
    {
        const FLinearColor AimPanelHighlight(0.88f, 0.50f, 0.12f, 0.92f);
        V3DHUDStyle::ApplyPanelStyle(*NativeToolbarPanel, bAiming ? AimPanelHighlight : PanelColor, FVector4(10.f, 10.f, 10.f, 10.f), FLinearColor::Transparent, 0.f);
        NativeToolbarPanel->SetVisibility(bTouchMode ? ESlateVisibility::Visible : ESlateVisibility::SelfHitTestInvisible);
        if (UCanvasPanelSlot* ToolbarPanelSlot = Cast<UCanvasPanelSlot>(NativeToolbarPanel->Slot))
        {
            const float SlotExtent = GetToolbarSlotExtent();
            const float SlotCount = bTouchMode ? 8.f : 7.f;
            const float ExtraGap = bTouchMode ? 6.f : 0.f;
            ToolbarPanelSlot->SetSize(FVector2D(SlotCount * (SlotExtent + 6.f) + 12.f + ExtraGap, SlotExtent + 18.f));
        }
    }

    const FLinearColor AimSelectedSlotColor(0.96f, 0.62f, 0.14f, 1.0f);
    for (int32 Index = 0; Index < NativeToolbarButtons.Num(); ++Index)
    {
        UMenuButtonWidget* Button = NativeToolbarButtons[Index];
        if (!Button) continue;
        Button->SetIsFocusable(false);
        Button->SetVisibility((bTouchMode || bInventoryOpen) ? ESlateVisibility::Visible : ESlateVisibility::SelfHitTestInvisible);
        Button->SetDragDropEnabled(bInventoryOpen);
        Button->SetLongPressEnabled(bTouchMode && !bInventoryOpen, 0.50f);
        Button->SetInstantTouchClickMode(bTouchMode && !bInventoryOpen);
        const FToolbarItem Item = Manager ? Manager->GetToolbarItemAtSlot(Index) : FToolbarItem();
        UTexture2D* IconTex = Manager ? Manager->GetItemIconTexture(Item) : nullptr;
        const int32 SurvivalCount = (Manager && !Item.ModelReference.IsEmpty())
            ? Manager->GetSurvivalItemCountForReference(Item.ModelReference) : 0;
        const bool bShowCount = (Manager && Manager->GetPlayMode() == EPlayMode::RealLife && SurvivalCount > 0);
        FString Label;
        if (Item.DisplayName.IsEmpty())
        {
            Label = FString::FromInt(Index + 1);
        }
        else if (IsValid(IconTex))
        {
            Label = bShowCount
                ? FString::Printf(TEXT("%d x%d"), Index + 1, SurvivalCount)
                : FString::FromInt(Index + 1);
        }
        else
        {
            Label = bShowCount
                ? FString::Printf(TEXT("%d\n%s x%d"), Index + 1, *Item.DisplayName.Left(3), SurvivalCount)
                : FString::Printf(TEXT("%d\n%s"), Index + 1, *Item.DisplayName.Left(3));
        }
        Button->SetIconTexture(IconTex, true);
        if (Button->GetDisplayLabel() != Label) Button->ConfigureButton(FString::Printf(TEXT("Toolbar:%d"), Index), Label);
        Button->SetToolTipText(FText::FromString(Item.DisplayName.IsEmpty()
            ? FString::Printf(TEXT("%d: Empty (I: items)"), Index + 1)
            : (bShowCount
                ? FString::Printf(TEXT("%d: %s (x%d)"), Index + 1, *Item.DisplayName, SurvivalCount)
                : FString::Printf(TEXT("%d: %s"), Index + 1, *Item.DisplayName))));
        const bool bSelected = Manager && Manager->GetSelectedToolbarSlotIndex() == Index;
        const FLinearColor NormalSelectedColor(0.18f, 0.48f, 0.96f, 1.0f);
        const FLinearColor SlotColor = bSelected
            ? (bAiming ? AimSelectedSlotColor : NormalSelectedColor)
            : ButtonColor;
        const FLinearColor SlotTextColor = bSelected
            ? FLinearColor(0.99f, 0.995f, 1.0f, 1.0f)
            : TextColor;
        const FLinearColor RingColor = bAiming
            ? FLinearColor(1.0f, 0.94f, 0.72f, 1.0f)
            : FLinearColor(0.95f, 0.98f, 1.0f, 1.0f);
        if (!Button->BackgroundColor.Equals(SlotColor) || !Button->TextColor.Equals(SlotTextColor))
        {
            Button->ApplyButtonTheme(SlotTextColor, SlotColor, HoveredButtonTint,
                FMath::Clamp(BodyFontSize, 10, 12), GetToolbarSlotExtent());
        }
        Button->SetHighlightRing(bSelected, RingColor, 2.5f);
        const FVector2D TargetScale = bSelected ? FVector2D(1.07f, 1.07f) : FVector2D(1.0f, 1.0f);
        if (!Button->GetRenderTransform().Scale.Equals(TargetScale, 0.001f))
        {
            Button->SetRenderScale(TargetScale);
        }
    }
}

void UCreatorHUDWidget::RefreshItemList()
{
    UGameManagerSubSystem* Manager = GetGameManager();
#if WITH_EDITOR
    const bool bOpen = IsDesignTime() || (Manager && Manager->IsItemListWindowOpen());
#else
    const bool bOpen = (Manager && Manager->IsItemListWindowOpen());
#endif

    if (UWidget* const ItemListPanel = AssignedItemListPanel.Get(); IsValid(ItemListPanel))
    {
        const ESlateVisibility NewVisibility = bOpen ? ESlateVisibility::Visible : ESlateVisibility::Collapsed;
        // Resolve the weak widget once so every access in this game-thread call observes one object.
        if (ItemListPanel->GetVisibility() != NewVisibility)
        {
            ItemListPanel->SetVisibility(NewVisibility);
        }
    }
    if (!IsUsingNativeLayout() || !NativeItemGrid || !bOpen) return;

    const bool bIsCreativeMode = !Manager || Manager->GetPlayMode() == EPlayMode::Creator;
    const bool bUseSurvivalTab = !bIsCreativeMode || bShowingSurvivalInventoryTab;
    if (IsValid(NativeCreativeTabButton))
    {
        NativeCreativeTabButton->SetVisibility(bIsCreativeMode ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
        NativeCreativeTabButton->SetIsEnabled(bUseSurvivalTab);
    }
    if (IsValid(NativeSurvivalTabButton))
    {
        NativeSurvivalTabButton->SetVisibility(ESlateVisibility::Visible);
        NativeSurvivalTabButton->SetIsEnabled(!bUseSurvivalTab);
    }
    if (IsValid(NativeInventoryTitle))
    {
        NativeInventoryTitle->SetText(bUseSurvivalTab
            ? NSLOCTEXT("CreatorHUD", "SurvivalBrowser", "Survival Inventory")
            : NSLOCTEXT("CreatorHUD", "CreativeBrowser", "Creative Catalog"));
    }

#if WITH_EDITOR
    const int32 Total = Manager
        ? (bUseSurvivalTab ? Manager->GetSurvivalInventorySlotCount() : Manager->GetAvailableItemCount())
        : (IsDesignTime() ? 12 : 0);
#else
    const int32 Total = Manager
        ? (bUseSurvivalTab ? Manager->GetSurvivalInventorySlotCount() : Manager->GetAvailableItemCount())
        : 0;
#endif
    const float TileExtent = 88.f;
    const int32 AutoColumns = FMath::Clamp(FMath::FloorToInt((PanelSize.X - 72.0) / (TileExtent + 6.0)), 4, 10);
    const int32 Columns = FMath::Max(AutoColumns, FMath::Clamp(ItemColumns, 1, 10));
    const int32 PageSize = FMath::Clamp(FMath::Max(ItemsPerPage, Columns * 5), 16, 128);
    const int32 Pages = FMath::Max(1, FMath::DivideAndRoundUp(Total, PageSize));
    CurrentItemPage = FMath::Clamp(CurrentItemPage, 0, Pages - 1);
    NativePageText->SetText(FText::FromString(FString::Printf(TEXT("Page %d / %d   (%d %s)"),
        CurrentItemPage + 1, Pages, Total, bUseSurvivalTab ? TEXT("slots") : TEXT("items"))));
    NativePreviousPage->SetIsEnabled(CurrentItemPage > 0);
    NativeNextPage->SetIsEnabled(CurrentItemPage + 1 < Pages);

    struct FInventoryTileEntry
    {
        FString ActionKey;
        FString Label;
        FString Tooltip;
        UTexture2D* Icon = nullptr;
        bool bEnabled = true;
    };

    TArray<FString> Signature;
    Signature.Add(FString::Printf(TEXT("%d:%d:%d:%d:%d"), bUseSurvivalTab ? 1 : 0, Total, CurrentItemPage, PageSize, Columns));
    const int32 Begin = CurrentItemPage * PageSize;
    const int32 End = FMath::Min(Begin + PageSize, Total);
    TArray<FInventoryTileEntry> Entries;
    Entries.Reserve(End - Begin);
    for (int32 Index = Begin; Index < End; ++Index)
    {
        FInventoryTileEntry Entry;
        if (bUseSurvivalTab && Manager)
        {
            int32 StackCount = 0;
            const FToolbarItem Item = Manager->GetSurvivalInventoryItemAtSlot(Index, StackCount);
            Entry.ActionKey = FString::Printf(TEXT("SurvivalItem:%d"), Index);
            if (StackCount > 0 && Item.Kind != EToolbarItemKind::None)
            {
                Entry.Icon = Manager->GetItemIconTexture(Item);
                Entry.Label = StackCount > 1
                    ? FString::Printf(TEXT("%s x%d"), *Item.DisplayName, StackCount)
                    : Item.DisplayName;
                Entry.Tooltip = FString::Printf(TEXT("%s (x%d)"), *Item.DisplayName, StackCount);
                Entry.bEnabled = true;
            }
            else
            {
                Entry.Label = FString::Printf(TEXT("Empty %d"), Index + 1);
                Entry.Tooltip = TEXT("Empty survival slot");
                Entry.bEnabled = false;
            }
            Signature.Add(FString::Printf(TEXT("S:%d:%d:%s:%p"), int32(Item.Kind), StackCount, *Item.ModelReference, Entry.Icon));
        }
        else
        {
            const FToolbarItem Item = Manager ? Manager->GetAvailableItemAtIndex(Index) : FToolbarItem();
            Entry.ActionKey = FString::Printf(TEXT("Item:%d"), Index);
            Entry.Icon = Manager ? Manager->GetItemIconTexture(Item) : nullptr;
            Entry.Label = Manager ? Item.DisplayName : FString::Printf(TEXT("Preview item %d"), Index + 1);
            Entry.Tooltip = Entry.Label;
            Entry.bEnabled = true;
            Signature.Add(FString::Printf(TEXT("C:%d:%s:%s:%p"), int32(Item.Kind), *Entry.Label, *Item.ModelReference, Entry.Icon));
        }
        Entries.Add(MoveTemp(Entry));
    }
    if (Signature == VisibleInventorySignature) return;
    ClearNativeInventory();
    VisibleInventorySignature = MoveTemp(Signature);
    // Compact square grid laid out sequentially from top-left with tight uniform spacing.
    NativeItemGrid->SetSlotPadding(FMargin(3.0f));
    NativeItemGrid->SetMinDesiredSlotWidth(TileExtent);
    NativeItemGrid->SetMinDesiredSlotHeight(TileExtent);
    const UGameSettings* GridSettings = IsValid(Manager) ? Manager->GetGameSettings() : nullptr;
    const bool bTouchModeForGrid = IsValid(GridSettings) && GridSettings->bEnableTouchInterface;
    for (int32 LocalIndex = 0; LocalIndex < Entries.Num(); ++LocalIndex)
    {
        const FInventoryTileEntry& Entry = Entries[LocalIndex];
        UMenuButtonWidget* Button = Cast<UMenuButtonWidget>(UUserWidget::CreateWidgetInstance(*this, UMenuButtonWidget::StaticClass(), NAME_None));
        if (!Button) continue;
        Button->ButtonMinSize = FVector2D(TileExtent, TileExtent);
        Button->ContentPadding = FMargin(2.0f);
        Button->FontObject = FontObject;
        Button->FontOutlineSize = FontOutlineSize;
        Button->ApplyButtonTheme(TextColor, ButtonColor, HoveredButtonTint, FMath::Clamp(BodyFontSize - 6, 10, 13), TileExtent);
        Button->SetIconTexture(Entry.Icon, true);
        Button->ConfigureButton(Entry.ActionKey, Entry.Label);
        Button->SetClipping(EWidgetClipping::ClipToBounds);
        Button->SetToolTipText(FText::FromString(Entry.Tooltip));
        Button->SetIsEnabled(Entry.bEnabled);
        Button->SetDragDropEnabled(true);
        Button->OnButtonClicked.AddUniqueDynamic(this, &UCreatorHUDWidget::HandleNativeAction);
        Button->OnButtonDropped.AddUniqueDynamic(this, &UCreatorHUDWidget::HandleNativeDrop);
        if (bUseSurvivalTab && Entry.bEnabled)
        {
            Button->SetLongPressEnabled(bTouchModeForGrid, 0.50f);
            Button->OnButtonLongPressed.AddUniqueDynamic(this, &UCreatorHUDWidget::HandleNativeLongPress);
        }

        USizeBox* SquareBox = WidgetTree->ConstructWidget<USizeBox>();
        if (SquareBox)
        {
            SquareBox->SetWidthOverride(TileExtent);
            SquareBox->SetHeightOverride(TileExtent);
            SquareBox->AddChild(Button);
            if (UUniformGridSlot* GridSlot = NativeItemGrid->AddChildToUniformGrid(SquareBox, LocalIndex / Columns, LocalIndex % Columns))
            {
                GridSlot->SetHorizontalAlignment(HAlign_Left);
                GridSlot->SetVerticalAlignment(VAlign_Top);
            }
        }
        else if (UUniformGridSlot* GridSlot = NativeItemGrid->AddChildToUniformGrid(Button, LocalIndex / Columns, LocalIndex % Columns))
        {
            GridSlot->SetHorizontalAlignment(HAlign_Left);
            GridSlot->SetVerticalAlignment(VAlign_Top);
        }
        NativeInventoryButtons.Add(Button);
    }
    if (NativeItemsScroll) NativeItemsScroll->ScrollToStart();
}

void UCreatorHUDWidget::RefreshStatus()
{
    ApplyStatusVisibility();
    UpdatePlacementRegistration();
#if WITH_EDITOR
    if (IsDesignTime()) return;
#endif
    if (bShowStatusDetails && IsValid(AssignedStatusText.Get()))
    {
        SetTextIfChanged(AssignedStatusText.Get(), GetStatusText());
    }
    if (bShowStatusDetails && IsValid(AssignedPlacementText.Get()))
    {
        SetTextIfChanged(AssignedPlacementText.Get(), GetPlacementInfoText());
    }
    if (bShowStatusDetails && IsValid(AssignedMessageText.Get()))
    {
        SetTextIfChanged(AssignedMessageText.Get(), GetMessageText());
    }
    if (UWidget* const ItemListPanel = AssignedItemListPanel.Get(); IsValid(ItemListPanel))
    {
        const UGameManagerSubSystem* Manager = GetGameManager();
        const ESlateVisibility NewVisibility =
            IsValid(Manager) && Manager->IsItemListWindowOpen()
                ? ESlateVisibility::Visible
                : ESlateVisibility::Collapsed;
        // Resolve the weak widget once so every access in this game-thread call observes one object.
        if (ItemListPanel->GetVisibility() != NewVisibility)
        {
            ItemListPanel->SetVisibility(NewVisibility);
        }
    }
}

void UCreatorHUDWidget::ApplyStatusVisibility()
{
    const ESlateVisibility TextVisibility = bShowStatusDetails
        ? ESlateVisibility::HitTestInvisible : ESlateVisibility::Collapsed;
    if (NativeStatusPanel) NativeStatusPanel->SetVisibility(TextVisibility);
    if (UTextBlock* Text = AssignedStatusText.Get()) Text->SetVisibility(TextVisibility);
    if (UTextBlock* Text = AssignedPlacementText.Get()) Text->SetVisibility(TextVisibility);
    if (UTextBlock* Text = AssignedMessageText.Get()) Text->SetVisibility(TextVisibility);
}

void UCreatorHUDWidget::SelectToolbarSlotFromUI(int32 SlotIndex)
{
    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        Manager->SelectToolbarSlot(SlotIndex);
    }
}

void UCreatorHUDWidget::SelectAvailableItemFromUI(int32 AvailableItemIndex)
{
    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        Manager->SelectAvailableItemForCurrentToolbarSlot(AvailableItemIndex, true);
    }
}

void UCreatorHUDWidget::ToggleItemListFromUI()
{
    if (APlayerCharacterController* PC = Cast<APlayerCharacterController>(GetOwningPlayer()))
    {
        PC->Input_ToggleItemListPressed();
        return;
    }
    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        Manager->ToggleItemListWindow();
    }
}

void UCreatorHUDWidget::SaveSceneFromUI()
{
    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        Manager->SaveScene();
    }
}

void UCreatorHUDWidget::BuildActiveProjectArchiveFromUI()
{
    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        Manager->BuildActiveProjectArchive();
    }
}

void UCreatorHUDWidget::ToggleSnapFromUI()
{
    if (UGameManagerSubSystem* Manager = GetGameManager())
    {
        Manager->ToggleSnap();
    }
}

void UCreatorHUDWidget::HandleStateChanged()
{
    RefreshToolbar();
    RefreshItemList();
    RefreshStatus();
}

void UCreatorHUDWidget::HandleMessageChanged(const FString& Message)
{
    if (bShowStatusDetails) SetTextIfChanged(AssignedMessageText.Get(), FText::FromString(Message));
}

void UCreatorHUDWidget::HandleToolbarChanged()
{
    RefreshToolbar();
    RefreshItemList();
    RefreshStatus();
}

void UCreatorHUDWidget::HandleItemListWindowChanged(bool bOpen)
{
    RefreshItemList();
    RefreshStatus();
}

FText UCreatorHUDWidget::GetStatusText() const
{
    const UGameManagerSubSystem* Manager = GetGameManager();
    if (!IsValid(Manager))
    {
        return FText::FromString(TEXT("GameManager unavailable"));
    }

    const FToolbarItem SelectedItem = Manager->GetSelectedToolbarItem();
    const FString ModeText = Manager->GetPlayMode() == EPlayMode::Creator
        ? TEXT("Creator")
        : TEXT("RealLife");

    return FText::FromString(FString::Printf(
        TEXT("%s MODE\nSlot %d / %d\nItem: %s\nKind: %s\nTool: %d"),
        *ModeText,
        Manager->GetSelectedToolbarSlotIndex() + 1,
        Manager->GetToolbarSlotCount(),
        *SelectedItem.DisplayName,
        *MakeKindLabel(SelectedItem.Kind),
        static_cast<int32>(Manager->GetCurrentToolMode())));
}

FText UCreatorHUDWidget::GetPlacementInfoText() const
{
    const UGameManagerSubSystem* Manager = GetGameManager();
    if (!IsValid(Manager))
    {
        return FText::FromString(TEXT("Placement: NONE"));
    }

    const FVector Location = Manager->GetCurrentCrosshairWorldLocation();
    const FString PlacementMode = Manager->HasCrosshairPlacementLocation()
        ? (Manager->IsCrosshairFreeSpacePlacement() ? TEXT("AIR") : TEXT("SURFACE"))
        : TEXT("NONE");
    const FString SnapText = Manager->IsSnapEnabled() ? TEXT("ON") : TEXT("OFF");

    return FText::FromString(FString::Printf(
        TEXT("X %.0f  Y %.0f  Z %.0f\nPlacement: %s\nSnap: %s (%.0f cm)"),
        Location.X,
        Location.Y,
        Location.Z,
        *PlacementMode,
        *SnapText,
        Manager->GetGridSize()));
}

FText UCreatorHUDWidget::GetMessageText() const
{
    const UGameManagerSubSystem* Manager = GetGameManager();
    if (!IsValid(Manager))
    {
        return FText::GetEmpty();
    }

    return FText::FromString(Manager->GetLastMessage());
}

UGameManagerSubSystem* UCreatorHUDWidget::GetGameManager() const
{
#if WITH_EDITOR
    if (IsDesignTime() || IsTemplate() || !GetWorld()) return nullptr;
#else
    if (IsTemplate() || !GetWorld()) return nullptr;
#endif
    if (IsValid(CachedGameManager))
    {
        return CachedGameManager.Get();
    }

    CachedGameManager = UGameManagerSubSystem::FindGameManager(this);
    return CachedGameManager.Get();
}

void UCreatorHUDWidget::BindManagerEvents()
{
    if (bGameplayEventsBound)
    {
        return;
    }

    UGameManagerSubSystem* Manager = GetGameManager();
    if (!IsValid(Manager))
    {
        return;
    }

    Manager->OnStateChanged.AddDynamic(this, &UCreatorHUDWidget::HandleStateChanged);
    Manager->OnMessageChanged.AddDynamic(this, &UCreatorHUDWidget::HandleMessageChanged);
    Manager->OnToolbarChanged.AddDynamic(this, &UCreatorHUDWidget::HandleToolbarChanged);
    Manager->OnItemListWindowChanged.AddDynamic(this, &UCreatorHUDWidget::HandleItemListWindowChanged);
    bGameplayEventsBound = true;
}

void UCreatorHUDWidget::UnbindManagerEvents()
{
    if (!bGameplayEventsBound)
    {
        return;
    }

    if (IsValid(CachedGameManager))
    {
        CachedGameManager->OnStateChanged.RemoveDynamic(this, &UCreatorHUDWidget::HandleStateChanged);
        CachedGameManager->OnMessageChanged.RemoveDynamic(this, &UCreatorHUDWidget::HandleMessageChanged);
        CachedGameManager->OnToolbarChanged.RemoveDynamic(this, &UCreatorHUDWidget::HandleToolbarChanged);
        CachedGameManager->OnItemListWindowChanged.RemoveDynamic(this, &UCreatorHUDWidget::HandleItemListWindowChanged);
    }

    bGameplayEventsBound = false;
}
