// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#include "UI/HUDStyle.h"
#include "Components/Border.h"
#include "Components/ScrollBox.h"
#include "UI/WidgetStyleSafety.h"
#include "System/GameManagerSubSystem.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/V3DSimulatorGameInstance.h"
#include "Setting/GameSettings.h"
#include "Components/TextBlock.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "Brushes/SlateColorBrush.h"

namespace
{

    FSlateBrush MakeOutlinedBoxBrush(const FLinearColor& FillColor, const FLinearColor& OutlineColor,
        const float CornerRadius = 5.f, const float OutlineWidth = 2.f)
    {
        FSlateBrush Brush = FSlateColorBrush(FillColor);
        Brush.DrawAs = ESlateBrushDrawType::RoundedBox;
        Brush.OutlineSettings.CornerRadii = FVector4(CornerRadius, CornerRadius, CornerRadius, CornerRadius);
        Brush.OutlineSettings.RoundingType = ESlateBrushRoundingType::FixedRadius;
        Brush.OutlineSettings.Color = FSlateColor(OutlineColor);
        Brush.OutlineSettings.Width = OutlineWidth;
        return Brush;
    }
}

UObject* V3DHUDStyle::FindFontForConstructor()
{
    // Fonts are resolved lazily from UV3DSimulatorAssetRegistry::MainUIFont at runtime
    // so widget CDO constructors never hardcode asset paths.
    return nullptr;
}

UObject* V3DHUDStyle::FindFontRuntime()
{
    if (GEngine)
    {
        for (const FWorldContext& Context : GEngine->GetWorldContexts())
        {
            if (UWorld* World = Context.World())
            {
                if (const UV3DSimulatorAssetRegistry* Registry =
                    UV3DSimulatorGameInstance::GetAssetRegistryFromContext(World))
                {
                    if (UFont* Font = Registry->ResolveMainUIFont())
                    {
                        return Font;
                    }
                }
            }
        }
    }
    if (const UV3DSimulatorAssetRegistry* DefaultRegistry = GetDefault<UV3DSimulatorAssetRegistry>())
    {
        return DefaultRegistry->ResolveMainUIFont();
    }
    return nullptr;
}

void V3DHUDStyle::ApplyFont(FSlateFontInfo& Font, UObject* FontObject, int32 Size, int32 OutlineSize)
{
    (void)OutlineSize;
    if (FontObject)
    {
        Font.FontObject = FontObject;
        Font.TypefaceFontName = TEXT("Default");
    }
    Font.Size = FMath::Clamp(Size, 8, 144);
    Font.OutlineSettings.OutlineSize = 0;
    Font.OutlineSettings.OutlineColor = FLinearColor::Transparent;
}

void V3DHUDStyle::ApplyFontWithWeight(FSlateFontInfo& Font, UObject* FontObject, int32 Size, bool bBold,
    const FLinearColor& FauxBoldColor)
{
    const int32 ClampedSize = FMath::Clamp(Size, 8, 144);
    Font.Size = ClampedSize;
    Font.OutlineSettings.OutlineSize = 0;
    Font.OutlineSettings.OutlineColor = FLinearColor::Transparent;

    if (!FontObject)
    {
        Font.TypefaceFontName = bBold ? TEXT("Bold") : TEXT("Regular");
        return;
    }

    Font.FontObject = FontObject;
    FName SelectedTypeface = TEXT("Default");
    bool bMatchedExplicitBold = false;

    if (const UFont* FontAsset = Cast<UFont>(FontObject))
    {
        if (const FCompositeFont* Composite = FontAsset->GetCompositeFont())
        {
            for (const FTypefaceEntry& Entry : Composite->DefaultTypeface.Fonts)
            {
                const FString NameStr = Entry.Name.ToString();
                if (bBold)
                {
                    if (NameStr.Equals(TEXT("Bold"), ESearchCase::IgnoreCase))
                    {
                        SelectedTypeface = Entry.Name;
                        bMatchedExplicitBold = true;
                        break;
                    }
                    if (!bMatchedExplicitBold && NameStr.Contains(TEXT("Bold"), ESearchCase::IgnoreCase))
                    {
                        SelectedTypeface = Entry.Name;
                        bMatchedExplicitBold = true;
                    }
                }
                else
                {
                    if (NameStr.Equals(TEXT("Regular"), ESearchCase::IgnoreCase)
                        || NameStr.Equals(TEXT("Normal"), ESearchCase::IgnoreCase))
                    {
                        SelectedTypeface = Entry.Name;
                        break;
                    }
                }
            }
        }
    }

    Font.TypefaceFontName = SelectedTypeface;
    // If FT_Pretendard is single-weight without a separate Bold typeface entry, apply a crisp
    // same-color outline so "V3D" remains visually bold next to regular "Simulator".
    if (bBold && !bMatchedExplicitBold && FauxBoldColor.A > 0.01f)
    {
        Font.OutlineSettings.OutlineSize = FMath::Clamp(FMath::RoundToInt(ClampedSize * 0.022f), 1, 3);
        Font.OutlineSettings.OutlineColor = FauxBoldColor;
        Font.OutlineSettings.bSeparateFillAlpha = false;
    }
}

