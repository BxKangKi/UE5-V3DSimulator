// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file MenuButtonWidget.h
 * Reusable Blueprint-facing button widget base used by generated menu entries.
 */

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "MenuButtonWidget.generated.h"

class UBorder;
class UButton;
class UImage;
class UOverlay;
class UTextBlock;
class USizeBox;
class UScaleBox;
class UTexture2D;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FMenuButtonClicked, const FString&, ButtonKey);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FMenuButtonDropped, const FString&, SourceKey, const FString&, TargetKey);

/**
 * Code-defined menu button, visible in a derived WBP's designer without manual UMG construction.
 * Appearance and minimum size are editable in class defaults. ConfigureButton assigns the stable
 * action key and displayed label. Disable bUseNativeLayout to assign custom WBP controls instead.
 */
UCLASS(Blueprintable, BlueprintType)
class V3DSIMULATOR_API UMenuButtonWidget : public UUserWidget
{
    GENERATED_BODY()

public:
    UMenuButtonWidget(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

    virtual TSharedRef<SWidget> RebuildWidget() override;
    virtual void SynchronizeProperties() override;
    virtual void NativePreConstruct() override;
    virtual void NativeConstruct() override;
    virtual void NativeDestruct() override;
    virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;
    virtual FReply NativeOnTouchStarted(const FGeometry& InGeometry, const FPointerEvent& InGestureEvent) override;
    virtual FReply NativeOnTouchEnded(const FGeometry& InGeometry, const FPointerEvent& InGestureEvent) override;
    virtual FReply NativeOnPreviewMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;
    virtual void NativeOnDragDetected(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent, UDragDropOperation*& OutOperation) override;
    virtual bool NativeOnDrop(const FGeometry& InGeometry, const FDragDropEvent& InDragDropEvent, UDragDropOperation* InOperation) override;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="HUD|Layout")
    bool bUseNativeLayout = true;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="HUD|Layout")
    FVector2D ButtonMinSize = FVector2D(200.f, 64.f);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="HUD|Layout")
    FMargin ContentPadding = FMargin(0.f, 8.f, 0.f, 8.f);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="HUD|Style", meta=(AllowedClasses="/Script/Engine.Font"))
    TObjectPtr<UObject> FontObject;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="HUD|Style", meta=(ClampMin="0", ClampMax="8"))
    int32 FontOutlineSize = 0;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="HUD|Style", meta=(ClampMin="8", ClampMax="96"))
    int32 FontSize = 32;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="HUD|Style")
    FLinearColor TextColor = FLinearColor(.018f, .028f, .05f, 1.f);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="HUD|Style")
    FLinearColor BackgroundColor = FLinearColor(.64f, .77f, .91f, 1.f);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="HUD|Style")
    FLinearColor AccentColor = FLinearColor(.78f, .86f, .96f, 1.f);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="HUD|Preview")
    FText PreviewLabel = NSLOCTEXT("V3DUI", "ButtonPreview", "Button");

    UFUNCTION(BlueprintCallable, Category="Menu Button|Style")
    void ApplyButtonTheme(FLinearColor InTextColor, FLinearColor InBackgroundColor,
        FLinearColor InAccentColor, int32 InFontSize, float InMinHeight);

    UPROPERTY(BlueprintAssignable, Category="Menu Button")
    FMenuButtonClicked OnButtonClicked;

    /** Fired when the button is held down for the configured long-press duration (e.g., touch drop item). */
    UPROPERTY(BlueprintAssignable, Category="Menu Button")
    FMenuButtonClicked OnButtonLongPressed;

    /** Fired when another draggable MenuButtonWidget is dropped onto this button. */
    UPROPERTY(BlueprintAssignable, Category="Menu Button")
    FMenuButtonDropped OnButtonDropped;

    /** Assigns the actual clickable UButton contained by this WBP. */
    UFUNCTION(BlueprintCallable, Category="Menu Button|Widgets")
    void SetButton(UButton* InButton);

    /** Optional label. When assigned, ConfigureButton() writes DisplayLabel into it automatically. */
    UFUNCTION(BlueprintCallable, Category="Menu Button|Widgets")
    void SetLabelTextBlock(UTextBlock* InTextBlock);

    /** Supplies the stable action key and the text intended for this WBP instance. */
    UFUNCTION(BlueprintCallable, Category="Menu Button")
    void ConfigureButton(const FString& InButtonKey, const FString& InDisplayLabel);

    /** Sets or clears an optional icon texture rendered inside the button (used by icon-based hotbar & inventory). */
    UFUNCTION(BlueprintCallable, Category="Menu Button")
    void SetIconTexture(UTexture2D* InIconTexture, bool bOverlayLabel = false);

    UFUNCTION(BlueprintPure, Category="Menu Button")
    UTexture2D* GetIconTexture() const { return IconTexture.Get(); }

    /** Allows a custom Blueprint interaction to emit the same click event without a UButton. */
    UFUNCTION(BlueprintCallable, Category="Menu Button")
    void TriggerClick();

    /** Configures MouseDown/TouchDown firing so HUD hotbar & inventory buttons respond on first tap. */
    void SetInstantTouchClickMode(bool bInstant);

    /** Enables press-and-hold detection (suppresses normal click when long-press fires). */
    void SetLongPressEnabled(bool bEnable, float InThresholdSeconds = 0.50f);

    /** Enables drag-and-drop initiation and drop-target handling on this button. */
    void SetDragDropEnabled(bool bEnable) { bDragDropEnabled = bEnable; }

    /** Applies or clears a bold rounded highlight ring (used to strongly emphasize the active hotbar slot). */
    void SetHighlightRing(bool bEnable, const FLinearColor& RingColor = FLinearColor(0.98f, 0.99f, 1.0f, 1.0f), float Thickness = 2.5f);

    /** Updates the bottom hold-progress bar (0 = hidden, 0..1 = filling). Zero-allocation render-scale update. */
    void SetHoldProgress(float Progress01);

    UFUNCTION(BlueprintPure, Category="Menu Button")
    FString GetButtonKey() const { return ButtonKey; }

    UFUNCTION(BlueprintPure, Category="Menu Button")
    FString GetDisplayLabel() const { return DisplayLabel; }

    /** Called after ConfigureButton so the WBP can update custom text/icons/layout. */
    UFUNCTION(BlueprintImplementableEvent, Category="Menu Button", meta=(DisplayName="On Button Configured"))
    void BP_OnButtonConfigured(const FString& InButtonKey, const FString& InDisplayLabel);

