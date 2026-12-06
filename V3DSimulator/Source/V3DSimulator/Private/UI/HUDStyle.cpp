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
    // Computes a gentle, non-harsh 1px hairline border adapted to Light or Dark surface luminance.
    FLinearColor ComputeSubtleBorderColor(const FLinearColor& FillColor, const float Strength = 1.0f)
    {
        const float Luma = FillColor.R * 0.2126f + FillColor.G * 0.7152f + FillColor.B * 0.0722f;
        if (Luma < 0.25f)
        {
            // Dark surface: subtle cool-slate highlight edge
            const float Lift = 0.135f * Strength;
            return FLinearColor(
                FMath::Clamp(FillColor.R + Lift, 0.f, 1.f),
                FMath::Clamp(FillColor.G + Lift * 1.12f, 0.f, 1.f),
                FMath::Clamp(FillColor.B + Lift * 1.35f, 0.f, 1.f),
                FMath::Clamp(FillColor.A * 0.72f, 0.18f, 0.82f));
        }
        // Light surface: soft cool-gray hairline edge
        const float Drop = 0.20f * Strength;
        return FLinearColor(
            FMath::Clamp(FillColor.R - Drop * 1.05f, 0.f, 1.f),
            FMath::Clamp(FillColor.G - Drop * 0.96f, 0.f, 1.f),
            FMath::Clamp(FillColor.B - Drop * 0.80f, 0.f, 1.f),
            FMath::Clamp(FillColor.A * 0.74f, 0.22f, 0.84f));
    }

    FSlateBrush MakeUniformRoundedBrush(const FLinearColor& FillColor, const float CornerRadius = 6.f,
        const FLinearColor& OutlineColor = FLinearColor::Transparent, const float OutlineWidth = 0.f)
    {
        return V3DHUDStyle::MakeRoundedPanelBrush(
            FillColor, FVector4(CornerRadius, CornerRadius, CornerRadius, CornerRadius),
            OutlineColor, OutlineWidth);
    }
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
    const FLinearColor NormalBorder = ComputeSubtleBorderColor(Color, 1.0f);
    const FLinearColor HoverBorder = ComputeSubtleBorderColor(HoverTint, 1.25f);
    const FLinearColor PressedBorder = ComputeSubtleBorderColor(PressedColor, 1.15f);
    const FLinearColor DisabledBorder = ComputeSubtleBorderColor(DisabledColor, 0.65f);
    Style.Normal = MakeUniformRoundedBrush(Color, Radius, NormalBorder, 1.f);
    Style.Hovered = MakeUniformRoundedBrush(HoverTint, Radius, HoverBorder, 1.f);
    Style.Pressed = MakeUniformRoundedBrush(PressedColor, Radius, PressedBorder, 1.f);
    Style.Disabled = MakeUniformRoundedBrush(DisabledColor, Radius, DisabledBorder, 1.f);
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
            AuthoringDark::ModalScrim,
            AuthoringDark::Danger,
            AuthoringDark::DangerHover,
            AuthoringDark::DangerPressed,
            AuthoringDark::DangerText,
            AuthoringDark::Border,
            AuthoringDark::BorderStrong,
            AuthoringDark::SurfaceElevated,
            AuthoringDark::Header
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
        Authoring::ModalScrim,
        Authoring::Danger,
        Authoring::DangerHover,
        Authoring::DangerPressed,
        Authoring::DangerText,
        Authoring::Border,
        Authoring::BorderStrong,
        Authoring::SurfaceElevated,
        Authoring::Header
    };
}

void V3DHUDStyle::ApplyAuthoringRows(FTableRowStyle& Style, const bool bDarkMode)
{
    const FAuthoringPalette Palette = GetAuthoringPalette(bDarkMode);
    Style.EvenRowBackgroundBrush = MakeUniformRoundedBrush(Palette.Panel, 4.f, Palette.Border, 1.f);
    Style.OddRowBackgroundBrush = MakeUniformRoundedBrush(Palette.Input, 4.f, Palette.Border, 1.f);
    Style.EvenRowBackgroundHoveredBrush = Style.OddRowBackgroundHoveredBrush = MakeUniformRoundedBrush(Palette.Hover, 4.f, Palette.BorderStrong, 1.f);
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
    Style.BackgroundImageNormal = MakeUniformRoundedBrush(Palette.Input, 6.f, Palette.Border, 1.f);
    Style.BackgroundImageHovered = MakeUniformRoundedBrush(Palette.Hover, 6.f, Palette.BorderStrong, 1.f);
    Style.BackgroundImageFocused = MakeUniformRoundedBrush(Palette.SurfaceElevated, 6.f, Palette.Selection, 1.5f);
    Style.BackgroundImageReadOnly = MakeUniformRoundedBrush(Palette.Panel, 6.f, Palette.Border, 1.f);
    Style.ForegroundColor = FSlateColor(Palette.Text);
    Style.FocusedForegroundColor = FSlateColor(Palette.Text);
    Style.ReadOnlyForegroundColor = FSlateColor(Palette.Muted);
    V3DWidgetStyle::SetOwnedStyle(TextBox, Style);
    TextBox.SetForegroundColor(Palette.Text);
}

