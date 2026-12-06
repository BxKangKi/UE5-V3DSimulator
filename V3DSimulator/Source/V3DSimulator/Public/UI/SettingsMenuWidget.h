// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file SettingsMenuWidget.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "UI/ResponsiveHUDWidget.h"
#include "Components/Button.h"
#include "Components/ComboBoxString.h"
#include "Components/Slider.h"
#include "UI/SettingsFieldTypes.h"
#include "SettingsMenuWidget.generated.h"

struct FKey;
class UGameSettings;
class USettingsMenuWidget;
class UTextBlock;
class USettingsControlBinding;
class UVerticalBox;
class USettingControlWidget;
class UBooleanSettingWidget;
class UFloatSettingWidget;
class UEnumSettingWidget;
class UScrollBox;
class USettingsKeyMappingBinding;
class USettingsSectionButtonBinding;

UENUM(BlueprintType)
enum class ESettingsTab : uint8
{
    Rendering UMETA(DisplayName="Rendering"),
    Audio UMETA(DisplayName="Audio"),
    Controls UMETA(DisplayName="Controls"),
    About UMETA(DisplayName="Info")
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE(FSettingsCloseRequested);

/** Per-action delegate adapter for keybinding buttons in the Controls tab. */
UCLASS(Transient)
class V3DSIMULATOR_API USettingsKeyMappingBinding : public UObject
{
    GENERATED_BODY()

public:
    void BindButton(USettingsMenuWidget* InOwner, FName InActionId, UButton* InButton);
    void Unbind();

    UFUNCTION()
    void HandleClicked();

    FName GetActionId() const { return ActionId; }
    UButton* GetButton() const { return Button.Get(); }

private:
    UPROPERTY(Transient)
    TObjectPtr<USettingsMenuWidget> OwnerWidget;

    UPROPERTY(Transient)
    TObjectPtr<UButton> Button;

    FName ActionId = NAME_None;
};

/** Per-section delegate adapter for drill-down section buttons inside Rendering/Controls tabs. */
UCLASS(Transient)
class V3DSIMULATOR_API USettingsSectionButtonBinding : public UObject
{
    GENERATED_BODY()

public:
    void BindButton(USettingsMenuWidget* InOwner, ESettingsTab InTab, int32 InSectionIndex, UButton* InButton);
    void Unbind();

    UFUNCTION()
    void HandleClicked();

private:
    UPROPERTY(Transient)
    TObjectPtr<USettingsMenuWidget> OwnerWidget;

    UPROPERTY(Transient)
    TObjectPtr<UButton> Button;

    ESettingsTab TargetTab = ESettingsTab::Rendering;
    int32 SectionIndex = INDEX_NONE;
};

/**
 * Per-control delegate adapter. A Blueprint can keep using ordinary Slider/ComboBoxString/Button
 * widgets; registering the widget creates one adapter that remembers which settings field it owns.
 */
UCLASS(Transient)
class V3DSIMULATOR_API USettingsControlBinding : public UObject
{
    GENERATED_BODY()

public:
    void BindSlider(USettingsMenuWidget* InOwner, ESettingsField InField, USlider* InSlider);
    void BindDropdown(USettingsMenuWidget* InOwner, ESettingsField InField, UComboBoxString* InDropdown);
    void BindToggle(USettingsMenuWidget* InOwner, ESettingsField InField, UButton* InButton);
    void Unbind();

    UFUNCTION()
    void HandleSliderValueChanged(float Value);

    UFUNCTION()
    void HandleDropdownSelectionChanged(FString SelectedItem, ESelectInfo::Type SelectionType);

    UFUNCTION()
    void HandleToggleClicked();

    ESettingsField GetField() const { return Field; }
    UObject* GetControlObject() const;

private:
    UPROPERTY(Transient)
    TObjectPtr<USettingsMenuWidget> OwnerWidget;

    UPROPERTY(Transient)
    TObjectPtr<USlider> Slider;

    UPROPERTY(Transient)
    TObjectPtr<UComboBoxString> Dropdown;

    UPROPERTY(Transient)
    TObjectPtr<UButton> ToggleButton;

