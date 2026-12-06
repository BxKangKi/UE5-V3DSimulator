// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once
#include "CoreMinimal.h"
#include "Styling/SlateTypes.h"

class UBorder;
class UButton;
class UCheckBox;
class UEditableTextBox;
class UComboBoxString;
class UScrollBox;

/** Values recovered from the shipped WBP assets, rather than their BGR thumbnail previews. */
namespace V3DHUDStyle
{
    // Unified modern palette shared across Editor and all runtime/menu UIs.
    inline const FLinearColor MenuBackground(.910f, .925f, .950f, 1.f);
    inline const FLinearColor ButtonBackground(.855f, .885f, .930f, 1.f);
    inline const FLinearColor LoadingBackground(.910f, .925f, .950f, 1.f);
    inline const FLinearColor ProgressFill(.140f, .420f, .880f, 1.f);
    inline const FLinearColor PauseBackground(.040f, .055f, .090f, .58f);
    inline const FLinearColor PauseAccent(.975f, .980f, .992f, .96f);

    struct FAuthoringPalette
    {
        FLinearColor Background;
        FLinearColor Panel;
        FLinearColor Input;
        FLinearColor Button;
        FLinearColor Hover;
        FLinearColor Pressed;
        FLinearColor Selection;
        FLinearColor Text;
        FLinearColor Muted;
        FLinearColor ModalScrim;
        FLinearColor Danger;
        FLinearColor DangerHover;
        FLinearColor DangerPressed;
        FLinearColor DangerText;
        FLinearColor Border;
        FLinearColor BorderStrong;
        FLinearColor SurfaceElevated;
        FLinearColor Header;
    };

    // Clean modern Light palette (crisp alabaster canvas, elevated white cards, cobalt accent).
    namespace Authoring
    {
        inline const FLinearColor Background(.875f, .896f, .928f, 1.f);
        inline const FLinearColor Panel(.978f, .984f, .995f, 1.f);
        inline const FLinearColor Input(.942f, .954f, .974f, 1.f);
        inline const FLinearColor Button(.855f, .885f, .930f, 1.f);
        inline const FLinearColor Hover(.755f, .825f, .925f, 1.f);
        inline const FLinearColor Pressed(.645f, .735f, .875f, 1.f);
        inline const FLinearColor Selection(.140f, .420f, .880f, 1.f);
        inline const FLinearColor Text(.015f, .022f, .036f, 1.f);
        inline const FLinearColor Muted(.220f, .270f, .350f, 1.f);
        inline const FLinearColor ModalScrim(.040f, .060f, .100f, .56f);
        inline const FLinearColor Danger(.800f, .165f, .185f, 1.f);
        inline const FLinearColor DangerHover(.900f, .220f, .240f, 1.f);
        inline const FLinearColor DangerPressed(.640f, .120f, .140f, 1.f);
        inline const FLinearColor DangerText(.990f, .980f, .980f, 1.f);
        inline const FLinearColor Border(.690f, .742f, .820f, .78f);
        inline const FLinearColor BorderStrong(.520f, .590f, .700f, .88f);
        inline const FLinearColor SurfaceElevated(.995f, .997f, 1.000f, 1.f);
        inline const FLinearColor Header(.925f, .942f, .968f, 1.f);
    }

    // Clean modern Dark palette (obsidian canvas, graphite cards, electric-blue accent).
    namespace AuthoringDark
    {
        inline const FLinearColor Background(.015f, .018f, .025f, 1.f);
        inline const FLinearColor Panel(.048f, .056f, .074f, 1.f);
        inline const FLinearColor Input(.020f, .024f, .034f, 1.f);
        inline const FLinearColor Button(.082f, .098f, .130f, 1.f);
        inline const FLinearColor Hover(.125f, .158f, .212f, 1.f);
        inline const FLinearColor Pressed(.060f, .076f, .106f, 1.f);
        inline const FLinearColor Selection(.160f, .450f, .920f, 1.f);
        inline const FLinearColor Text(.920f, .940f, .975f, 1.f);
        inline const FLinearColor Muted(.510f, .570f, .670f, 1.f);
        inline const FLinearColor ModalScrim(.004f, .006f, .010f, .72f);
        inline const FLinearColor Danger(.680f, .160f, .180f, 1.f);
        inline const FLinearColor DangerHover(.820f, .225f, .245f, 1.f);
        inline const FLinearColor DangerPressed(.520f, .110f, .130f, 1.f);
        inline const FLinearColor DangerText(.990f, .980f, .980f, 1.f);
        inline const FLinearColor Border(.175f, .210f, .275f, .78f);
        inline const FLinearColor BorderStrong(.260f, .315f, .410f, .90f);
        inline const FLinearColor SurfaceElevated(.068f, .079f, .104f, 1.f);
        inline const FLinearColor Header(.034f, .041f, .055f, 1.f);
    }

    V3DSIMULATOR_API bool IsDarkMode(const UObject* WorldContext);
    V3DSIMULATOR_API FAuthoringPalette GetAuthoringPalette(bool bDarkMode);
    V3DSIMULATOR_API void ApplyAuthoringRows(FTableRowStyle& Style, bool bDarkMode = false);

    /** Runtime-safe font lookup matching the main menu font (FT_Pretendard). */
    V3DSIMULATOR_API UObject* FindFontRuntime();
    V3DSIMULATOR_API void ApplyFont(FSlateFontInfo& Font, UObject* FontObject, int32 Size, int32 OutlineSize = 0);
    /** Applies Pretendard with explicit Bold/Regular typeface selection (with faux-bold fallback if single-weight). */
    V3DSIMULATOR_API void ApplyFontWithWeight(FSlateFontInfo& Font, UObject* FontObject, int32 Size, bool bBold,
        const FLinearColor& FauxBoldColor = FLinearColor::Transparent);
    V3DSIMULATOR_API void ApplyButton(UButton& Button, const FLinearColor& Color,
        const FLinearColor& HoverTint = FLinearColor(.78f, .86f, .96f, 1.f));
    V3DSIMULATOR_API void ApplyEditableTextBox(UEditableTextBox& TextBox, const FAuthoringPalette& Palette,
        UObject* FontObject, int32 FontSize, int32 OutlineSize = 0);
    V3DSIMULATOR_API void ApplyComboBox(UComboBoxString& Combo, const FAuthoringPalette& Palette,
        bool bDarkMode = false);
    V3DSIMULATOR_API void ApplyCheckBox(UCheckBox& CheckBox, const FAuthoringPalette& Palette,
        UObject* FontObject, int32 FontSize, int32 OutlineSize = 0);
    V3DSIMULATOR_API void ConfigureScrollBox(UScrollBox* ScrollBox, float WheelMultiplier = 3.0f);
    V3DSIMULATOR_API FSlateBrush MakeRoundedPanelBrush(const FLinearColor& FillColor,
        const FVector4& CornerRadii = FVector4(8.f, 8.f, 8.f, 8.f),
        const FLinearColor& OutlineColor = FLinearColor::Transparent,
        float OutlineWidth = 0.f);
    V3DSIMULATOR_API void ApplyPanelStyle(UBorder& Panel, const FLinearColor& FillColor,
        const FVector4& CornerRadii = FVector4(8.f, 8.f, 8.f, 8.f),
        const FLinearColor& OutlineColor = FLinearColor::Transparent,
        float OutlineWidth = 0.f);
}
