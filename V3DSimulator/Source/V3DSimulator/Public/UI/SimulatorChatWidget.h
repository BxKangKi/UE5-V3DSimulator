// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once
#include "CoreMinimal.h"
#include "UI/ResponsiveHUDWidget.h"
#include "Components/EditableTextBox.h"
#include "SimulatorChatWidget.generated.h"

class UBorder;
class UButton;
class UTextBlock;
class UScrollBox;
class USizeBox;
class UHorizontalBox;
class UVerticalBoxSlot;

/**
 * Native custom chat: T/Enter opens interactive mode, Enter/Send submits, Escape/Close closes.
 * In passive mode, sizes tightly to the visible chat text (clamped to PanelSize) with a
 * translucent background and auto-hides after PassiveDisplaySeconds.
 */
UCLASS(Blueprintable, BlueprintType)
class V3DSIMULATOR_API USimulatorChatWidget : public UResponsiveHUDWidget
{
    GENERATED_BODY()
public:
    USimulatorChatWidget();

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Chat", meta=(ClampMin="1", ClampMax="64"))
    int32 MaxHistoryLines = 8;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Chat", meta=(ClampMin="1.0", ClampMax="30.0"))
    float PassiveDisplaySeconds = 8.0f;

    UFUNCTION(BlueprintCallable, Category="Chat")
    void FocusInput();

    UFUNCTION(BlueprintCallable, Category="Chat")
    void AppendMessage(const FString& Message);

    UFUNCTION(BlueprintCallable, Category="Chat")
    void SetInteractiveMode(bool bInteractive);

    UFUNCTION(BlueprintPure, Category="Chat")
    bool IsInteractiveOpen() const { return bInteractiveMode && IsInViewport() && GetVisibility() == ESlateVisibility::Visible; }

protected:
    virtual void BuildNativeLayout() override;
    virtual void ApplyNativeStyle() override;
    virtual void NativeConstruct() override;
    virtual void NativeDestruct() override;
    virtual FReply NativeOnPreviewKeyDown(const FGeometry& Geometry, const FKeyEvent& Event) override;

private:
    UPROPERTY(Transient) TObjectPtr<UBorder> ChatPanelBorder;
    UPROPERTY(Transient) TObjectPtr<USizeBox> ContentBoundsBox;
    UPROPERTY(Transient) TObjectPtr<UHorizontalBox> InputRow;
    UPROPERTY(Transient) TObjectPtr<UEditableTextBox> Input;
    UPROPERTY(Transient) TObjectPtr<UButton> SendButton;
    UPROPERTY(Transient) TObjectPtr<UButton> CloseButton;
    UPROPERTY(Transient) TObjectPtr<UTextBlock> TitleLabel;
    UPROPERTY(Transient) TObjectPtr<UTextBlock> Output;
    UPROPERTY(Transient) TObjectPtr<UScrollBox> OutputScroll;
    TArray<FString> History;
    FTimerHandle PassiveHideTimerHandle;
    bool bInteractiveMode = false;

    void RefreshPassiveVisibility();
    void ApplyChatPanelTransparency();
    void HandlePassiveHideTimer();
    void SubmitCurrentInput();
    UFUNCTION() void Commit(const FText& Text, ETextCommit::Type Method);
    UFUNCTION() void HandleSendClicked();
    UFUNCTION() void HandleCloseClicked();
};