private:
    void BindNativeControls();
    void ApplyNativeStyle();
    UPROPERTY(Transient) TObjectPtr<UScaleBox> NativeScaleRoot;
    UPROPERTY(Transient) TObjectPtr<USizeBox> NativeRoot;
    UPROPERTY(Transient) TObjectPtr<UButton> NativeButton;
    UPROPERTY(Transient) TObjectPtr<UOverlay> NativeContentOverlay;
    UPROPERTY(Transient) TObjectPtr<UImage> NativeIcon;
    UPROPERTY(Transient) TObjectPtr<UTextBlock> NativeLabel;
    UPROPERTY(Transient) TObjectPtr<UBorder> NativeHoldProgressTrack;
    UPROPERTY(Transient) TObjectPtr<UBorder> NativeHoldProgressFill;
    UPROPERTY(Transient) TObjectPtr<UTexture2D> IconTexture;
    bool bOverlayLabelOnIcon = false;
    float DisplayedHoldProgress = -1.0f;

    UFUNCTION()
    void HandleNativeButtonClicked();

    UFUNCTION()
    void HandleNativeButtonPressed();

    UFUNCTION()
    void HandleNativeButtonReleased();

    TWeakObjectPtr<UButton> AssignedButton;
    TWeakObjectPtr<UTextBlock> AssignedLabel;

    FString ButtonKey;
    FString DisplayLabel;
    bool bDragDropEnabled = false;
    bool bInstantTouchClickMode = false;
    bool bLongPressEnabled = false;
    bool bPressHolding = false;
    bool bLongPressFired = false;
    float PressHoldElapsed = 0.0f;
    float LongPressThresholdSeconds = 0.50f;
};