    ESettingsField Field = ESettingsField::BloomIntensity;
};

UCLASS(Blueprintable)
class V3DSIMULATOR_API USettingsCycleButton : public UButton
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintCallable, Category="Settings")
    void SetupCycleButton(USettingsMenuWidget* InOwner, ESettingsField InField, int32 InDirection = 1);

    UFUNCTION(BlueprintCallable, Category="Settings")
    void RefreshDisplayedText();

    UFUNCTION()
    void HandleClicked();

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Settings")
    ESettingsField Field = ESettingsField::BloomIntensity;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Settings")
    int32 Direction = 1;

private:
    UPROPERTY()
    TObjectPtr<USettingsMenuWidget> OwnerWidget;
};

/**
 * Blueprint-editable settings menu backed by UGameSettings.
 *
 * The native layout is visible in WBP children and its appearance is editable in class defaults.
 * Custom WBP layouts remain available by disabling bUseNativeLayout and assigning control setters.
 */
UCLASS(Blueprintable, BlueprintType)
class V3DSIMULATOR_API USettingsMenuWidget : public UResponsiveHUDWidget
{
    GENERATED_BODY()

public:
    USettingsMenuWidget(const FObjectInitializer& ObjectInitializer);
    virtual void NativeConstruct() override;
    virtual void NativeDestruct() override;
    virtual FReply NativeOnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent) override;
    bool IsListeningForKeyRebind() const { return !ListeningKeyActionId.IsNone(); }
    bool HandleEscapeOrBackInput(const FKey& Key);
    virtual void ReleaseSlateResources(bool bReleaseChildren) override;

    /** Shared close contract used by both MainGameMode and the gameplay pause menu. */
    UPROPERTY(BlueprintAssignable, Category="Settings")
    FSettingsCloseRequested OnCloseRequested;

    UFUNCTION(BlueprintCallable, Category="Settings|Widgets")
    void SetTitleText(UTextBlock* InTitleText);

    UFUNCTION(BlueprintCallable, Category="Settings|Widgets")
    void SetApplyButton(UButton* InButton);

    UFUNCTION(BlueprintCallable, Category="Settings|Widgets")
    void SetConfirmButton(UButton* InButton);

    UFUNCTION(BlueprintCallable, Category="Settings|Widgets")
    void SetBackButton(UButton* InButton);

    UFUNCTION(BlueprintCallable, Category="Settings|Widgets")
    void SetCancelButton(UButton* InButton);

    /** Custom-layout VerticalBox host for code-only setting rows; authored children are retained. */
    UFUNCTION(BlueprintCallable, Category="Settings|Generated Widgets")
    void SetSettingsListBox(UVerticalBox* InVerticalBox);

    /** Rebuilds generated native rows using the current field metadata and menu palette. */
    UFUNCTION(BlueprintCallable, Category="Settings|Generated Widgets")
    void RebuildGeneratedSettingWidgets();

    /** Removes generated setting rows from the assigned VerticalBox. */
    UFUNCTION(BlueprintCallable, Category="Settings|Generated Widgets")
    void ClearGeneratedSettingWidgets();

    UFUNCTION(BlueprintCallable, Category="Settings|Widgets")
    void RegisterSettingValueText(ESettingsField Field, UTextBlock* InTextBlock);

    UFUNCTION(BlueprintCallable, Category="Settings|Widgets")
    void RegisterSettingButton(ESettingsField Field, UButton* InButton);

    /** Preferred range binding: ordinary Blueprint Slider, configured and wired automatically. */
    UFUNCTION(BlueprintCallable, Category="Settings|Widgets")
    void RegisterSettingSlider(ESettingsField Field, USlider* InSlider);

    /** Preferred discrete-choice binding: ordinary Blueprint ComboBoxString, populated automatically. */
    UFUNCTION(BlueprintCallable, Category="Settings|Widgets")
    void RegisterSettingDropdown(ESettingsField Field, UComboBoxString* InDropdown);

    /** Preferred boolean binding: ordinary Blueprint Button; each click toggles the pending bool. */
    UFUNCTION(BlueprintCallable, Category="Settings|Widgets")
    void RegisterSettingToggleButton(ESettingsField Field, UButton* InButton);

    /** Removes any Slider/Dropdown/Toggle adapter currently registered for Field. */
    UFUNCTION(BlueprintCallable, Category="Settings|Widgets")
    void UnregisterSettingControl(ESettingsField Field);

    /** Returns which Blueprint control should normally represent this field. */
    UFUNCTION(BlueprintPure, Category="Settings|Controls")
    ESettingsControlType GetSettingControlType(ESettingsField Field) const;

    /** Returns the actual Slider min/max/step for range settings. */
    UFUNCTION(BlueprintPure, Category="Settings|Controls")
    bool GetSettingSliderRange(ESettingsField Field, float& OutMin, float& OutMax, float& OutStep) const;

    /** Returns the current pending bool value for a boolean setting. */
    UFUNCTION(BlueprintPure, Category="Settings|Controls")
    bool GetPendingBooleanSettingValue(ESettingsField Field) const;

    /** Returns the current pending numeric value for a slider/range setting. */
    UFUNCTION(BlueprintPure, Category="Settings|Controls")
    float GetPendingNumericSettingValue(ESettingsField Field) const;

    /** Direct graph target for a Slider OnValueChanged event. */
    UFUNCTION(BlueprintCallable, Category="Settings|Controls")
    void SetSettingFromSliderValue(ESettingsField Field, float Value);

    /** Direct graph target for a ComboBoxString OnSelectionChanged event. */
    UFUNCTION(BlueprintCallable, Category="Settings|Controls")
    void SetSettingFromDropdownSelection(ESettingsField Field, const FString& SelectedOption);

    /** Direct graph target for a boolean Button OnClicked event. */
    UFUNCTION(BlueprintCallable, Category="Settings|Controls")
    void ToggleSettingFromUI(ESettingsField Field);

    /** Returns the active settings object owned by the GameManager subsystem. */
    UFUNCTION(BlueprintCallable, Category="Settings")
    UGameSettings* GetEditableSettings() const;

    /** Loads the current saved/runtime values into the pending UI copy and refreshes button text. */
    UFUNCTION(BlueprintCallable, Category="Settings")
    void InitializeSettingsFromSavedData();

    /** Refreshes all known value labels and setting buttons from the pending UI copy. */
    UFUNCTION(BlueprintCallable, Category="Settings")
    void RefreshSettingsValues();

    /** Cycles a setting to its next/previous option in the pending UI copy only. */
    UFUNCTION(BlueprintCallable, Category="Settings")
    void CycleSettingValueFromUI(ESettingsField Field, int32 Direction = 1);

    /** Cycles a setting by enum/display name. Useful when a Blueprint stores setting names as text/name data. */
    UFUNCTION(BlueprintCallable, Category="Settings")
    void CycleSettingByNameFromUI(FName FieldName, int32 Direction = 1);

    /** Reads the button text, finds the matching setting label, and cycles that pending setting. */
    UFUNCTION(BlueprintCallable, Category="Settings|Buttons")
    void CycleSettingByButtonTextFromUI(UButton* SourceButton, int32 Direction = 1);

    /** Applies the pending UI copy to UGameSettings, updates runtime systems, and saves settings.json. */
    UFUNCTION(BlueprintCallable, Category="Settings")
    void ApplyAndSaveSettingsFromUI();

    /** Alias for ApplyAndSaveSettingsFromUI(), intended for a Confirm/OK button. */
    UFUNCTION(BlueprintCallable, Category="Settings")
    void ConfirmSettingsFromUI();

    /** Reloads current runtime/saved values and discards pending UI edits. */
    UFUNCTION(BlueprintCallable, Category="Settings")
    void DiscardPendingSettingsFromUI();

    /** Closes the settings screen without applying pending edits. */
    UFUNCTION(BlueprintCallable, Category="Settings")
    void CloseSettingsFromUI();

    /** Switches between the Rendering and Controls tabs in the native settings layout. */
    UFUNCTION(BlueprintCallable, Category="Settings|Tabs")
    void SelectSettingsTab(ESettingsTab Tab);

    UFUNCTION(BlueprintPure, Category="Settings|Tabs")
    ESettingsTab GetActiveSettingsTab() const { return ActiveTab; }

    UFUNCTION(BlueprintCallable, Category="Settings|Controls")
    void BeginListeningForKeyMapping(FName ActionId);

    UFUNCTION(BlueprintCallable, Category="Settings|Controls")
    void ResetKeyMappingsFromUI();

    /** Returns all setting fields represented by UGameSettings. */
    UFUNCTION(BlueprintPure, Category="Settings")
    TArray<ESettingsField> GetSettingFieldList() const;

    /** Returns the user-facing label for a setting field. */
    UFUNCTION(BlueprintPure, Category="Settings|Text")
    FText GetSettingLabelText(ESettingsField Field) const;

    /** Returns the current pending value text for a setting field. */
    UFUNCTION(BlueprintPure, Category="Settings|Text")
    FText GetPendingSettingValueText(ESettingsField Field) const;

    /** Returns "Label: Value" for a setting button. */
    UFUNCTION(BlueprintPure, Category="Settings|Text")
    FText GetSettingButtonText(ESettingsField Field) const;

    /** Returns every option label that the field cycles through. */
    UFUNCTION(BlueprintPure, Category="Settings|Text")
    TArray<FText> GetSettingOptionTexts(ESettingsField Field) const;

    /** Reads the first child text block inside a button. */
    UFUNCTION(BlueprintPure, Category="Settings|Buttons")
    FText GetButtonTextFromUI(UButton* SourceButton) const;

    /** Updates the first child text block inside a button. */
    UFUNCTION(BlueprintCallable, Category="Settings|Buttons")
    bool SetButtonTextFromUI(UButton* SourceButton, const FText& NewText) const;

    /** Tries to map a button label such as "Shadow Quality: High" back to a settings field. */
    UFUNCTION(BlueprintPure, Category="Settings|Buttons")
    bool TryGetSettingFieldFromButtonText(const FText& ButtonText, ESettingsField& OutField) const;

    // Direct functions for WBP button bindings. Each function cycles one pending setting forward.
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleBloomIntensityFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleBloomThresholdFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleAmbientOcclusionIntensityFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleExposureFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleRayTracingFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleAdaptiveRayTracingBudgetFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleHeightFogFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleCloudFromUI();

    UFUNCTION()
    void CycleSkyboxCloudFromUI();
    UFUNCTION()
    void CycleWeatherSurfaceEffectFromUI();
    UFUNCTION()
    void CycleWeatherRipplesFromUI();
    UFUNCTION()
    void CycleUnderwaterShaftsFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleDarkModeFromUI();
    UFUNCTION()
    void CycleFullscreenFromUI();

    UFUNCTION()
    void CycleFullscreenResolutionFromUI();
    UFUNCTION()
    void CycleVSyncFromUI();
    UFUNCTION()
    void CycleShadowsFromUI();

    UFUNCTION()
    void CycleTouchInterfaceFromUI();

    UFUNCTION()
    void CycleAutoCameraFollowFromUI();

    UFUNCTION()
    void CycleInvertLookXFromUI();

    UFUNCTION()
    void CycleInvertLookYFromUI();

    UFUNCTION()
    void CycleCinematicModeFromUI();

    UFUNCTION()
    void CycleSimulationDistanceMetersFromUI();

    UFUNCTION()
    void ConfirmEnableCinematicModeFromUI();

    UFUNCTION()
    void CancelEnableCinematicModeFromUI();
    UFUNCTION()
    void CycleFrameRateLimitFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleShadowQualityFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings")
    void CycleShadowDistanceMetersFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleTextureQualityFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleMaxTextureResolutionFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleMaxRenderDistanceMetersFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleQualityProfileFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleViewDistanceQualityFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleStreamingDistanceMultiplierFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleStreamingUnloadDistanceMultiplierFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleObjectStreamingRadiusMetersFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleStreamingSceneSpawnBudgetFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleStreamingNodeBudgetPerFrameFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleAntiAliasingQualityFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CyclePostProcessingQualityFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleEffectsQualityFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleFoliageQualityFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleShadingQualityFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleGlobalIlluminationQualityFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleReflectionQualityFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleDynamicGlobalIlluminationMethodFromUI();
    UFUNCTION(BlueprintCallable, Category="Settings|Cycle")
    void CycleReflectionMethodFromUI();
    UFUNCTION() void CycleAntiAliasingMethodFromUI();
    UFUNCTION() void CycleTAAUpscalingFromUI();
    UFUNCTION() void CycleRenderScaleFromUI();
    UFUNCTION() void CycleDynamicResolutionFromUI();
    UFUNCTION() void CycleDynamicResolutionUpscalerFromUI();
    UFUNCTION() void CycleDLSSQualityModeFromUI();
    UFUNCTION() void CycleDynamicResolutionMinScaleFromUI();
    UFUNCTION() void CycleDynamicResolutionMaxScaleFromUI();
    UFUNCTION() void CycleDynamicResolutionTargetFPSFromUI();
    UFUNCTION() void CycleMotionBlurAmountFromUI();
    UFUNCTION() void CycleLensFlareIntensityFromUI();
    UFUNCTION() void CycleVignetteIntensityFromUI();
    UFUNCTION() void CycleChromaticAberrationIntensityFromUI();
    UFUNCTION() void CycleFilmGrainIntensityFromUI();
    UFUNCTION() void CycleDepthOfFieldFromUI();
    UFUNCTION() void CycleGPUOcclusionCullingFromUI();