void V3DHUDStyle::ApplyButton(UButton& Button, const FLinearColor& Color, const FLinearColor& HoverTint)
{
    FButtonStyle Style = Button.GetStyle();
    const FLinearColor PressedColor(Color.R * 0.84f, Color.G * 0.84f, Color.B * 0.84f, Color.A);
    const FLinearColor DisabledColor(Color.R * 0.55f, Color.G * 0.55f, Color.B * 0.55f, Color.A * 0.65f);
    constexpr float Radius = 6.f;
    Style.Normal = MakeOutlinedBoxBrush(Color, FLinearColor::Transparent, Radius, 0.f);
    Style.Hovered = MakeOutlinedBoxBrush(HoverTint, FLinearColor::Transparent, Radius, 0.f);
    Style.Pressed = MakeOutlinedBoxBrush(PressedColor, FLinearColor::Transparent, Radius, 0.f);
    Style.Disabled = MakeOutlinedBoxBrush(DisabledColor, FLinearColor::Transparent, Radius, 0.f);
    Style.NormalPadding = Style.PressedPadding = FMargin(0.f);
    V3DWidgetStyle::SetOwnedStyle(Button, Style);
    Button.SetBackgroundColor(FLinearColor::White);
    Button.SetColorAndOpacity(FLinearColor::White);
}

bool V3DHUDStyle::IsDarkMode(const UObject* WorldContext)
{
    if (const UGameManagerSubSystem* Manager = UGameManagerSubSystem::FindGameManager(WorldContext))
    {
        if (const UGameSettings* Settings = Manager->GetGameSettings())
        {
            return Settings->bEditorDarkMode;
        }
    }
    return false;
}

V3DHUDStyle::FAuthoringPalette V3DHUDStyle::GetAuthoringPalette(const bool bDarkMode)
{
    if (bDarkMode)
    {
        return {
            AuthoringDark::Background,
            AuthoringDark::Panel,
            AuthoringDark::Input,
            AuthoringDark::Button,
            AuthoringDark::Hover,
            AuthoringDark::Pressed,
            AuthoringDark::Selection,
            AuthoringDark::Text,
            AuthoringDark::Muted,
            AuthoringDark::ModalScrim
        };
    }
    return {
        Authoring::Background,
        Authoring::Panel,
        Authoring::Input,
        Authoring::Button,
        Authoring::Hover,
        Authoring::Pressed,
        Authoring::Selection,
        Authoring::Text,
        Authoring::Muted,
        Authoring::ModalScrim
    };
}

void V3DHUDStyle::ApplyAuthoringRows(FTableRowStyle& Style, const bool bDarkMode)
{
    const FAuthoringPalette Palette = GetAuthoringPalette(bDarkMode);
    Style.EvenRowBackgroundBrush = FSlateColorBrush(Palette.Input);
    Style.OddRowBackgroundBrush = FSlateColorBrush(Palette.Background);
    Style.EvenRowBackgroundHoveredBrush = Style.OddRowBackgroundHoveredBrush = FSlateColorBrush(Palette.Hover);
    Style.ActiveBrush = Style.InactiveBrush = FSlateColorBrush(Palette.Selection);
    Style.ActiveHoveredBrush = Style.InactiveHoveredBrush = FSlateColorBrush(Palette.Hover);
    Style.TextColor = Style.SelectedTextColor = FSlateColor(Palette.Text);
}

void V3DHUDStyle::ApplyEditableTextBox(UEditableTextBox& TextBox, const FAuthoringPalette& Palette,
    UObject* FontObject, int32 FontSize, int32 OutlineSize)
{
    FEditableTextBoxStyle Style = TextBox.GetWidgetStyle();
    ApplyFont(Style.TextStyle.Font, FontObject, FontSize, OutlineSize);
    Style.TextStyle.ColorAndOpacity = FSlateColor(Palette.Text);
    Style.BackgroundImageNormal = MakeOutlinedBoxBrush(Palette.Input, FLinearColor::Transparent, 6.f, 0.f);
    Style.BackgroundImageHovered = MakeOutlinedBoxBrush(Palette.Hover, FLinearColor::Transparent, 6.f, 0.f);
    Style.BackgroundImageFocused = MakeOutlinedBoxBrush(Palette.Hover, FLinearColor::Transparent, 6.f, 0.f);
    Style.BackgroundImageReadOnly = MakeOutlinedBoxBrush(Palette.Panel, FLinearColor::Transparent, 6.f, 0.f);
    Style.ForegroundColor = FSlateColor(Palette.Text);
    Style.FocusedForegroundColor = FSlateColor(Palette.Text);
    Style.ReadOnlyForegroundColor = FSlateColor(Palette.Muted);
    V3DWidgetStyle::SetOwnedStyle(TextBox, Style);
    TextBox.SetForegroundColor(Palette.Text);
}