void V3DHUDStyle::ApplyComboBox(UComboBoxString& Combo, const FAuthoringPalette& Palette, const bool bDarkMode)
{
    FComboBoxStyle Style = Combo.GetWidgetStyle();
    Style.ComboButtonStyle.ButtonStyle.Normal = MakeUniformRoundedBrush(Palette.Button, 6.f, Palette.Border, 1.f);
    Style.ComboButtonStyle.ButtonStyle.Hovered = MakeUniformRoundedBrush(Palette.Hover, 6.f, Palette.BorderStrong, 1.f);
    Style.ComboButtonStyle.ButtonStyle.Pressed = MakeUniformRoundedBrush(Palette.Pressed, 6.f, Palette.Selection, 1.f);
    Style.ComboButtonStyle.MenuBorderBrush = MakeUniformRoundedBrush(Palette.SurfaceElevated, 8.f, Palette.BorderStrong, 1.f);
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
    const FLinearColor CheckedFill = bDarkPalette
        ? FLinearColor(0.16f, 0.46f, 0.84f, 1.f)
        : FLinearColor(0.14f, 0.44f, 0.82f, 1.f);
    const FLinearColor CheckedHover = bDarkPalette
        ? FLinearColor(0.24f, 0.56f, 0.94f, 1.f)
        : FLinearColor(0.22f, 0.53f, 0.92f, 1.f);
    const FLinearColor CheckedPressed = bDarkPalette
        ? FLinearColor(0.11f, 0.35f, 0.68f, 1.f)
        : FLinearColor(0.10f, 0.34f, 0.66f, 1.f);
    const FLinearColor CheckedText(0.98f, 0.99f, 1.0f, 1.f);

    FCheckBoxStyle Style = CheckBox.GetWidgetStyle();
    Style.CheckBoxType = ESlateCheckBoxType::ToggleButton;
    Style.UncheckedImage = MakeUniformRoundedBrush(UncheckedFill, 6.f, Palette.Border, 1.f);
    Style.UncheckedHoveredImage = MakeUniformRoundedBrush(UncheckedHover, 6.f, Palette.BorderStrong, 1.f);
    Style.UncheckedPressedImage = MakeUniformRoundedBrush(Palette.Pressed, 6.f, Palette.Selection, 1.f);
    Style.CheckedImage = MakeUniformRoundedBrush(CheckedFill, 6.f, ComputeSubtleBorderColor(CheckedFill, 0.8f), 1.f);
    Style.CheckedHoveredImage = MakeUniformRoundedBrush(CheckedHover, 6.f, ComputeSubtleBorderColor(CheckedHover, 0.9f), 1.f);
    Style.CheckedPressedImage = MakeUniformRoundedBrush(CheckedPressed, 6.f, ComputeSubtleBorderColor(CheckedPressed, 0.9f), 1.f);
    Style.UndeterminedImage = MakeUniformRoundedBrush(Palette.Panel, 6.f, Palette.Border, 1.f);
    Style.UndeterminedHoveredImage = MakeUniformRoundedBrush(UncheckedHover, 6.f, Palette.BorderStrong, 1.f);
    Style.UndeterminedPressedImage = MakeUniformRoundedBrush(Palette.Pressed, 6.f, Palette.Selection, 1.f);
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
    BarStyle.NormalThumbImage = MakeUniformRoundedBrush(FLinearColor(0.40f, 0.50f, 0.66f, 0.80f), 5.f);
    BarStyle.HoveredThumbImage = MakeUniformRoundedBrush(FLinearColor(0.28f, 0.52f, 0.88f, 0.95f), 5.f);
    BarStyle.DraggedThumbImage = MakeUniformRoundedBrush(FLinearColor(0.16f, 0.44f, 0.86f, 1.00f), 5.f);
    BarStyle.VerticalBackgroundImage = MakeUniformRoundedBrush(FLinearColor(0.15f, 0.18f, 0.24f, 0.18f), 4.f);
    BarStyle.HorizontalBackgroundImage = MakeUniformRoundedBrush(FLinearColor(0.15f, 0.18f, 0.24f, 0.18f), 4.f);
    BarStyle.Thickness = 12.0f;
    V3DWidgetStyle::SetOwnedBarStyle(*ScrollBox, BarStyle);
}

FSlateBrush V3DHUDStyle::MakeRoundedPanelBrush(const FLinearColor& FillColor,
    const FVector4& CornerRadii, const FLinearColor& OutlineColor, const float OutlineWidth)
{
    const bool bHasRounding = CornerRadii.X > 0.01f || CornerRadii.Y > 0.01f
        || CornerRadii.Z > 0.01f || CornerRadii.W > 0.01f;
    FLinearColor ResolvedOutline = OutlineColor;
    float ResolvedWidth = OutlineWidth;
    // Automatically add a subtle 1px hairline border for opaque/semi-opaque rounded panels
    // when no explicit outline was passed, so every UI section is cleanly delineated.
    if (ResolvedWidth <= 0.01f && ResolvedOutline.A <= 0.001f && bHasRounding && FillColor.A > 0.15f)
    {
        ResolvedOutline = ComputeSubtleBorderColor(FillColor, 0.95f);
        ResolvedWidth = 1.0f;
    }
    FSlateBrush Brush = FSlateColorBrush(FillColor);
    if (bHasRounding || ResolvedWidth > 0.01f)
    {
        Brush.DrawAs = ESlateBrushDrawType::RoundedBox;
        Brush.OutlineSettings.CornerRadii = CornerRadii;
        Brush.OutlineSettings.RoundingType = ESlateBrushRoundingType::FixedRadius;
        Brush.OutlineSettings.Color = FSlateColor(ResolvedOutline);
        Brush.OutlineSettings.Width = ResolvedWidth;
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