protected:
    virtual void BuildNativeLayout() override;
    virtual void ApplyNativeStyle() override;
    virtual void BindNativeWidgets() override;

private:
    UPROPERTY(Transient) TObjectPtr<UTextBlock> NativeTitle;
    UPROPERTY(Transient) TObjectPtr<UButton> NativeApply;
    UPROPERTY(Transient) TObjectPtr<UButton> NativeBack;
    UPROPERTY(Transient) TObjectPtr<UButton> NativeRenderingTabButton;
    UPROPERTY(Transient) TObjectPtr<UButton> NativeAudioTabButton;
    UPROPERTY(Transient) TObjectPtr<UButton> NativeControlsTabButton;
    UPROPERTY(Transient) TObjectPtr<UButton> NativeAboutTabButton;
    UPROPERTY(Transient) TObjectPtr<UScrollBox> NativeRenderingScroll;
    UPROPERTY(Transient) TObjectPtr<UScrollBox> NativeAudioScroll;
    UPROPERTY(Transient) TObjectPtr<UScrollBox> NativeControlsScroll;
    UPROPERTY(Transient) TObjectPtr<UScrollBox> NativeAboutScroll;
    UPROPERTY(Transient) TObjectPtr<UVerticalBox> NativeRenderingSectionMenu;
    UPROPERTY(Transient) TObjectPtr<UWidget> NativeRenderingSectionHeaderRow;
    UPROPERTY(Transient) TObjectPtr<UButton> NativeRenderingSectionBackButton;
    UPROPERTY(Transient) TObjectPtr<UTextBlock> NativeRenderingSectionTitle;
    UPROPERTY(Transient) TArray<TObjectPtr<UVerticalBox>> NativeRenderingSectionContainers;
    UPROPERTY(Transient) TObjectPtr<UVerticalBox> NativeControlsSectionMenu;
    UPROPERTY(Transient) TObjectPtr<UWidget> NativeControlsSectionHeaderRow;
    UPROPERTY(Transient) TObjectPtr<UButton> NativeControlsSectionBackButton;
    UPROPERTY(Transient) TObjectPtr<UTextBlock> NativeControlsSectionTitle;
    UPROPERTY(Transient) TArray<TObjectPtr<UVerticalBox>> NativeControlsSectionContainers;
    UPROPERTY(Transient) TArray<TObjectPtr<UButton>> NativeSectionMenuButtons;
    UPROPERTY(Transient) TArray<TObjectPtr<UTextBlock>> NativeAboutBodyTexts;
    UPROPERTY(Transient) TArray<TObjectPtr<USettingsSectionButtonBinding>> SectionButtonBindings;
    TArray<FString> RenderingSectionTitles;
    TArray<FString> ControlsSectionTitles;
    int32 ActiveRenderingSection = INDEX_NONE;
    int32 ActiveControlsSection = INDEX_NONE;
    UPROPERTY(Transient) TObjectPtr<UTextBlock> NativeKeyMappingsHeader;
    UPROPERTY(Transient) TObjectPtr<UButton> NativeResetKeyMappingsButton;
    UPROPERTY(Transient) TArray<TObjectPtr<UWidget>> NativeControls;
    UPROPERTY(Transient) TArray<TObjectPtr<UWidget>> NativeControlRows;
    UPROPERTY(Transient) TArray<TObjectPtr<UTextBlock>> NativeSectionHeaders;
    UPROPERTY(Transient) TArray<TObjectPtr<UTextBlock>> NativeOptionLabels;
    UFUNCTION() UWidget* GenerateNativeOption(FString Option);
    UFUNCTION() void HandleRenderingTabClicked();
    UFUNCTION() void HandleAudioTabClicked();
    UFUNCTION() void HandleControlsTabClicked();
    UFUNCTION() void HandleAboutTabClicked();
    UFUNCTION() void HandleRenderingSectionBackClicked();
    UFUNCTION() void HandleControlsSectionBackClicked();