void V3DHUDStyle::ApplyComboBox(UComboBoxString& Combo, const FAuthoringPalette& Palette, const bool bDarkMode)
{
    FComboBoxStyle Style = Combo.GetWidgetStyle();
    Style.ComboButtonStyle.ButtonStyle.Normal = MakeOutlinedBoxBrush(Palette.Button, FLinearColor::Transparent, 6.f, 0.f);
    Style.ComboButtonStyle.ButtonStyle.Hovered = MakeOutlinedBoxBrush(Palette.Hover, FLinearColor::Transparent, 6.f, 0.f);
    Style.ComboButtonStyle.ButtonStyle.Pressed = MakeOutlinedBoxBrush(Palette.Pressed, FLinearColor::Transparent, 6.f, 0.f);
    Style.ComboButtonStyle.MenuBorderBrush = MakeOutlinedBoxBrush(Palette.Panel, FLinearColor::Transparent, 8.f, 0.f);
    Style.ComboButtonStyle.DownArrowImage.TintColor = FSlateColor(Palette.Text);
    V3DWidgetStyle::SetOwnedStyle(Combo, Style);
    FTableRowStyle Item = Combo.GetItemStyle();
    ApplyAuthoringRows(Item, bDarkMode);
    V3DWidgetStyle::SetOwnedItemStyle(Combo, Item);
}

void V3DHUDStyle::ApplyCheckBox(UCheckBox& CheckBox, const FAuthoringPalette& Palette,
    UObject* FontObject, int32 FontSize, int32 OutlineSize)
{
    const bool bDarkPalette = Palette.Background.R < 0.25f;
    const FLinearColor UncheckedFill = Palette.Input;
    const FLinearColor UncheckedHover = Palette.Hover;
    const FLinearColor UncheckedBorder = bDarkPalette
        ? FLinearColor(0.42f, 0.48f, 0.60f, 1.f)
        : FLinearColor(0.45f, 0.54f, 0.66f, 1.f);

    const FLinearColor CheckedFill = bDarkPalette
        ? FLinearColor(0.16f, 0.46f, 0.84f, 1.f)
        : FLinearColor(0.14f, 0.44f, 0.82f, 1.f);
    const FLinearColor CheckedHover = bDarkPalette
        ? FLinearColor(0.24f, 0.56f, 0.94f, 1.f)
        : FLinearColor(0.22f, 0.53f, 0.92f, 1.f);
    const FLinearColor CheckedPressed = bDarkPalette
        ? FLinearColor(0.11f, 0.35f, 0.68f, 1.f)
        : FLinearColor(0.10f, 0.34f, 0.66f, 1.f);
    const FLinearColor CheckedBorder = bDarkPalette
        ? FLinearColor(0.55f, 0.80f, 1.0f, 1.f)
        : FLinearColor(0.08f, 0.28f, 0.58f, 1.f);
    const FLinearColor CheckedText(0.98f, 0.99f, 1.0f, 1.f);

    FCheckBoxStyle Style = CheckBox.GetWidgetStyle();
    Style.CheckBoxType = ESlateCheckBoxType::ToggleButton;
    (void)UncheckedBorder;
    (void)CheckedBorder;
    Style.UncheckedImage = MakeOutlinedBoxBrush(UncheckedFill, FLinearColor::Transparent, 6.f, 0.f);
    Style.UncheckedHoveredImage = MakeOutlinedBoxBrush(UncheckedHover, FLinearColor::Transparent, 6.f, 0.f);
    Style.UncheckedPressedImage = MakeOutlinedBoxBrush(Palette.Pressed, FLinearColor::Transparent, 6.f, 0.f);
    Style.CheckedImage = MakeOutlinedBoxBrush(CheckedFill, FLinearColor::Transparent, 6.f, 0.f);
    Style.CheckedHoveredImage = MakeOutlinedBoxBrush(CheckedHover, FLinearColor::Transparent, 6.f, 0.f);
    Style.CheckedPressedImage = MakeOutlinedBoxBrush(CheckedPressed, FLinearColor::Transparent, 6.f, 0.f);
    Style.UndeterminedImage = MakeOutlinedBoxBrush(Palette.Panel, FLinearColor::Transparent, 6.f, 0.f);
    Style.UndeterminedHoveredImage = MakeOutlinedBoxBrush(UncheckedHover, FLinearColor::Transparent, 6.f, 0.f);
    Style.UndeterminedPressedImage = MakeOutlinedBoxBrush(Palette.Pressed, FLinearColor::Transparent, 6.f, 0.f);
    Style.Padding = FMargin(16.f, 10.f);
    Style.ForegroundColor = FSlateColor(Palette.Muted);
    Style.HoveredForeground = FSlateColor(Palette.Text);
    Style.PressedForeground = FSlateColor(Palette.Text);
    Style.CheckedForeground = Style.CheckedHoveredForeground = Style.CheckedPressedForeground = FSlateColor(CheckedText);
    Style.UndeterminedForeground = FSlateColor(Palette.Text);
    V3DWidgetStyle::SetOwnedStyle(CheckBox, Style);

    if (UTextBlock* Label = Cast<UTextBlock>(CheckBox.GetContent()))
    {
        FSlateFontInfo Font = Label->GetFont();
        ApplyFont(Font, FontObject, FontSize, OutlineSize);
        Label->SetFont(Font);
        Label->SetColorAndOpacity(FSlateColor::UseForeground());
    }
}

