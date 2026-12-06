// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once

#include "Components/Button.h"
#include "Components/CheckBox.h"
#include "Components/ComboBoxString.h"
#include "Components/EditableTextBox.h"
#include "Components/MultiLineEditableTextBox.h"
#include "Components/ScrollBox.h"
#include "Components/Slider.h"

/** Keep every style forwarded to Slate in the styled UWidget's own reflected storage. */
namespace V3DWidgetStyle
{
    inline void SetOwnedStyle(UEditableTextBox& Widget, const FEditableTextBoxStyle& Desired)
    {
        // UE 5.8's text-box setter forwards &InStyle to Slate. Passing a stack copy leaves
        // DetermineFont() with a dangling pointer during a later designer/thumbnail prepass.
        // This is a non-const UWidget; its getter exposes its mutable UPROPERTY as const-ref.
        FEditableTextBoxStyle& Owned = const_cast<FEditableTextBoxStyle&>(Widget.GetWidgetStyle());
        if (&Owned != &Desired) Owned = Desired;
        Widget.SetWidgetStyle(Owned);
    }

    inline void SetOwnedStyle(UComboBoxString& Widget, const FComboBoxStyle& Desired)
    {
        FComboBoxStyle& Owned = const_cast<FComboBoxStyle&>(Widget.GetWidgetStyle());
        if (&Owned != &Desired) Owned = Desired;
        Widget.SetWidgetStyle(Owned);
    }

    inline void SetOwnedItemStyle(UComboBoxString& Widget, const FTableRowStyle& Desired)
    {
        FTableRowStyle& Owned = const_cast<FTableRowStyle&>(Widget.GetItemStyle());
        if (&Owned != &Desired) Owned = Desired;
        Widget.SetItemStyle(Owned);
    }

    inline void SetOwnedStyle(UButton& Widget, const FButtonStyle& Desired)
    {
        FButtonStyle& Owned = const_cast<FButtonStyle&>(Widget.GetStyle());
        if (&Owned != &Desired) Owned = Desired;
        Widget.SetStyle(Owned);
    }

    inline void SetOwnedStyle(USlider& Widget, const FSliderStyle& Desired)
    {
        FSliderStyle& Owned = const_cast<FSliderStyle&>(Widget.GetWidgetStyle());
        if (&Owned != &Desired) Owned = Desired;
        Widget.SetWidgetStyle(Owned);
    }

    inline void SetOwnedStyle(UCheckBox& Widget, const FCheckBoxStyle& Desired)
    {
        FCheckBoxStyle& Owned = const_cast<FCheckBoxStyle&>(Widget.GetWidgetStyle());
        if (&Owned != &Desired) Owned = Desired;
        Widget.SetWidgetStyle(Owned);
    }

    inline void SetOwnedStyle(UMultiLineEditableTextBox& Widget, const FEditableTextBoxStyle& Desired)
    {
        // Keep both the outer box style and its nested TextStyle in the UWidget's own UPROPERTY
        // storage before forwarding TextStyle to Slate so SMultiLineEditableTextBox never holds a
        // dangling pointer to a stack-local FEditableTextBoxStyle::TextStyle.
        if (&Widget.WidgetStyle != &Desired)
        {
            Widget.WidgetStyle = Desired;
        }
        Widget.SetTextStyle(Widget.WidgetStyle.TextStyle);
    }

    inline void SetOwnedBarStyle(UScrollBox& Widget, const FScrollBarStyle& Desired)
    {
        FScrollBarStyle& Owned = const_cast<FScrollBarStyle&>(Widget.GetWidgetBarStyle());
        if (&Owned != &Desired) Owned = Desired;
        Widget.SetWidgetBarStyle(Owned);
    }
}