public:
    void OpenSettingsSection(ESettingsTab Tab, int32 SectionIndex);
private:
    void RefreshSectionVisibility();
    UPROPERTY(Transient) TArray<TObjectPtr<UTextBlock>> NativeValueLabels;
    UPROPERTY(Transient) TArray<TObjectPtr<UTextBlock>> NativeFieldLabels;
    TArray<ESettingsField> NativeControlFields;
    UPROPERTY(Transient) TArray<TObjectPtr<UTextBlock>> NativeKeyActionLabels;
    UPROPERTY(Transient) TArray<TObjectPtr<UButton>> NativeKeyMappingButtons;
    TArray<FName> NativeKeyActionIds;
    UPROPERTY(Transient) TArray<TObjectPtr<USettingsKeyMappingBinding>> KeyMappingBindings;
    ESettingsTab ActiveTab = ESettingsTab::Rendering;
    FName ListeningKeyActionId = NAME_None;
    TMap<FName, FName> PendingKeyMappings;
    void RefreshKeyMappingButtons();
    void UpdateTabAppearance();
    FText GetKeyMappingButtonText(FName ActionId) const;

    void CollectAssignedWidgetReferences();
    void BindButtonEvents();
    void UnbindButtonEvents();
    void BindAssignedSettingButtons();
    void RegisterValueTextBlock(ESettingsField Field, UTextBlock* TextBlock);
    void BindAssignedSettingButton(ESettingsField Field, UButton* Button);
    void BindFieldButton(ESettingsField Field, UButton* Button);
    void UnbindFieldButton(ESettingsField Field, UButton* Button);
    void RefreshRegisteredControls();
    void UpdateDependentControlStates();
    bool IsSettingFieldInteractable(ESettingsField Field) const;
    void RefreshGeneratedSettingWidgets();
    USettingControlWidget* CreateGeneratedSettingWidget(ESettingsField Field);
    void RemoveControlBinding(ESettingsField Field);
    float GetPendingNumericValue(ESettingsField Field) const;
    void CopySettingsToPending(const UGameSettings* Settings);
    void ApplyPendingToSettings(UGameSettings* Settings) const;
    void CyclePendingValue(ESettingsField Field, int32 Direction);
    bool TryMatchFieldName(const FString& Input, ESettingsField& OutField) const;

    UButton* GetApplyButton() const { return AssignedApplyButton.Get(); }
    UButton* GetConfirmButton() const { return AssignedConfirmButton.Get(); }
    UButton* GetBackButton() const { return AssignedBackButton.Get(); }
    UButton* GetCancelButton() const { return AssignedCancelButton.Get(); }

    FText GetFieldValueTextFromPending(ESettingsField Field) const;
    FText GetQualityText(int32 Value) const;
    FText GetBoolText(bool bValue) const;
    FText GetDynamicGlobalIlluminationMethodText(int32 Value) const;
    FText GetReflectionMethodText(int32 Value) const;

    TWeakObjectPtr<UTextBlock> AssignedTitleText;
    TWeakObjectPtr<UButton> AssignedApplyButton;
    TWeakObjectPtr<UButton> AssignedConfirmButton;
    TWeakObjectPtr<UButton> AssignedBackButton;
    TWeakObjectPtr<UButton> AssignedCancelButton;

    TMap<ESettingsField, TWeakObjectPtr<UTextBlock>> RegisteredValueTextWidgets;
    TMap<ESettingsField, TWeakObjectPtr<UButton>> RegisteredSettingButtons;

    TArray<TWeakObjectPtr<UTextBlock>> ValueTextBlocks;
    TArray<ESettingsField> ValueFields;

    TMap<TWeakObjectPtr<UButton>, ESettingsField> BoundFieldButtons;

    UPROPERTY(Transient)
    TArray<TObjectPtr<USettingsControlBinding>> ControlBindings;

    TWeakObjectPtr<UVerticalBox> AssignedSettingsListBox;

    UPROPERTY(Transient)
    TArray<TObjectPtr<USettingControlWidget>> GeneratedSettingWidgets;

    float PendingMouseSensitivity = 1.0f;
    float PendingMasterVolume = 1.0f;
    float PendingEnvironmentVolume = 1.0f;
    float PendingSfxVolume = 1.0f;
    float PendingWaterVolume = 1.0f;
    float PendingVehicleVolume = 1.0f;
    float PendingScriptVolume = 1.0f;
    float PendingBloomIntensity = 0.675f;
    float PendingBloomThreshold = -1.0f;
    float PendingAmbientOcclusionIntensity = 0.5f;
    int32 PendingExposure = -11;
    float PendingAutoExposureMinEV = -5.0f;
    float PendingAutoExposureMaxEV = 13.0f;
    float PendingAutoExposureSpeedUp = 3.0f;
    float PendingAutoExposureSpeedDown = 1.5f;
    float PendingAutoExposureBias = 0.5f;
    float PendingColorSaturation = 1.0f;
    float PendingColorContrast = 1.0f;
    float PendingColorGamma = 1.0f;
    float PendingWhiteTemp = 6500.0f;
    float PendingSharpenIntensity = 0.0f;
    float PendingMotionBlurAmount = 0.5f;
    float PendingLensFlareIntensity = 0.0f;
    float PendingVignetteIntensity = 0.4f;
    float PendingChromaticAberrationIntensity = 0.0f;
    float PendingFilmGrainIntensity = 0.0f;
    bool bPendingDepthOfField = true;
    bool bPendingGPUOcclusionCulling = true;
    bool bPendingRayTracing = true;
    bool bPendingAdaptiveRayTracingBudget = true;
    bool bPendingHeightFog = true;
    bool bPendingSkyboxCloud = true;
    bool bPendingCloud = true;
    bool bPendingWeatherSurfaceEffect = true;
    bool bPendingWeatherRipples = true;
    bool bPendingUnderwaterShafts = true;
    bool bPendingDarkMode = false;
    bool bPendingFullscreen = false;
    int32 PendingFullscreenResolutionWidth = 0;
    int32 PendingFullscreenResolutionHeight = 0;
    bool bPendingDisplayModeApply = false;
    bool bPendingVSync = false;
    bool bPendingShadows = true;
    bool bPendingTouchInterface = false;
    float PendingTouchButtonScale = 1.0f;
    bool bPendingAutoCameraFollow = false;
    bool bPendingInvertLookX = false;
    bool bPendingInvertLookY = false;
    bool bPendingCinematicMode = false;
    float PendingSimulationDistanceMeters = 150.0f;

    UPROPERTY(Transient)
    TObjectPtr<UBorder> NativeCinematicWarningOverlay;

    void ShowCinematicWarningDialog(bool bShow);
    int32 PendingFrameRateLimit = 0;
    int32 PendingShadowQuality = 2;
    int32 PendingShadowDistanceMeters = 2048;
    int32 PendingTextureQuality = 2;
    int32 PendingMaxTextureResolution = 768;
    int32 PendingViewDistanceQuality = 2;
    int32 PendingMaxRenderDistanceMeters = 8192;
    bool bRefreshingControls = false;
    bool bPendingDeferredSettingsApply = false;
    int32 GetPendingQualityProfileIndex() const;
    void SetPendingQualityProfile(int32 Quality);
    float PendingStreamingDistanceMultiplier = 64.0f;
    float PendingStreamingUnloadDistanceMultiplier = 1.10f;
    float PendingObjectStreamingRadiusMeters = 2048.0f;
    int32 PendingStreamingSceneSpawnBudget = 32;
    int32 PendingStreamingNodeBudgetPerFrame = 256;
    int32 PendingAntiAliasingMethod = 4;
    bool bPendingTAAUpscaling = true;
    int32 PendingRenderScale = 100;
    bool bPendingDynamicResolution = false;
    int32 PendingDynamicResolutionUpscaler = 0;
    int32 PendingDLSSQualityMode = 0;
    int32 PendingDynamicResolutionMinScale = 65;
    int32 PendingDynamicResolutionMaxScale = 100;
    int32 PendingDynamicResolutionTargetFPS = 60;
    int32 PendingAntiAliasingQuality = 2;
    int32 PendingPostProcessingQuality = 2;
    int32 PendingEffectsQuality = 2;
    int32 PendingFoliageQuality = 2;
    int32 PendingShadingQuality = 2;
    int32 PendingGlobalIlluminationQuality = 2;
    int32 PendingReflectionQuality = 2;
    int32 PendingDynamicGlobalIlluminationMethod = 1;
    int32 PendingReflectionMethod = 1;
};