void V3DHUDStyle::ConfigureScrollBox(UScrollBox* ScrollBox, float WheelMultiplier)
{
    if (!IsValid(ScrollBox)) return;
    ScrollBox->SetAnimateWheelScrolling(true);
    ScrollBox->SetScrollBarVisibility(ESlateVisibility::Visible);
    ScrollBox->SetAlwaysShowScrollbar(true);
    ScrollBox->SetAlwaysShowScrollbarTrack(true);
    ScrollBox->SetScrollbarThickness(FVector2D(14.0, 14.0));
    ScrollBox->SetWheelScrollMultiplier(FMath::Clamp(WheelMultiplier, 1.0f, 8.0f));
    ScrollBox->SetAllowOverscroll(false);
    ScrollBox->SetConsumeMouseWheel(EConsumeMouseWheel::WhenScrollingPossible);

    FScrollBarStyle BarStyle = ScrollBox->GetWidgetBarStyle();
    BarStyle.NormalThumbImage = MakeOutlinedBoxBrush(FLinearColor(0.40f, 0.50f, 0.66f, 0.80f), FLinearColor::Transparent, 5.f, 0.f);
    BarStyle.HoveredThumbImage = MakeOutlinedBoxBrush(FLinearColor(0.28f, 0.52f, 0.88f, 0.95f), FLinearColor::Transparent, 5.f, 0.f);
    BarStyle.DraggedThumbImage = MakeOutlinedBoxBrush(FLinearColor(0.16f, 0.44f, 0.86f, 1.00f), FLinearColor::Transparent, 5.f, 0.f);
    BarStyle.VerticalBackgroundImage = MakeOutlinedBoxBrush(FLinearColor(0.15f, 0.18f, 0.24f, 0.18f), FLinearColor::Transparent, 4.f, 0.f);
    BarStyle.HorizontalBackgroundImage = MakeOutlinedBoxBrush(FLinearColor(0.15f, 0.18f, 0.24f, 0.18f), FLinearColor::Transparent, 4.f, 0.f);
    BarStyle.Thickness = 12.0f;
    ScrollBox->SetWidgetBarStyle(BarStyle);
}

FSlateBrush V3DHUDStyle::MakeRoundedPanelBrush(const FLinearColor& FillColor,
    const FVector4& CornerRadii, const FLinearColor& OutlineColor, const float OutlineWidth)
{
    const bool bHasRounding = CornerRadii.X > 0.01f || CornerRadii.Y > 0.01f
        || CornerRadii.Z > 0.01f || CornerRadii.W > 0.01f;
    FSlateBrush Brush = FSlateColorBrush(FillColor);
    if (bHasRounding || OutlineWidth > 0.01f)
    {
        Brush.DrawAs = ESlateBrushDrawType::RoundedBox;
        Brush.OutlineSettings.CornerRadii = CornerRadii;
        Brush.OutlineSettings.RoundingType = ESlateBrushRoundingType::FixedRadius;
        Brush.OutlineSettings.Color = FSlateColor(OutlineColor);
        Brush.OutlineSettings.Width = OutlineWidth;
    }
    else
    {
        Brush.DrawAs = ESlateBrushDrawType::Box;
    }
    return Brush;
}

void V3DHUDStyle::ApplyPanelStyle(UBorder& Panel, const FLinearColor& FillColor,
    const FVector4& CornerRadii, const FLinearColor& OutlineColor, const float OutlineWidth)
{
    Panel.SetBrush(MakeRoundedPanelBrush(FillColor, CornerRadii, OutlineColor, OutlineWidth));
    Panel.SetBrushColor(FLinearColor::White);
}
