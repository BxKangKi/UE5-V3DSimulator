// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file SettingsMenuWidget.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "UI/SettingsMenuWidget.h"
#include "Containers/Ticker.h"
#include "UI/WidgetStyleSafety.h"
#include "UI/HUDStyle.h"
#include "Framework/Application/SlateApplication.h"
#include "UObject/UObjectIterator.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"
#include "UI/SettingControlWidget.h"
#include "System/SimulatorFileServices.h"
#include "Blueprint/WidgetTree.h"

#include "Components/ContentWidget.h"
#include "Components/ButtonSlot.h"
#include "Components/Border.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/ScrollBox.h"
#include "Components/SizeBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Setting/GameSettings.h"
#include "Widgets/SWindow.h"
#include "Setting/ShadowDistancePolicy.h"
#include "System/GameManagerSubSystem.h"
#include "InputCoreTypes.h"

namespace
{
    constexpr float BloomStep = 0.25f;
    constexpr float BloomIntensityMin = 0.0f;
    constexpr float BloomIntensityMax = 10.0f;
    constexpr float BloomThresholdMin = -1.0f;
    constexpr float BloomThresholdMax = 10.0f;
    constexpr float AmbientOcclusionStep = 0.25f;
    constexpr float AmbientOcclusionMin = 0.0f;
    constexpr float AmbientOcclusionMax = 5.0f;
    constexpr float MotionBlurMin = 0.0f;
    constexpr float MotionBlurMax = 1.0f;
    constexpr float MotionBlurStep = 0.05f;
    constexpr float LensFlareMin = 0.0f;
    constexpr float LensFlareMax = 2.0f;
    constexpr float LensFlareStep = 0.1f;
    constexpr float VignetteMin = 0.0f;
    constexpr float VignetteMax = 1.0f;
    constexpr float VignetteStep = 0.05f;
    constexpr float ChromaticAberrationMin = 0.0f;
    constexpr float ChromaticAberrationMax = 5.0f;
    constexpr float ChromaticAberrationStep = 0.25f;
    constexpr float FilmGrainMin = 0.0f;
    constexpr float FilmGrainMax = 1.0f;
    constexpr float FilmGrainStep = 0.05f;
    constexpr int32 ExposureAutoValue = -11;
    constexpr int32 ExposureManualMin = -10;
    constexpr int32 ExposureManualMax = 20;
    constexpr int32 QualityMin = 0;
    constexpr int32 QualityMax = 3;
    constexpr int32 ReflectionMethodMin = 0;
    constexpr int32 ReflectionMethodMax = 2;
    constexpr int32 TextureResolutionMin = 256;
    constexpr int32 TextureResolutionMax = 4096;
    constexpr float StreamingDistanceMin = 1.0f;
    constexpr float StreamingDistanceMax = 512.0f;
    constexpr float StreamingDistanceStep = 1.0f;
    constexpr float StreamingUnloadMin = 1.0f;
    constexpr float StreamingUnloadMax = 2.0f;
    constexpr float StreamingUnloadStep = 0.01f;
    constexpr float ObjectRadiusMin = 512.0f;
    constexpr float ObjectRadiusMax = 4096.0f;
    constexpr float ObjectRadiusStep = 64.0f;
    constexpr float SceneSpawnBudgetMin = 1.0f;
    constexpr float SceneSpawnBudgetMax = 32.0f;
    constexpr float SceneSpawnBudgetStep = 1.0f;
    constexpr float NodeBudgetMin = 1.0f;
    constexpr float NodeBudgetMax = 256.0f;
    constexpr float NodeBudgetStep = 1.0f;

    const TArray<ESettingsField>& GetDefaultSettingsFields()
    {
        static const TArray<ESettingsField> Fields = {
            ESettingsField::MouseSensitivity,
            ESettingsField::TouchInterface,
            ESettingsField::TouchButtonScale,
            ESettingsField::AutoCameraFollow,
            ESettingsField::InvertLookX,
            ESettingsField::InvertLookY,
            ESettingsField::DarkMode,
            ESettingsField::Fullscreen,
            ESettingsField::FullscreenResolution,
            ESettingsField::VSync,
            ESettingsField::FrameRateLimit,
            ESettingsField::CinematicMode,
            ESettingsField::QualityProfile,
            ESettingsField::SimulationDistanceMeters,
            ESettingsField::BloomIntensity,
            ESettingsField::BloomThreshold,
            ESettingsField::AmbientOcclusionIntensity,
            ESettingsField::Exposure,
            ESettingsField::AutoExposureMinEV,
            ESettingsField::AutoExposureMaxEV,
            ESettingsField::AutoExposureSpeedUp,
            ESettingsField::AutoExposureSpeedDown,
            ESettingsField::AutoExposureBias,
            ESettingsField::ColorSaturation,
            ESettingsField::ColorContrast,
            ESettingsField::ColorGamma,
            ESettingsField::WhiteTemp,
            ESettingsField::SharpenIntensity,
            ESettingsField::MotionBlurAmount,
            ESettingsField::LensFlareIntensity,
            ESettingsField::VignetteIntensity,
            ESettingsField::ChromaticAberrationIntensity,
            ESettingsField::FilmGrainIntensity,
            ESettingsField::DepthOfField,
            ESettingsField::GPUOcclusionCulling,
            ESettingsField::RayTracing,
            ESettingsField::AdaptiveRayTracingBudget,
            ESettingsField::Shadows,
            ESettingsField::ShadowQuality,
            ESettingsField::ShadowDistanceMeters,
            ESettingsField::TextureQuality,
            ESettingsField::MaxTextureResolution,
            ESettingsField::ViewDistanceQuality,
            ESettingsField::MaxRenderDistanceMeters,
            ESettingsField::AntiAliasingQuality,
            ESettingsField::AntiAliasingMethod,
            ESettingsField::TAAUpscaling,
            ESettingsField::RenderScale,
            ESettingsField::DynamicResolution,
            ESettingsField::DynamicResolutionUpscaler,
            ESettingsField::DLSSQualityMode,
            ESettingsField::DynamicResolutionMinScale,
            ESettingsField::DynamicResolutionMaxScale,
            ESettingsField::DynamicResolutionTargetFPS,
            ESettingsField::PostProcessingQuality,
            ESettingsField::EffectsQuality,
            ESettingsField::FoliageQuality,
            ESettingsField::ShadingQuality,
            ESettingsField::GlobalIlluminationQuality,
            ESettingsField::ReflectionQuality,
            ESettingsField::DynamicGlobalIlluminationMethod,
            ESettingsField::ReflectionMethod,
            // Environments section
            ESettingsField::HeightFog,
            ESettingsField::SkyboxCloud,
            ESettingsField::Cloud,
            ESettingsField::WeatherSurfaceEffect,
            ESettingsField::WeatherRipples,
            ESettingsField::UnderwaterShafts,
            // Audio section
            ESettingsField::MasterVolume,
            ESettingsField::EnvironmentVolume,
            ESettingsField::SfxVolume,
            ESettingsField::WaterVolume,
            ESettingsField::VehicleVolume,
            ESettingsField::ScriptVolume
        };
        return Fields;
    }

    struct FRebindableActionDef
    {
        const TCHAR* ActionId;
        const TCHAR* DisplayLabel;
        FKey DefaultKey;
    };

    const TArray<FRebindableActionDef>& GetRebindableActionDefs()
    {
        static const TArray<FRebindableActionDef> Defs = {
            {TEXT("MoveForward"), TEXT("Move Forward"), EKeys::W},
            {TEXT("MoveBackward"), TEXT("Move Backward"), EKeys::S},
            {TEXT("MoveLeft"), TEXT("Move Left"), EKeys::A},
            {TEXT("MoveRight"), TEXT("Move Right"), EKeys::D},
            {TEXT("Jump"), TEXT("Jump"), EKeys::SpaceBar},
            {TEXT("Sprint"), TEXT("Sprint"), EKeys::LeftShift},
            {TEXT("Crouch"), TEXT("Crouch"), EKeys::LeftControl},
                {TEXT("Interact"), TEXT("Interact"), EKeys::F},
            {TEXT("ToggleFirstPerson"), TEXT("First Person View"), EKeys::C},
            {TEXT("ChangeCharacter"), TEXT("Change Character"), EKeys::U},
            {TEXT("ToggleItemList"), TEXT("Item List / Inventory"), EKeys::E},
            {TEXT("ThrowAway"), TEXT("Throw Away Item"), EKeys::Q},
            {TEXT("Snap"), TEXT("Grid Snap"), EKeys::G},
            {TEXT("Chat"), TEXT("Open Chat"), EKeys::T},
            {TEXT("Pause"), TEXT("Pause Menu"), EKeys::Escape},
            {TEXT("Debug"), TEXT("Debug Overlay"), EKeys::F3}
        };
        return Defs;
    }

    FKey FindDefaultKeyForAction(const FName ActionId)
    {
        for (const FRebindableActionDef& Def : GetRebindableActionDefs())
        {
            if (ActionId == Def.ActionId) return Def.DefaultKey;
        }
        return EKeys::Invalid;
    }

    bool IsControlsTabField(const ESettingsField Field)
    {
        return Field == ESettingsField::MouseSensitivity
            || Field == ESettingsField::TouchInterface
            || Field == ESettingsField::TouchButtonScale
            || Field == ESettingsField::AutoCameraFollow
            || Field == ESettingsField::InvertLookX
            || Field == ESettingsField::InvertLookY;
    }

    bool IsEnvironmentField(const ESettingsField Field)
    {
        return Field == ESettingsField::HeightFog
            || Field == ESettingsField::SkyboxCloud
            || Field == ESettingsField::Cloud
            || Field == ESettingsField::WeatherSurfaceEffect
            || Field == ESettingsField::WeatherRipples
            || Field == ESettingsField::UnderwaterShafts;
    }

    bool IsAudioField(const ESettingsField Field)
    {
        return Field == ESettingsField::MasterVolume
            || Field == ESettingsField::EnvironmentVolume
            || Field == ESettingsField::SfxVolume
            || Field == ESettingsField::WaterVolume
            || Field == ESettingsField::VehicleVolume
            || Field == ESettingsField::ScriptVolume;
    }

    bool IsSubSettingField(const ESettingsField Field)
    {
        return Field == ESettingsField::WeatherRipples
            || Field == ESettingsField::DynamicResolutionUpscaler
            || Field == ESettingsField::DLSSQualityMode
            || Field == ESettingsField::DynamicResolutionMinScale
            || Field == ESettingsField::DynamicResolutionMaxScale
            || Field == ESettingsField::DynamicResolutionTargetFPS;
    }

    bool IsAutomaticStreamingField(const ESettingsField Field)
    {
        switch (Field)
        {
        case ESettingsField::StreamingDistanceMultiplier:
        case ESettingsField::StreamingUnloadDistanceMultiplier:
        case ESettingsField::ObjectStreamingRadiusMeters:
        case ESettingsField::StreamingSceneSpawnBudget:
        case ESettingsField::StreamingNodeBudgetPerFrame:
            return true;
        default:
            return false;
        }
    }

    int32 WrapIndex(int32 Value, int32 MinValue, int32 MaxValue)
    {
        const int32 Count = MaxValue - MinValue + 1;
        if (Count <= 0)
        {
            return MinValue;
        }

        int32 Offset = (Value - MinValue) % Count;
        if (Offset < 0)
        {
            Offset += Count;
        }
        return MinValue + Offset;
    }

    int32 NormalizedDirection(int32 Direction)
    {
        return Direction < 0 ? -1 : 1;
    }

    void CycleInt(int32& Value, int32 MinValue, int32 MaxValue, int32 Direction)
    {
        Value = WrapIndex(Value + NormalizedDirection(Direction), MinValue, MaxValue);
    }

    void CycleTextureResolution(int32& Value, int32 Direction)
    {
        static const int32 Options[] = {256, 512, 768, 1024, 1536, 2048, 4096};
        constexpr int32 OptionCount = sizeof(Options) / sizeof(Options[0]);

        int32 ClosestIndex = 0;
        int32 ClosestDistance = TNumericLimits<int32>::Max();
        for (int32 Index = 0; Index < OptionCount; ++Index)
        {
            const int32 Distance = FMath::Abs(Value - Options[Index]);
            if (Distance < ClosestDistance)
            {
                ClosestDistance = Distance;
                ClosestIndex = Index;
            }
        }

        Value = Options[WrapIndex(ClosestIndex + NormalizedDirection(Direction), 0, OptionCount - 1)];
    }

    void CycleFloat(float& Value, float MinValue, float MaxValue, float Step, int32 Direction)
    {
        const int32 Count = FMath::Max(1, FMath::RoundToInt((MaxValue - MinValue) / Step) + 1);
        int32 CurrentIndex = FMath::RoundToInt((FMath::Clamp(Value, MinValue, MaxValue) - MinValue) / Step);
        CurrentIndex = FMath::Clamp(CurrentIndex, 0, Count - 1);

        int32 NewIndex = (CurrentIndex + NormalizedDirection(Direction)) % Count;
        if (NewIndex < 0)
        {
            NewIndex += Count;
        }

        Value = MinValue + static_cast<float>(NewIndex) * Step;
        Value = FMath::Clamp(Value, MinValue, MaxValue);
    }

    FString NormalizeFieldText(FString Text)
    {
        Text.TrimStartAndEndInline();
        Text.ToLowerInline();
        Text.ReplaceInline(TEXT(" "), TEXT(""));
        Text.ReplaceInline(TEXT("_"), TEXT(""));
        Text.ReplaceInline(TEXT("-"), TEXT(""));
        return Text;
    }

    FString StripValuePart(const FString& Text)
    {
        FString Left;
        FString Right;
        if (Text.Split(TEXT(":"), &Left, &Right))
        {
            return Left;
        }
        return Text;
    }

    FName FieldName(ESettingsField Field)
    {
        switch (Field)
        {
        case ESettingsField::MouseSensitivity: return TEXT("MouseSensitivity");
        case ESettingsField::CinematicMode: return TEXT("CinematicMode");
        case ESettingsField::QualityProfile: return TEXT("QualityProfile");
        case ESettingsField::SimulationDistanceMeters: return TEXT("SimulationDistanceMeters");
        case ESettingsField::BloomIntensity: return TEXT("BloomIntensity");
        case ESettingsField::BloomThreshold: return TEXT("BloomThreshold");
        case ESettingsField::AmbientOcclusionIntensity: return TEXT("AmbientOcclusionIntensity");
        case ESettingsField::Exposure: return TEXT("Exposure");
        case ESettingsField::AutoExposureMinEV: return TEXT("AutoExposureMinEV");
        case ESettingsField::AutoExposureMaxEV: return TEXT("AutoExposureMaxEV");
        case ESettingsField::AutoExposureSpeedUp: return TEXT("AutoExposureSpeedUp");
        case ESettingsField::AutoExposureSpeedDown: return TEXT("AutoExposureSpeedDown");
        case ESettingsField::AutoExposureBias: return TEXT("AutoExposureBias");
        case ESettingsField::ColorSaturation: return TEXT("ColorSaturation");
        case ESettingsField::ColorContrast: return TEXT("ColorContrast");
        case ESettingsField::ColorGamma: return TEXT("ColorGamma");
        case ESettingsField::WhiteTemp: return TEXT("WhiteTemp");
        case ESettingsField::SharpenIntensity: return TEXT("SharpenIntensity");
        case ESettingsField::MotionBlurAmount: return TEXT("MotionBlurAmount");
        case ESettingsField::LensFlareIntensity: return TEXT("LensFlareIntensity");
        case ESettingsField::VignetteIntensity: return TEXT("VignetteIntensity");
        case ESettingsField::ChromaticAberrationIntensity: return TEXT("ChromaticAberrationIntensity");
        case ESettingsField::FilmGrainIntensity: return TEXT("FilmGrainIntensity");
        case ESettingsField::DepthOfField: return TEXT("DepthOfField");
        case ESettingsField::GPUOcclusionCulling: return TEXT("GPUOcclusionCulling");
        case ESettingsField::RayTracing: return TEXT("RayTracing");
        case ESettingsField::AdaptiveRayTracingBudget: return TEXT("AdaptiveRayTracingBudget");
        case ESettingsField::HeightFog: return TEXT("HeightFog");
        case ESettingsField::SkyboxCloud: return TEXT("Cloud");
        case ESettingsField::Cloud: return TEXT("VolumetricCloud");
        case ESettingsField::WeatherSurfaceEffect: return TEXT("WeatherSurfaceEffect");
        case ESettingsField::WeatherRipples: return TEXT("WeatherRipples");
        case ESettingsField::UnderwaterShafts: return TEXT("UnderwaterShafts");
        case ESettingsField::MasterVolume: return TEXT("MasterVolume");
        case ESettingsField::EnvironmentVolume: return TEXT("EnvironmentVolume");
        case ESettingsField::SfxVolume: return TEXT("SfxVolume");
        case ESettingsField::WaterVolume: return TEXT("WaterVolume");
        case ESettingsField::VehicleVolume: return TEXT("VehicleVolume");
        case ESettingsField::ScriptVolume: return TEXT("ScriptVolume");
        case ESettingsField::DarkMode: return TEXT("DarkMode");
        case ESettingsField::Fullscreen: return TEXT("Fullscreen");
        case ESettingsField::FullscreenResolution: return TEXT("FullscreenResolution");
        case ESettingsField::VSync: return TEXT("VSync");
        case ESettingsField::FrameRateLimit: return TEXT("FrameRateLimit");
        case ESettingsField::Shadows: return TEXT("Shadows");
        case ESettingsField::TouchInterface: return TEXT("TouchInterface");
        case ESettingsField::TouchButtonScale: return TEXT("TouchButtonScale");
        case ESettingsField::AutoCameraFollow: return TEXT("AutoCameraFollow");
        case ESettingsField::InvertLookX: return TEXT("InvertLookX");
        case ESettingsField::InvertLookY: return TEXT("InvertLookY");
        case ESettingsField::ShadowQuality: return TEXT("ShadowQuality");
        case ESettingsField::ShadowDistanceMeters: return TEXT("ShadowDistanceMeters");
        case ESettingsField::TextureQuality: return TEXT("TextureQuality");
        case ESettingsField::MaxTextureResolution: return TEXT("MaxTextureResolution");
        case ESettingsField::ViewDistanceQuality: return TEXT("ViewDistanceQuality");
        case ESettingsField::MaxRenderDistanceMeters: return TEXT("MaxRenderDistanceMeters");
        case ESettingsField::StreamingDistanceMultiplier: return TEXT("StreamingDistanceMultiplier");
        case ESettingsField::StreamingUnloadDistanceMultiplier: return TEXT("StreamingUnloadDistanceMultiplier");
        case ESettingsField::ObjectStreamingRadiusMeters: return TEXT("ObjectStreamingRadiusMeters");
        case ESettingsField::StreamingSceneSpawnBudget: return TEXT("StreamingSceneSpawnBudget");
        case ESettingsField::StreamingNodeBudgetPerFrame: return TEXT("StreamingNodeBudgetPerFrame");
        case ESettingsField::AntiAliasingQuality: return TEXT("AntiAliasingQuality");
        case ESettingsField::AntiAliasingMethod: return TEXT("AntiAliasingMethod");
        case ESettingsField::TAAUpscaling: return TEXT("TAAUpscaling");
        case ESettingsField::RenderScale: return TEXT("RenderScale");
        case ESettingsField::DynamicResolution: return TEXT("DynamicResolution");
        case ESettingsField::DynamicResolutionUpscaler: return TEXT("DynamicResolutionUpscaler");
        case ESettingsField::DLSSQualityMode: return TEXT("DLSSQualityMode");
        case ESettingsField::DynamicResolutionMinScale: return TEXT("DynamicResolutionMinScale");
        case ESettingsField::DynamicResolutionMaxScale: return TEXT("DynamicResolutionMaxScale");
        case ESettingsField::DynamicResolutionTargetFPS: return TEXT("DynamicResolutionTargetFPS");
        case ESettingsField::PostProcessingQuality: return TEXT("PostProcessingQuality");
        case ESettingsField::EffectsQuality: return TEXT("EffectsQuality");
        case ESettingsField::FoliageQuality: return TEXT("FoliageQuality");
        case ESettingsField::ShadingQuality: return TEXT("ShadingQuality");
        case ESettingsField::GlobalIlluminationQuality: return TEXT("GlobalIlluminationQuality");
        case ESettingsField::ReflectionQuality: return TEXT("ReflectionQuality");
        case ESettingsField::DynamicGlobalIlluminationMethod: return TEXT("DynamicGlobalIlluminationMethod");
        case ESettingsField::ReflectionMethod: return TEXT("ReflectionMethod");
        default: return NAME_None;
        }
    }
}

void USettingsControlBinding::BindSlider(
    USettingsMenuWidget* InOwner, ESettingsField InField, USlider* InSlider)
{
    Unbind();
    OwnerWidget = InOwner;
    Field = InField;
    Slider = InSlider;
    if (IsValid(Slider))
    {
        Slider->OnValueChanged.RemoveDynamic(this, &USettingsControlBinding::HandleSliderValueChanged);
        Slider->OnValueChanged.AddDynamic(this, &USettingsControlBinding::HandleSliderValueChanged);
    }
}

void USettingsControlBinding::BindDropdown(
    USettingsMenuWidget* InOwner, ESettingsField InField, UComboBoxString* InDropdown)
{
    Unbind();
    OwnerWidget = InOwner;
    Field = InField;
    Dropdown = InDropdown;
    if (IsValid(Dropdown))
    {
        Dropdown->OnSelectionChanged.RemoveDynamic(this, &USettingsControlBinding::HandleDropdownSelectionChanged);
        Dropdown->OnSelectionChanged.AddDynamic(this, &USettingsControlBinding::HandleDropdownSelectionChanged);
    }
}

void USettingsControlBinding::BindToggle(
    USettingsMenuWidget* InOwner, ESettingsField InField, UButton* InButton)
{
    Unbind();
    OwnerWidget = InOwner;
    Field = InField;
    ToggleButton = InButton;
    if (IsValid(ToggleButton))
    {
        ToggleButton->OnClicked.RemoveDynamic(this, &USettingsControlBinding::HandleToggleClicked);
        ToggleButton->OnClicked.AddDynamic(this, &USettingsControlBinding::HandleToggleClicked);
    }
}

void USettingsControlBinding::Unbind()
{
    if (IsValid(Slider))
    {
        Slider->OnValueChanged.RemoveDynamic(this, &USettingsControlBinding::HandleSliderValueChanged);
    }
    if (IsValid(Dropdown))
    {
        Dropdown->OnSelectionChanged.RemoveDynamic(this, &USettingsControlBinding::HandleDropdownSelectionChanged);
    }
    if (IsValid(ToggleButton))
    {
        ToggleButton->OnClicked.RemoveDynamic(this, &USettingsControlBinding::HandleToggleClicked);
    }
    Slider = nullptr;
    Dropdown = nullptr;
    ToggleButton = nullptr;
    OwnerWidget = nullptr;
}

void USettingsControlBinding::HandleSliderValueChanged(const float Value)
{
    if (IsValid(OwnerWidget))
    {
        OwnerWidget->SetSettingFromSliderValue(Field, Value);
    }
}

void USettingsControlBinding::HandleDropdownSelectionChanged(
    FString SelectedItem, ESelectInfo::Type SelectionType)
{
    if (SelectionType != ESelectInfo::Direct && IsValid(OwnerWidget))
    {
        OwnerWidget->SetSettingFromDropdownSelection(Field, SelectedItem);
    }
}

void USettingsControlBinding::HandleToggleClicked()
{
    if (IsValid(OwnerWidget))
    {
        OwnerWidget->ToggleSettingFromUI(Field);
    }
}

UObject* USettingsControlBinding::GetControlObject() const
{
    if (IsValid(Slider)) return Slider.Get();
    if (IsValid(Dropdown)) return Dropdown.Get();
    return ToggleButton.Get();
}

void USettingsKeyMappingBinding::BindButton(USettingsMenuWidget* InOwner, const FName InActionId, UButton* InButton)
{
    Unbind();
    OwnerWidget = InOwner;
    ActionId = InActionId;
    Button = InButton;
    if (IsValid(Button))
    {
        Button->OnClicked.RemoveDynamic(this, &USettingsKeyMappingBinding::HandleClicked);
        Button->OnClicked.AddDynamic(this, &USettingsKeyMappingBinding::HandleClicked);
    }
}

void USettingsKeyMappingBinding::Unbind()
{
    if (IsValid(Button))
    {
        Button->OnClicked.RemoveDynamic(this, &USettingsKeyMappingBinding::HandleClicked);
    }
    Button = nullptr;
    OwnerWidget = nullptr;
    ActionId = NAME_None;
}

void USettingsSectionButtonBinding::BindButton(USettingsMenuWidget* InOwner, const ESettingsTab InTab, const int32 InSectionIndex, UButton* InButton)
{
    Unbind();
    OwnerWidget = InOwner;
    TargetTab = InTab;
    SectionIndex = InSectionIndex;
    Button = InButton;
    if (IsValid(Button))
    {
        Button->OnClicked.RemoveDynamic(this, &USettingsSectionButtonBinding::HandleClicked);
        Button->OnClicked.AddDynamic(this, &USettingsSectionButtonBinding::HandleClicked);
    }
}

void USettingsSectionButtonBinding::Unbind()
{
    if (IsValid(Button))
    {
        Button->OnClicked.RemoveDynamic(this, &USettingsSectionButtonBinding::HandleClicked);
    }
    Button = nullptr;
    OwnerWidget = nullptr;
    SectionIndex = INDEX_NONE;
}

void USettingsSectionButtonBinding::HandleClicked()
{
    if (IsValid(OwnerWidget))
    {
        OwnerWidget->OpenSettingsSection(TargetTab, SectionIndex);
    }
}

void USettingsKeyMappingBinding::HandleClicked()
{
    if (IsValid(OwnerWidget) && !ActionId.IsNone())
    {
        OwnerWidget->BeginListeningForKeyMapping(ActionId);
    }
}

void USettingsCycleButton::SetupCycleButton(USettingsMenuWidget* InOwner, ESettingsField InField, int32 InDirection)
{
    OwnerWidget = InOwner;
    Field = InField;
    Direction = InDirection;
    if (IsAutomaticStreamingField(Field))
    {
        SetVisibility(ESlateVisibility::Collapsed);
        OnClicked.RemoveDynamic(this, &USettingsCycleButton::HandleClicked);
        return;
    }
    OnClicked.RemoveDynamic(this, &USettingsCycleButton::HandleClicked);
    OnClicked.AddDynamic(this, &USettingsCycleButton::HandleClicked);
    RefreshDisplayedText();
}

void USettingsCycleButton::RefreshDisplayedText()
{
    if (OwnerWidget)
    {
        OwnerWidget->SetButtonTextFromUI(this, OwnerWidget->GetSettingButtonText(Field));
    }
}

void USettingsCycleButton::HandleClicked()
{
    if (OwnerWidget)
    {
        OwnerWidget->CycleSettingValueFromUI(Field, Direction);
        RefreshDisplayedText();
    }
}

USettingsMenuWidget::USettingsMenuWidget(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
    SetIsFocusable(true);
    BodyFontSize = 24;
    TitleFontSize = 100;
    ButtonHeight = 64.f;
    FontOutlineSize = 0;
}

void USettingsMenuWidget::NativeConstruct()
{
    Super::NativeConstruct();

#if WITH_EDITOR
    if (IsDesignTime()) return;
#endif
    // Explicit custom layouts may opt into the same native rows through a named or assigned host.
    if (!IsUsingNativeLayout())
    {
        if (!AssignedSettingsListBox.IsValid())
            AssignedSettingsListBox = Cast<UVerticalBox>(GetWidgetFromName(TEXT("SettingsList")));
        if (!AssignedBackButton.IsValid())
            SetBackButton(Cast<UButton>(GetWidgetFromName(TEXT("Back"))));
    }
    CollectAssignedWidgetReferences();
    BindButtonEvents();
    InitializeSettingsFromSavedData();
}

void USettingsMenuWidget::NativeDestruct()
{
    ClearGeneratedSettingWidgets();
    AssignedSettingsListBox.Reset();
    UnbindButtonEvents();
    BoundFieldButtons.Empty();
    AssignedTitleText.Reset();
    AssignedApplyButton.Reset();
    AssignedConfirmButton.Reset();
    AssignedBackButton.Reset();
    AssignedCancelButton.Reset();
    RegisteredValueTextWidgets.Empty();
    RegisteredSettingButtons.Empty();
    ValueTextBlocks.Empty();
    ValueFields.Empty();
    for (USettingsControlBinding* Binding : ControlBindings)
    {
        if (IsValid(Binding)) Binding->Unbind();
    }
    ControlBindings.Empty();
    for (USettingsKeyMappingBinding* Binding : KeyMappingBindings)
    {
        if (IsValid(Binding)) Binding->Unbind();
    }
    KeyMappingBindings.Empty();
    for (USettingsSectionButtonBinding* Binding : SectionButtonBindings)
    {
        if (IsValid(Binding)) Binding->Unbind();
    }
    SectionButtonBindings.Empty();
    if (IsValid(NativeRenderingTabButton))
    {
        NativeRenderingTabButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::HandleRenderingTabClicked);
    }
    if (IsValid(NativeAudioTabButton))
    {
        NativeAudioTabButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::HandleAudioTabClicked);
    }
    if (IsValid(NativeControlsTabButton))
    {
        NativeControlsTabButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::HandleControlsTabClicked);
    }
    if (IsValid(NativeAboutTabButton))
    {
        NativeAboutTabButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::HandleAboutTabClicked);
    }
    if (IsValid(NativeRenderingSectionBackButton))
    {
        NativeRenderingSectionBackButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::HandleRenderingSectionBackClicked);
    }
    if (IsValid(NativeControlsSectionBackButton))
    {
        NativeControlsSectionBackButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::HandleControlsSectionBackClicked);
    }
    if (IsValid(NativeResetKeyMappingsButton))
    {
        NativeResetKeyMappingsButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::ResetKeyMappingsFromUI);
    }
    ListeningKeyActionId = NAME_None;
    Super::NativeDestruct();
}

void USettingsMenuWidget::SetTitleText(UTextBlock* InTitleText)
{
    if (!AcceptWidgetAssignment(InTitleText)) return;
    AssignedTitleText = InTitleText;
}

void USettingsMenuWidget::SetApplyButton(UButton* InButton)
{
    if (!AcceptWidgetAssignment(InButton)) return;
    if (UButton* Button = AssignedApplyButton.Get())
    {
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::ApplyAndSaveSettingsFromUI);
    }

    AssignedApplyButton = InButton;
    if (IsValid(InButton))
    {
        InButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::ApplyAndSaveSettingsFromUI);
        InButton->OnClicked.AddDynamic(this, &USettingsMenuWidget::ApplyAndSaveSettingsFromUI);
    }
}

void USettingsMenuWidget::SetConfirmButton(UButton* InButton)
{
    if (!AcceptWidgetAssignment(InButton)) return;
    if (UButton* Button = AssignedConfirmButton.Get())
    {
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::ConfirmSettingsFromUI);
    }

    AssignedConfirmButton = InButton;
    if (IsValid(InButton) && InButton != GetApplyButton())
    {
        InButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::ConfirmSettingsFromUI);
        InButton->OnClicked.AddDynamic(this, &USettingsMenuWidget::ConfirmSettingsFromUI);
    }
}

void USettingsMenuWidget::SetBackButton(UButton* InButton)
{
    if (!AcceptWidgetAssignment(InButton)) return;
    if (UButton* Button = AssignedBackButton.Get())
    {
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CloseSettingsFromUI);
    }

    AssignedBackButton = InButton;
    if (IsValid(InButton))
    {
        InButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CloseSettingsFromUI);
        InButton->OnClicked.AddDynamic(this, &USettingsMenuWidget::CloseSettingsFromUI);
    }
}

void USettingsMenuWidget::SetCancelButton(UButton* InButton)
{
    if (!AcceptWidgetAssignment(InButton)) return;
    if (UButton* Button = AssignedCancelButton.Get())
    {
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CloseSettingsFromUI);
    }

    AssignedCancelButton = InButton;
    if (IsValid(InButton) && InButton != GetBackButton())
    {
        InButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CloseSettingsFromUI);
        InButton->OnClicked.AddDynamic(this, &USettingsMenuWidget::CloseSettingsFromUI);
    }
}


void USettingsMenuWidget::SetSettingsListBox(UVerticalBox* InVerticalBox)
{
    if (IsUsingNativeLayout()) return;
    if (AssignedSettingsListBox.Get() == InVerticalBox)
    {
        RebuildGeneratedSettingWidgets();
        return;
    }

    ClearGeneratedSettingWidgets();
    AssignedSettingsListBox = InVerticalBox;
    RebuildGeneratedSettingWidgets();
}

void USettingsMenuWidget::ClearGeneratedSettingWidgets()
{
    // Remove only rows we created. A custom Blueprint may also place headings/spacers in the host.
    for (USettingControlWidget* Row : GeneratedSettingWidgets)
    {
        if (IsValid(Row))
        {
            // Detached rows retained by an external graph must not keep editing this menu.
            Row->ConfigureSetting(nullptr, Row->GetSettingField());
            Row->RemoveFromParent();
        }
    }
    GeneratedSettingWidgets.Empty();
}

USettingControlWidget* USettingsMenuWidget::CreateGeneratedSettingWidget(ESettingsField Field)
{
    UClass* WidgetClass = nullptr;
    // Selecting a native class cannot trigger package IO or run a component Blueprint graph.
    switch (GetSettingControlType(Field))
    {
    case ESettingsControlType::Toggle: WidgetClass = UBooleanSettingWidget::StaticClass(); break;
    case ESettingsControlType::Slider: WidgetClass = UFloatSettingWidget::StaticClass(); break;
    case ESettingsControlType::Dropdown: WidgetClass = UEnumSettingWidget::StaticClass(); break;
    default: return nullptr;
    }

    return Cast<USettingControlWidget>(
        UUserWidget::CreateWidgetInstance(*this, WidgetClass, NAME_None));
}

void USettingsMenuWidget::RebuildGeneratedSettingWidgets()
{
#if WITH_EDITOR
    if (IsUsingNativeLayout() || IsDesignTime()) return;
#else
    if (IsUsingNativeLayout()) return;
#endif
    if (!AssignedSettingsListBox.IsValid())
        AssignedSettingsListBox = Cast<UVerticalBox>(GetWidgetFromName(TEXT("SettingsList")));
    UVerticalBox* Host = AssignedSettingsListBox.Get();
    if (!IsValid(Host))
    {
        FSimulatorFileServices::WriteLogAsync(TEXT("UI"), FString::Printf(
            TEXT("Settings host missing. Widget=%s Root=%s"), *GetClass()->GetPathName(), *GetNameSafe(GetRootWidget())));
        return;
    }

    ClearGeneratedSettingWidgets();

    for (ESettingsField Field : GetDefaultSettingsFields())
    {
        USettingControlWidget* Row = CreateGeneratedSettingWidget(Field);
        if (!IsValid(Row))
        {
            const ESettingsControlType ControlType = GetSettingControlType(Field);
            UE_LOG(LogTemp, Verbose,
                TEXT("Cannot create native settings row for field %s (control type %d)."),
                *FieldName(Field).ToString(), static_cast<int32>(ControlType));
            continue;
        }

        // Supply metadata before the row's Slate tree and Construct events can run.
        Row->ApplyControlTheme(FontObject, FontOutlineSize, TextColor, ButtonColor, HoveredButtonTint, ButtonHeight);
        Row->ConfigureSetting(this, Field);
        Host->AddChildToVerticalBox(Row);
        GeneratedSettingWidgets.Add(Row);
    }
    FSimulatorFileServices::WriteLogAsync(TEXT("UI"), FString::Printf(
        TEXT("Settings rows=%d Host=%s"), GeneratedSettingWidgets.Num(), *GetNameSafe(Host)));
}

void USettingsMenuWidget::RefreshGeneratedSettingWidgets()
{
    for (USettingControlWidget* Widget : GeneratedSettingWidgets)
    {
        if (IsValid(Widget))
        {
            Widget->RefreshSettingWidget();
        }
    }
}

void USettingsMenuWidget::RegisterSettingValueText(ESettingsField Field, UTextBlock* InTextBlock)
{
    if (!AcceptWidgetAssignment(InTextBlock)) return;
    if (IsAutomaticStreamingField(Field))
    {
        if (IsValid(InTextBlock)) InTextBlock->SetVisibility(ESlateVisibility::Collapsed);
        RegisteredValueTextWidgets.Remove(Field);
        return;
    }
    if (IsValid(InTextBlock))
    {
        RegisteredValueTextWidgets.FindOrAdd(Field) = InTextBlock;
    }
    else
    {
        RegisteredValueTextWidgets.Remove(Field);
    }

    CollectAssignedWidgetReferences();
    RefreshSettingsValues();
}

void USettingsMenuWidget::RegisterSettingButton(ESettingsField Field, UButton* InButton)
{
    if (!AcceptWidgetAssignment(InButton)) return;
    if (IsAutomaticStreamingField(Field))
    {
        if (IsValid(InButton)) InButton->SetVisibility(ESlateVisibility::Collapsed);
        RegisteredSettingButtons.Remove(Field);
        return;
    }
    if (TWeakObjectPtr<UButton>* ExistingButtonPtr = RegisteredSettingButtons.Find(Field))
    {
        if (UButton* ExistingButton = ExistingButtonPtr->Get())
        {
            UnbindFieldButton(Field, ExistingButton);
            BoundFieldButtons.Remove(TWeakObjectPtr<UButton>(ExistingButton));
        }
    }

    if (IsValid(InButton))
    {
        RegisteredSettingButtons.FindOrAdd(Field) = InButton;
        BindFieldButton(Field, InButton);
    }
    else
    {
        RegisteredSettingButtons.Remove(Field);
    }

    RefreshSettingsValues();
}

void USettingsMenuWidget::RegisterSettingSlider(ESettingsField Field, USlider* InSlider)
{
    if (!AcceptWidgetAssignment(InSlider)) return;
    if (IsAutomaticStreamingField(Field))
    {
        if (IsValid(InSlider)) InSlider->SetVisibility(ESlateVisibility::Collapsed);
        RemoveControlBinding(Field);
        return;
    }
    RemoveControlBinding(Field);
    if (!IsValid(InSlider))
    {
        return;
    }
    if (GetSettingControlType(Field) != ESettingsControlType::Slider)
    {
        UE_LOG(LogTemp, Warning, TEXT("Settings field %s is not a slider field."), *FieldName(Field).ToString());
        return;
    }

    float MinValue = 0.0f;
    float MaxValue = 1.0f;
    float Step = 0.01f;
    if (!GetSettingSliderRange(Field, MinValue, MaxValue, Step))
    {
        return;
    }
    InSlider->SetMinValue(MinValue);
    InSlider->SetMaxValue(MaxValue);
    InSlider->SetStepSize(Step);

    USettingsControlBinding* Binding = NewObject<USettingsControlBinding>(this);
    if (IsValid(Binding))
    {
        Binding->BindSlider(this, Field, InSlider);
        ControlBindings.Add(Binding);
    }
    RefreshRegisteredControls();
}

void USettingsMenuWidget::RegisterSettingDropdown(ESettingsField Field, UComboBoxString* InDropdown)
{
    if (!AcceptWidgetAssignment(InDropdown)) return;
    if (IsAutomaticStreamingField(Field))
    {
        if (IsValid(InDropdown)) InDropdown->SetVisibility(ESlateVisibility::Collapsed);
        RemoveControlBinding(Field);
        return;
    }
    RemoveControlBinding(Field);
    if (!IsValid(InDropdown))
    {
        return;
    }
    if (GetSettingControlType(Field) != ESettingsControlType::Dropdown)
    {
        UE_LOG(LogTemp, Warning, TEXT("Settings field %s is not a dropdown field."), *FieldName(Field).ToString());
        return;
    }

    InDropdown->ClearOptions();
    for (const FText& Option : GetSettingOptionTexts(Field))
    {
        InDropdown->AddOption(Option.ToString());
    }

    USettingsControlBinding* Binding = NewObject<USettingsControlBinding>(this);
    if (IsValid(Binding))
    {
        Binding->BindDropdown(this, Field, InDropdown);
        ControlBindings.Add(Binding);
    }
    RefreshRegisteredControls();
}

void USettingsMenuWidget::RegisterSettingToggleButton(ESettingsField Field, UButton* InButton)
{
    if (!AcceptWidgetAssignment(InButton)) return;
    if (IsAutomaticStreamingField(Field))
    {
        if (IsValid(InButton)) InButton->SetVisibility(ESlateVisibility::Collapsed);
        RemoveControlBinding(Field);
        return;
    }
    RemoveControlBinding(Field);
    if (!IsValid(InButton))
    {
        return;
    }
    if (GetSettingControlType(Field) != ESettingsControlType::Toggle)
    {
        UE_LOG(LogTemp, Warning, TEXT("Settings field %s is not a toggle field."), *FieldName(Field).ToString());
        return;
    }

    USettingsControlBinding* Binding = NewObject<USettingsControlBinding>(this);
    if (IsValid(Binding))
    {
        Binding->BindToggle(this, Field, InButton);
        ControlBindings.Add(Binding);
    }
    RefreshRegisteredControls();
}

void USettingsMenuWidget::UnregisterSettingControl(ESettingsField Field)
{
    RemoveControlBinding(Field);
}

ESettingsControlType USettingsMenuWidget::GetSettingControlType(ESettingsField Field) const
{
    switch (Field)
    {
    case ESettingsField::RayTracing:
    case ESettingsField::AdaptiveRayTracingBudget:
    case ESettingsField::HeightFog:
    case ESettingsField::SkyboxCloud:
    case ESettingsField::Cloud:
    case ESettingsField::WeatherSurfaceEffect:
    case ESettingsField::WeatherRipples:
    case ESettingsField::UnderwaterShafts:
    case ESettingsField::DepthOfField:
    case ESettingsField::GPUOcclusionCulling:
    case ESettingsField::DarkMode:
    case ESettingsField::Fullscreen:
    case ESettingsField::VSync:
    case ESettingsField::Shadows:
    case ESettingsField::TouchInterface:
    case ESettingsField::AutoCameraFollow:
    case ESettingsField::InvertLookX:
    case ESettingsField::InvertLookY:
    case ESettingsField::CinematicMode:
    case ESettingsField::TAAUpscaling:
    case ESettingsField::DynamicResolution:
        return ESettingsControlType::Toggle;

    case ESettingsField::MouseSensitivity:
    case ESettingsField::TouchButtonScale:
    case ESettingsField::MasterVolume:
    case ESettingsField::EnvironmentVolume:
    case ESettingsField::SfxVolume:
    case ESettingsField::WaterVolume:
    case ESettingsField::VehicleVolume:
    case ESettingsField::ScriptVolume:
    case ESettingsField::BloomIntensity:
    case ESettingsField::BloomThreshold:
    case ESettingsField::MotionBlurAmount:
    case ESettingsField::LensFlareIntensity:
    case ESettingsField::VignetteIntensity:
    case ESettingsField::ChromaticAberrationIntensity:
    case ESettingsField::FilmGrainIntensity:
    case ESettingsField::AmbientOcclusionIntensity:
    case ESettingsField::AutoExposureMinEV:
    case ESettingsField::AutoExposureMaxEV:
    case ESettingsField::AutoExposureSpeedUp:
    case ESettingsField::AutoExposureSpeedDown:
    case ESettingsField::AutoExposureBias:
    case ESettingsField::ColorSaturation:
    case ESettingsField::ColorContrast:
    case ESettingsField::ColorGamma:
    case ESettingsField::WhiteTemp:
    case ESettingsField::SharpenIntensity:
    case ESettingsField::StreamingDistanceMultiplier:
    case ESettingsField::StreamingUnloadDistanceMultiplier:
    case ESettingsField::SimulationDistanceMeters:
    case ESettingsField::ObjectStreamingRadiusMeters:
    case ESettingsField::StreamingSceneSpawnBudget:
    case ESettingsField::StreamingNodeBudgetPerFrame:
    case ESettingsField::RenderScale:
    case ESettingsField::DynamicResolutionMinScale:
    case ESettingsField::DynamicResolutionMaxScale:
        return ESettingsControlType::Slider;

    default:
        return ESettingsControlType::Dropdown;
    }
}

bool USettingsMenuWidget::GetSettingSliderRange(
    ESettingsField Field, float& OutMin, float& OutMax, float& OutStep) const
{
    switch (Field)
    {
    case ESettingsField::MouseSensitivity:
        OutMin = 0.05f; OutMax = 5.0f; OutStep = 0.05f; return true;
    case ESettingsField::MasterVolume:
    case ESettingsField::EnvironmentVolume:
    case ESettingsField::SfxVolume:
    case ESettingsField::WaterVolume:
    case ESettingsField::VehicleVolume:
    case ESettingsField::ScriptVolume:
        OutMin = 0.0f; OutMax = 1.0f; OutStep = 0.05f; return true;
    case ESettingsField::TouchButtonScale:
        OutMin = 0.50f; OutMax = 2.00f; OutStep = 0.05f; return true;
    case ESettingsField::BloomIntensity:
        OutMin = BloomIntensityMin; OutMax = BloomIntensityMax; OutStep = 0.01f; return true;
    case ESettingsField::BloomThreshold:
        OutMin = BloomThresholdMin; OutMax = BloomThresholdMax; OutStep = 0.01f; return true;
    case ESettingsField::MotionBlurAmount:
        OutMin = MotionBlurMin; OutMax = MotionBlurMax; OutStep = MotionBlurStep; return true;
    case ESettingsField::LensFlareIntensity:
        OutMin = LensFlareMin; OutMax = LensFlareMax; OutStep = LensFlareStep; return true;
    case ESettingsField::VignetteIntensity:
        OutMin = VignetteMin; OutMax = VignetteMax; OutStep = VignetteStep; return true;
    case ESettingsField::ChromaticAberrationIntensity:
        OutMin = ChromaticAberrationMin; OutMax = ChromaticAberrationMax; OutStep = ChromaticAberrationStep; return true;
    case ESettingsField::FilmGrainIntensity:
        OutMin = FilmGrainMin; OutMax = FilmGrainMax; OutStep = FilmGrainStep; return true;
    case ESettingsField::AmbientOcclusionIntensity:
        OutMin = AmbientOcclusionMin; OutMax = AmbientOcclusionMax; OutStep = 0.01f; return true;
    case ESettingsField::AutoExposureMinEV:
        OutMin = -10.0f; OutMax = 10.0f; OutStep = 0.5f; return true;
    case ESettingsField::AutoExposureMaxEV:
        OutMin = -10.0f; OutMax = 20.0f; OutStep = 0.5f; return true;
    case ESettingsField::AutoExposureSpeedUp:
        OutMin = 0.1f; OutMax = 20.0f; OutStep = 0.5f; return true;
    case ESettingsField::AutoExposureSpeedDown:
        OutMin = 0.1f; OutMax = 20.0f; OutStep = 0.5f; return true;
    case ESettingsField::AutoExposureBias:
        OutMin = -4.0f; OutMax = 4.0f; OutStep = 0.1f; return true;
    case ESettingsField::ColorSaturation:
        OutMin = 0.0f; OutMax = 2.0f; OutStep = 0.05f; return true;
    case ESettingsField::ColorContrast:
        OutMin = 0.5f; OutMax = 2.0f; OutStep = 0.05f; return true;
    case ESettingsField::ColorGamma:
        OutMin = 0.5f; OutMax = 2.0f; OutStep = 0.05f; return true;
    case ESettingsField::WhiteTemp:
        OutMin = 3000.0f; OutMax = 10000.0f; OutStep = 250.0f; return true;
    case ESettingsField::SharpenIntensity:
        OutMin = 0.0f; OutMax = 2.0f; OutStep = 0.1f; return true;
    case ESettingsField::StreamingDistanceMultiplier:
        OutMin = StreamingDistanceMin; OutMax = StreamingDistanceMax; OutStep = StreamingDistanceStep; return true;
    case ESettingsField::StreamingUnloadDistanceMultiplier:
        OutMin = StreamingUnloadMin; OutMax = StreamingUnloadMax; OutStep = StreamingUnloadStep; return true;
    case ESettingsField::SimulationDistanceMeters:
        OutMin = 50.0f; OutMax = 1000.0f; OutStep = 25.0f; return true;
    case ESettingsField::ObjectStreamingRadiusMeters:
        OutMin = ObjectRadiusMin; OutMax = ObjectRadiusMax; OutStep = ObjectRadiusStep; return true;
    case ESettingsField::StreamingSceneSpawnBudget:
        OutMin = SceneSpawnBudgetMin; OutMax = SceneSpawnBudgetMax; OutStep = SceneSpawnBudgetStep; return true;
    case ESettingsField::StreamingNodeBudgetPerFrame:
        OutMin = NodeBudgetMin; OutMax = NodeBudgetMax; OutStep = NodeBudgetStep; return true;
    case ESettingsField::RenderScale:
        OutMin = 50.0f; OutMax = 200.0f; OutStep = 5.0f; return true;
    case ESettingsField::DynamicResolutionMinScale:
    case ESettingsField::DynamicResolutionMaxScale:
        OutMin = 20.0f; OutMax = 100.0f; OutStep = 5.0f; return true;
    default:
        OutMin = 0.0f; OutMax = 1.0f; OutStep = 0.01f; return false;
    }
}


bool USettingsMenuWidget::GetPendingBooleanSettingValue(ESettingsField Field) const
{
    switch (Field)
    {
    case ESettingsField::RayTracing: return bPendingRayTracing;
    case ESettingsField::AdaptiveRayTracingBudget: return bPendingAdaptiveRayTracingBudget;
    case ESettingsField::HeightFog: return bPendingHeightFog;
    case ESettingsField::SkyboxCloud: return bPendingSkyboxCloud;
    case ESettingsField::Cloud: return bPendingCloud;
    case ESettingsField::WeatherSurfaceEffect: return bPendingWeatherSurfaceEffect;
    case ESettingsField::WeatherRipples: return bPendingWeatherRipples;
    case ESettingsField::UnderwaterShafts: return bPendingUnderwaterShafts;
    case ESettingsField::DepthOfField: return bPendingDepthOfField;
    case ESettingsField::GPUOcclusionCulling: return bPendingGPUOcclusionCulling;
    case ESettingsField::DarkMode: return bPendingDarkMode;
    case ESettingsField::Fullscreen: return bPendingFullscreen;
    case ESettingsField::VSync: return bPendingVSync;
    case ESettingsField::Shadows: return bPendingShadows;
    case ESettingsField::TouchInterface: return bPendingTouchInterface;
    case ESettingsField::AutoCameraFollow: return bPendingAutoCameraFollow;
    case ESettingsField::InvertLookX: return bPendingInvertLookX;
    case ESettingsField::InvertLookY: return bPendingInvertLookY;
    case ESettingsField::CinematicMode: return bPendingCinematicMode;
    case ESettingsField::TAAUpscaling: return bPendingTAAUpscaling;
    case ESettingsField::DynamicResolution: return bPendingDynamicResolution;
    default: return false;
    }
}

float USettingsMenuWidget::GetPendingNumericSettingValue(ESettingsField Field) const
{
    return GetPendingNumericValue(Field);
}

void USettingsMenuWidget::SetSettingFromSliderValue(ESettingsField Field, const float Value)
{
    if (bRefreshingControls || !FMath::IsFinite(Value)) return;
    switch (Field)
    {
    case ESettingsField::MouseSensitivity:
        PendingMouseSensitivity = FMath::Clamp(Value, 0.05f, 5.0f); break;
    case ESettingsField::MasterVolume:
        PendingMasterVolume = FMath::Clamp(Value, 0.0f, 1.0f); break;
    case ESettingsField::EnvironmentVolume:
        PendingEnvironmentVolume = FMath::Clamp(Value, 0.0f, 1.0f); break;
    case ESettingsField::SfxVolume:
        PendingSfxVolume = FMath::Clamp(Value, 0.0f, 1.0f); break;
    case ESettingsField::WaterVolume:
        PendingWaterVolume = FMath::Clamp(Value, 0.0f, 1.0f); break;
    case ESettingsField::VehicleVolume:
        PendingVehicleVolume = FMath::Clamp(Value, 0.0f, 1.0f); break;
    case ESettingsField::ScriptVolume:
        PendingScriptVolume = FMath::Clamp(Value, 0.0f, 1.0f); break;
    case ESettingsField::TouchButtonScale:
        PendingTouchButtonScale = FMath::Clamp(Value, 0.50f, 2.00f); break;
    case ESettingsField::BloomIntensity:
        PendingBloomIntensity = FMath::Clamp(Value, BloomIntensityMin, BloomIntensityMax); break;
    case ESettingsField::BloomThreshold:
        PendingBloomThreshold = FMath::Clamp(Value, BloomThresholdMin, BloomThresholdMax); break;
    case ESettingsField::MotionBlurAmount:
        PendingMotionBlurAmount = FMath::Clamp(Value, MotionBlurMin, MotionBlurMax); break;
    case ESettingsField::LensFlareIntensity:
        PendingLensFlareIntensity = FMath::Clamp(Value, LensFlareMin, LensFlareMax); break;
    case ESettingsField::VignetteIntensity:
        PendingVignetteIntensity = FMath::Clamp(Value, VignetteMin, VignetteMax); break;
    case ESettingsField::ChromaticAberrationIntensity:
        PendingChromaticAberrationIntensity = FMath::Clamp(Value, ChromaticAberrationMin, ChromaticAberrationMax); break;
    case ESettingsField::FilmGrainIntensity:
        PendingFilmGrainIntensity = FMath::Clamp(Value, FilmGrainMin, FilmGrainMax); break;
    case ESettingsField::AmbientOcclusionIntensity:
        PendingAmbientOcclusionIntensity = FMath::Clamp(Value, AmbientOcclusionMin, AmbientOcclusionMax); break;
    case ESettingsField::AutoExposureMinEV:
        PendingAutoExposureMinEV = FMath::Clamp(Value, -10.0f, 10.0f);
        if (PendingAutoExposureMaxEV < PendingAutoExposureMinEV) PendingAutoExposureMaxEV = PendingAutoExposureMinEV;
        break;
    case ESettingsField::AutoExposureMaxEV:
        PendingAutoExposureMaxEV = FMath::Clamp(Value, PendingAutoExposureMinEV, 20.0f);
        break;
    case ESettingsField::AutoExposureSpeedUp:
        PendingAutoExposureSpeedUp = FMath::Clamp(Value, 0.1f, 20.0f);
        break;
    case ESettingsField::AutoExposureSpeedDown:
        PendingAutoExposureSpeedDown = FMath::Clamp(Value, 0.1f, 20.0f);
        break;
    case ESettingsField::AutoExposureBias:
        PendingAutoExposureBias = FMath::Clamp(Value, -4.0f, 4.0f);
        break;
    case ESettingsField::ColorSaturation:
        PendingColorSaturation = FMath::Clamp(Value, 0.0f, 2.0f);
        break;
    case ESettingsField::ColorContrast:
        PendingColorContrast = FMath::Clamp(Value, 0.5f, 2.0f);
        break;
    case ESettingsField::ColorGamma:
        PendingColorGamma = FMath::Clamp(Value, 0.5f, 2.0f);
        break;
    case ESettingsField::WhiteTemp:
        PendingWhiteTemp = FMath::Clamp(Value, 3000.0f, 10000.0f);
        break;
    case ESettingsField::SharpenIntensity:
        PendingSharpenIntensity = FMath::Clamp(Value, 0.0f, 2.0f);
        break;
    case ESettingsField::StreamingDistanceMultiplier:
        PendingStreamingDistanceMultiplier = FMath::Clamp(Value, StreamingDistanceMin, StreamingDistanceMax); break;
    case ESettingsField::StreamingUnloadDistanceMultiplier:
        PendingStreamingUnloadDistanceMultiplier = FMath::Clamp(Value, StreamingUnloadMin, StreamingUnloadMax); break;
    case ESettingsField::SimulationDistanceMeters:
        PendingSimulationDistanceMeters = FMath::Clamp(FMath::RoundToFloat(Value / 25.0f) * 25.0f, 50.0f, 1000.0f); break;
    case ESettingsField::ObjectStreamingRadiusMeters:
        PendingObjectStreamingRadiusMeters = FMath::Clamp(Value, ObjectRadiusMin, ObjectRadiusMax); break;
    case ESettingsField::StreamingSceneSpawnBudget:
        PendingStreamingSceneSpawnBudget = FMath::Clamp(FMath::RoundToInt(Value), 1, 32); break;
    case ESettingsField::StreamingNodeBudgetPerFrame:
        PendingStreamingNodeBudgetPerFrame = FMath::Clamp(FMath::RoundToInt(Value), 1, 256); break;
    case ESettingsField::RenderScale:
        PendingRenderScale = FMath::Clamp(FMath::RoundToInt(Value / 5.0f) * 5, 50, 200); break;
    case ESettingsField::DynamicResolutionMinScale:
        PendingDynamicResolutionMinScale = FMath::Clamp(FMath::RoundToInt(Value / 5.0f) * 5, 20, 100);
        if (PendingDynamicResolutionMaxScale < PendingDynamicResolutionMinScale)
            PendingDynamicResolutionMaxScale = PendingDynamicResolutionMinScale;
        break;
    case ESettingsField::DynamicResolutionMaxScale:
        PendingDynamicResolutionMaxScale = FMath::Clamp(FMath::RoundToInt(Value / 5.0f) * 5, PendingDynamicResolutionMinScale, 100);
        break;
    default:
        return;
    }
    if (Field == ESettingsField::MouseSensitivity || Field == ESettingsField::TouchButtonScale || IsAudioField(Field))
    {
        // Apply input and audio sliders directly without reapplying render/streaming pipelines.
#if WITH_EDITOR
        if (!IsDesignTime())
#endif
        {
            if (UGameSettings* Settings = GetEditableSettings())
            {
                switch (Field)
                {
                case ESettingsField::MouseSensitivity: Settings->MouseSensitivity = PendingMouseSensitivity; break;
                case ESettingsField::TouchButtonScale: Settings->TouchButtonScale = PendingTouchButtonScale; break;
                case ESettingsField::MasterVolume: Settings->MasterVolume = PendingMasterVolume; break;
                case ESettingsField::EnvironmentVolume: Settings->EnvironmentVolume = PendingEnvironmentVolume; break;
                case ESettingsField::SfxVolume: Settings->SfxVolume = PendingSfxVolume; break;
                case ESettingsField::WaterVolume: Settings->WaterVolume = PendingWaterVolume; break;
                case ESettingsField::VehicleVolume: Settings->VehicleVolume = PendingVehicleVolume; break;
                case ESettingsField::ScriptVolume: Settings->ScriptVolume = PendingScriptVolume; break;
                default: break;
                }
                Settings->SaveSettingsData();
            }
        }
        RefreshSettingsValues();
    }
    else ApplyAndSaveSettingsFromUI();
}

void USettingsMenuWidget::SetSettingFromDropdownSelection(
    ESettingsField Field, const FString& SelectedOption)
{
    if (bRefreshingControls) return;
    const TArray<FText> Options = GetSettingOptionTexts(Field);
    int32 SelectedIndex = INDEX_NONE;
    for (int32 Index = 0; Index < Options.Num(); ++Index)
    {
        if (Options[Index].ToString().Equals(SelectedOption, ESearchCase::IgnoreCase))
        {
            SelectedIndex = Index;
            break;
        }
    }
    if (SelectedIndex == INDEX_NONE) return;

    switch (Field)
    {
    case ESettingsField::Exposure:
        PendingExposure = SelectedIndex == 0
            ? ExposureAutoValue
            : FMath::Clamp(ExposureManualMin + SelectedIndex - 1, ExposureManualMin, ExposureManualMax);
        break;
    case ESettingsField::MaxTextureResolution:
        {
            static const int32 Values[] = {256, 512, 768, 1024, 1536, 2048, 4096};
            if (SelectedIndex >= 0 && SelectedIndex < static_cast<int32>(UE_ARRAY_COUNT(Values)))
                PendingMaxTextureResolution = Values[SelectedIndex];
        }
        break;
    case ESettingsField::FullscreenResolution:
        {
            if (SelectedIndex <= 0)
            {
                PendingFullscreenResolutionWidth = 0;
                PendingFullscreenResolutionHeight = 0;
            }
            else
            {
                TArray<FIntPoint> ResList;
                UGameSettings::GetAvailableFullscreenResolutions(ResList);
                const int32 ResIdx = SelectedIndex - 1;
                if (ResList.IsValidIndex(ResIdx))
                {
                    PendingFullscreenResolutionWidth = ResList[ResIdx].X;
                    PendingFullscreenResolutionHeight = ResList[ResIdx].Y;
                }
            }
            break;
        }
    case ESettingsField::FrameRateLimit:
        {
            static const int32 FpsValues[] = {0, 30, 60, 90, 120, 144, 165, 240};
            if (SelectedIndex >= 0 && SelectedIndex < static_cast<int32>(UE_ARRAY_COUNT(FpsValues)))
                PendingFrameRateLimit = FpsValues[SelectedIndex];
        }
        break;
    case ESettingsField::DynamicGlobalIlluminationMethod:
        PendingDynamicGlobalIlluminationMethod = FMath::Clamp(SelectedIndex, 0, 3); break;
    case ESettingsField::ReflectionMethod:
        PendingReflectionMethod = FMath::Clamp(SelectedIndex, 0, 2); break;
    case ESettingsField::ShadowDistanceMeters:
        PendingShadowDistanceMeters = (FMath::Clamp(SelectedIndex, 0, 31) + 1) * V3DShadowDistance::Step; break;
    case ESettingsField::ShadowQuality: PendingShadowQuality = FMath::Clamp(SelectedIndex, 0, 3); break;
    case ESettingsField::TextureQuality: PendingTextureQuality = FMath::Clamp(SelectedIndex, 0, 3); break;
    case ESettingsField::QualityProfile:
        if (SelectedIndex >= 4) return;
        SetPendingQualityProfile(SelectedIndex); break;
    case ESettingsField::ViewDistanceQuality: PendingViewDistanceQuality = FMath::Clamp(SelectedIndex, 0, 3); break;
    case ESettingsField::MaxRenderDistanceMeters: PendingMaxRenderDistanceMeters = (FMath::Clamp(SelectedIndex, 0, 31) + 1) * 1024; break;
    case ESettingsField::AntiAliasingQuality: PendingAntiAliasingQuality = FMath::Clamp(SelectedIndex, 0, 3); break;
    case ESettingsField::AntiAliasingMethod: PendingAntiAliasingMethod = FMath::Clamp(SelectedIndex, 0, 4); break;
    case ESettingsField::DynamicResolutionUpscaler: PendingDynamicResolutionUpscaler = FMath::Clamp(SelectedIndex, 0, 4); break;
    case ESettingsField::DLSSQualityMode: PendingDLSSQualityMode = FMath::Clamp(SelectedIndex, 0, 5); break;
    case ESettingsField::DynamicResolutionTargetFPS:
        {
            static const int32 DynFpsValues[] = {30, 60, 90, 120, 144};
            if (SelectedIndex >= 0 && SelectedIndex < static_cast<int32>(UE_ARRAY_COUNT(DynFpsValues)))
                PendingDynamicResolutionTargetFPS = DynFpsValues[SelectedIndex];
        }
        break;
    case ESettingsField::PostProcessingQuality: PendingPostProcessingQuality = FMath::Clamp(SelectedIndex, 0, 3); break;
    case ESettingsField::EffectsQuality: PendingEffectsQuality = FMath::Clamp(SelectedIndex, 0, 3); break;
    case ESettingsField::FoliageQuality: PendingFoliageQuality = FMath::Clamp(SelectedIndex, 0, 3); break;
    case ESettingsField::ShadingQuality: PendingShadingQuality = FMath::Clamp(SelectedIndex, 0, 3); break;
    case ESettingsField::GlobalIlluminationQuality: PendingGlobalIlluminationQuality = FMath::Clamp(SelectedIndex, 0, 3); break;
    case ESettingsField::ReflectionQuality: PendingReflectionQuality = FMath::Clamp(SelectedIndex, 0, 3); break;
    default: return;
    }
    ApplyAndSaveSettingsFromUI();
}

void USettingsMenuWidget::ToggleSettingFromUI(ESettingsField Field)
{
    if (bRefreshingControls) return;
    switch (Field)
    {
    case ESettingsField::RayTracing: bPendingRayTracing = !bPendingRayTracing; break;
    case ESettingsField::AdaptiveRayTracingBudget: bPendingAdaptiveRayTracingBudget = !bPendingAdaptiveRayTracingBudget; break;
    case ESettingsField::HeightFog: bPendingHeightFog = !bPendingHeightFog; break;
    case ESettingsField::SkyboxCloud: bPendingSkyboxCloud = !bPendingSkyboxCloud; break;
    case ESettingsField::Cloud: bPendingCloud = !bPendingCloud; break;
    case ESettingsField::WeatherSurfaceEffect: bPendingWeatherSurfaceEffect = !bPendingWeatherSurfaceEffect; break;
    case ESettingsField::WeatherRipples:
        if (!bPendingWeatherSurfaceEffect) return;
        bPendingWeatherRipples = !bPendingWeatherRipples;
        break;
    case ESettingsField::UnderwaterShafts: bPendingUnderwaterShafts = !bPendingUnderwaterShafts; break;
    case ESettingsField::DepthOfField: bPendingDepthOfField = !bPendingDepthOfField; break;
    case ESettingsField::GPUOcclusionCulling: bPendingGPUOcclusionCulling = !bPendingGPUOcclusionCulling; break;
    case ESettingsField::DarkMode:
        bPendingDarkMode = !bPendingDarkMode;
#if WITH_EDITOR
        if (!IsDesignTime())
#endif
        {
            if (UGameSettings* Settings = GetEditableSettings())
            {
                Settings->bEditorDarkMode = bPendingDarkMode;
                Settings->SaveSettingsData();
            }
        }
        if (IsUsingNativeLayout())
        {
            ApplyNativeStyle();
        }
        if (UWorld* World = GetWorld())
        {
            for (TObjectIterator<UResponsiveHUDWidget> It; It; ++It)
            {
                UResponsiveHUDWidget* Widget = *It;
                if (!IsValid(Widget) || Widget == this
                    || Widget->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject | RF_BeginDestroyed | RF_FinishDestroyed)
                    || Widget->GetWorld() != World || !Widget->IsConstructed())
                {
                    continue;
                }
                Widget->RefreshAppearance();
            }
        }
        RefreshSettingsValues();
        return;
    case ESettingsField::Fullscreen: bPendingFullscreen = !bPendingFullscreen; break;
    case ESettingsField::VSync: bPendingVSync = !bPendingVSync; break;
    case ESettingsField::Shadows: bPendingShadows = !bPendingShadows; break;
    case ESettingsField::TouchInterface: bPendingTouchInterface = !bPendingTouchInterface; break;
    case ESettingsField::AutoCameraFollow: bPendingAutoCameraFollow = !bPendingAutoCameraFollow; break;
    case ESettingsField::InvertLookX:
        bPendingInvertLookX = !bPendingInvertLookX;
#if WITH_EDITOR
        if (!IsDesignTime())
#endif
        {
            if (UGameSettings* Settings = GetEditableSettings())
            {
                Settings->bInvertLookX = bPendingInvertLookX;
                Settings->SaveSettingsData();
            }
        }
        RefreshSettingsValues();
        return;
    case ESettingsField::InvertLookY:
        bPendingInvertLookY = !bPendingInvertLookY;
#if WITH_EDITOR
        if (!IsDesignTime())
#endif
        {
            if (UGameSettings* Settings = GetEditableSettings())
            {
                Settings->bInvertLookY = bPendingInvertLookY;
                Settings->SaveSettingsData();
            }
        }
        RefreshSettingsValues();
        return;
    case ESettingsField::CinematicMode:
        if (!bPendingCinematicMode)
        {
            ShowCinematicWarningDialog(true);
            return;
        }
        bPendingCinematicMode = false;
        break;
    case ESettingsField::TAAUpscaling:
        if (!IsSettingFieldInteractable(ESettingsField::TAAUpscaling)) return;
        bPendingTAAUpscaling = !bPendingTAAUpscaling;
        break;
    case ESettingsField::DynamicResolution:
        if (!UGameSettings::IsDynamicResolutionSupported()) return;
        bPendingDynamicResolution = !bPendingDynamicResolution;
        break;
    default: return;
    }
    ApplyAndSaveSettingsFromUI();
}

UGameSettings* USettingsMenuWidget::GetEditableSettings() const
{
#if WITH_EDITOR
    if (IsDesignTime()) return nullptr;
#endif
    if (UGameManagerSubSystem* SubSystem = UGameManagerSubSystem::GetSubSystem(GetWorld()))
    {
        return SubSystem->GetGameSettings();
    }
    return nullptr;
}

void USettingsMenuWidget::InitializeSettingsFromSavedData()
{
    CopySettingsToPending(GetEditableSettings());
    if (GeneratedSettingWidgets.IsEmpty()) RebuildGeneratedSettingWidgets();
    RefreshSettingsValues();
}

void USettingsMenuWidget::CollectAssignedWidgetReferences()
{
    ValueTextBlocks.Reset();
    ValueFields.Reset();

    for (ESettingsField Field : GetDefaultSettingsFields())
    {
        if (TWeakObjectPtr<UTextBlock>* TextBlockPtr = RegisteredValueTextWidgets.Find(Field))
        {
            RegisterValueTextBlock(Field, TextBlockPtr->Get());
        }
    }
}

void USettingsMenuWidget::RegisterValueTextBlock(ESettingsField Field, UTextBlock* TextBlock)
{
    if (!IsValid(TextBlock))
    {
        return;
    }

    ValueTextBlocks.Add(TextBlock);
    ValueFields.Add(Field);
}

void USettingsMenuWidget::BindButtonEvents()
{
    if (UButton* Button = GetApplyButton())
    {
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::ApplyAndSaveSettingsFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::ApplyAndSaveSettingsFromUI);
    }
    if (UButton* Button = GetConfirmButton())
    {
        if (Button != GetApplyButton())
        {
            Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::ConfirmSettingsFromUI);
            Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::ConfirmSettingsFromUI);
        }
    }
    if (UButton* Button = GetBackButton())
    {
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CloseSettingsFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CloseSettingsFromUI);
    }
    if (UButton* Button = GetCancelButton())
    {
        if (Button != GetBackButton())
        {
            Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CloseSettingsFromUI);
            Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CloseSettingsFromUI);
        }
    }

    BindAssignedSettingButtons();
}

void USettingsMenuWidget::UnbindButtonEvents()
{
    if (UButton* Button = GetApplyButton())
    {
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::ApplyAndSaveSettingsFromUI);
    }
    if (UButton* Button = GetConfirmButton())
    {
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::ConfirmSettingsFromUI);
    }
    if (UButton* Button = GetBackButton())
    {
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CloseSettingsFromUI);
    }
    if (UButton* Button = GetCancelButton())
    {
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CloseSettingsFromUI);
    }

    for (const TPair<TWeakObjectPtr<UButton>, ESettingsField>& Pair : BoundFieldButtons)
    {
        if (UButton* Button = Pair.Key.Get())
        {
            UnbindFieldButton(Pair.Value, Button);
        }
    }
}

void USettingsMenuWidget::BindAssignedSettingButtons()
{
    BoundFieldButtons.Empty();

    for (ESettingsField Field : GetDefaultSettingsFields())
    {
        if (TWeakObjectPtr<UButton>* ButtonPtr = RegisteredSettingButtons.Find(Field))
        {
            BindAssignedSettingButton(Field, ButtonPtr->Get());
        }
    }
}

void USettingsMenuWidget::BindAssignedSettingButton(ESettingsField Field, UButton* Button)
{
    BindFieldButton(Field, Button);
}

void USettingsMenuWidget::BindFieldButton(ESettingsField Field, UButton* Button)
{
    if (!IsValid(Button) || Button == GetApplyButton() || Button == GetConfirmButton() || Button == GetBackButton() || Button == GetCancelButton())
    {
        return;
    }
    if (IsAutomaticStreamingField(Field))
    {
        Button->SetVisibility(ESlateVisibility::Collapsed);
        return;
    }

    if (USettingsCycleButton* CycleButton = Cast<USettingsCycleButton>(Button))
    {
        CycleButton->SetupCycleButton(this, Field, CycleButton->Direction);
        BoundFieldButtons.Add(TWeakObjectPtr<UButton>(Button), Field);
        return;
    }

    switch (Field)
    {
    case ESettingsField::BloomIntensity:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleBloomIntensityFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleBloomIntensityFromUI);
        break;
    case ESettingsField::BloomThreshold:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleBloomThresholdFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleBloomThresholdFromUI);
        break;
    case ESettingsField::AmbientOcclusionIntensity:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleAmbientOcclusionIntensityFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleAmbientOcclusionIntensityFromUI);
        break;
    case ESettingsField::Exposure:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleExposureFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleExposureFromUI);
        break;
    case ESettingsField::RayTracing:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleRayTracingFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleRayTracingFromUI);
        break;
    case ESettingsField::AdaptiveRayTracingBudget:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleAdaptiveRayTracingBudgetFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleAdaptiveRayTracingBudgetFromUI);
        break;
    case ESettingsField::HeightFog:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleHeightFogFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleHeightFogFromUI);
        break;
    case ESettingsField::SkyboxCloud:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleSkyboxCloudFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleSkyboxCloudFromUI);
        break;
    case ESettingsField::Cloud:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleCloudFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleCloudFromUI);
        break;
    case ESettingsField::WeatherSurfaceEffect:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleWeatherSurfaceEffectFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleWeatherSurfaceEffectFromUI);
        break;
    case ESettingsField::WeatherRipples:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleWeatherRipplesFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleWeatherRipplesFromUI);
        break;
    case ESettingsField::UnderwaterShafts:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleUnderwaterShaftsFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleUnderwaterShaftsFromUI);
        break;
    case ESettingsField::MotionBlurAmount:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleMotionBlurAmountFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleMotionBlurAmountFromUI);
        break;
    case ESettingsField::LensFlareIntensity:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleLensFlareIntensityFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleLensFlareIntensityFromUI);
        break;
    case ESettingsField::VignetteIntensity:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleVignetteIntensityFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleVignetteIntensityFromUI);
        break;
    case ESettingsField::ChromaticAberrationIntensity:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleChromaticAberrationIntensityFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleChromaticAberrationIntensityFromUI);
        break;
    case ESettingsField::FilmGrainIntensity:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleFilmGrainIntensityFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleFilmGrainIntensityFromUI);
        break;
    case ESettingsField::DepthOfField:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDepthOfFieldFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleDepthOfFieldFromUI);
        break;
    case ESettingsField::GPUOcclusionCulling:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleGPUOcclusionCullingFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleGPUOcclusionCullingFromUI);
        break;
    case ESettingsField::DarkMode:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDarkModeFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleDarkModeFromUI);
        break;
    case ESettingsField::Fullscreen:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleFullscreenFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleFullscreenFromUI);
        break;
    case ESettingsField::FullscreenResolution:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleFullscreenResolutionFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleFullscreenResolutionFromUI);
        break;
    case ESettingsField::VSync:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleVSyncFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleVSyncFromUI);
        break;
    case ESettingsField::Shadows:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleShadowsFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleShadowsFromUI);
        break;
    case ESettingsField::TouchInterface:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleTouchInterfaceFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleTouchInterfaceFromUI);
        break;
    case ESettingsField::AutoCameraFollow:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleAutoCameraFollowFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleAutoCameraFollowFromUI);
        break;
    case ESettingsField::InvertLookX:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleInvertLookXFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleInvertLookXFromUI);
        break;
    case ESettingsField::InvertLookY:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleInvertLookYFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleInvertLookYFromUI);
        break;
    case ESettingsField::CinematicMode:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleCinematicModeFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleCinematicModeFromUI);
        break;
    case ESettingsField::SimulationDistanceMeters:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleSimulationDistanceMetersFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleSimulationDistanceMetersFromUI);
        break;
    case ESettingsField::FrameRateLimit:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleFrameRateLimitFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleFrameRateLimitFromUI);
        break;
    case ESettingsField::ShadowDistanceMeters:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleShadowDistanceMetersFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleShadowDistanceMetersFromUI);
        break;
    case ESettingsField::ShadowQuality:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleShadowQualityFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleShadowQualityFromUI);
        break;
    case ESettingsField::TextureQuality:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleTextureQualityFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleTextureQualityFromUI);
        break;
    case ESettingsField::MaxTextureResolution:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleMaxTextureResolutionFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleMaxTextureResolutionFromUI);
        break;
    case ESettingsField::QualityProfile:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleQualityProfileFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleQualityProfileFromUI);
        break;
    case ESettingsField::MaxRenderDistanceMeters:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleMaxRenderDistanceMetersFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleMaxRenderDistanceMetersFromUI);
        break;
    case ESettingsField::ViewDistanceQuality:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleViewDistanceQualityFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleViewDistanceQualityFromUI);
        break;
    case ESettingsField::StreamingDistanceMultiplier:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleStreamingDistanceMultiplierFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleStreamingDistanceMultiplierFromUI);
        break;
    case ESettingsField::StreamingUnloadDistanceMultiplier:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleStreamingUnloadDistanceMultiplierFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleStreamingUnloadDistanceMultiplierFromUI);
        break;
    case ESettingsField::ObjectStreamingRadiusMeters:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleObjectStreamingRadiusMetersFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleObjectStreamingRadiusMetersFromUI);
        break;
    case ESettingsField::StreamingSceneSpawnBudget:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleStreamingSceneSpawnBudgetFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleStreamingSceneSpawnBudgetFromUI);
        break;
    case ESettingsField::StreamingNodeBudgetPerFrame:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleStreamingNodeBudgetPerFrameFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleStreamingNodeBudgetPerFrameFromUI);
        break;
    case ESettingsField::AntiAliasingQuality:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleAntiAliasingQualityFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleAntiAliasingQualityFromUI);
        break;
    case ESettingsField::AntiAliasingMethod:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleAntiAliasingMethodFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleAntiAliasingMethodFromUI);
        break;
    case ESettingsField::TAAUpscaling:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleTAAUpscalingFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleTAAUpscalingFromUI);
        break;
    case ESettingsField::RenderScale:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleRenderScaleFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleRenderScaleFromUI);
        break;
    case ESettingsField::DynamicResolution:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDynamicResolutionFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleDynamicResolutionFromUI);
        break;
    case ESettingsField::DynamicResolutionUpscaler:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDynamicResolutionUpscalerFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleDynamicResolutionUpscalerFromUI);
        break;
    case ESettingsField::DLSSQualityMode:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDLSSQualityModeFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleDLSSQualityModeFromUI);
        break;
    case ESettingsField::DynamicResolutionMinScale:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDynamicResolutionMinScaleFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleDynamicResolutionMinScaleFromUI);
        break;
    case ESettingsField::DynamicResolutionMaxScale:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDynamicResolutionMaxScaleFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleDynamicResolutionMaxScaleFromUI);
        break;
    case ESettingsField::DynamicResolutionTargetFPS:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDynamicResolutionTargetFPSFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleDynamicResolutionTargetFPSFromUI);
        break;
    case ESettingsField::PostProcessingQuality:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CyclePostProcessingQualityFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CyclePostProcessingQualityFromUI);
        break;
    case ESettingsField::EffectsQuality:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleEffectsQualityFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleEffectsQualityFromUI);
        break;
    case ESettingsField::FoliageQuality:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleFoliageQualityFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleFoliageQualityFromUI);
        break;
    case ESettingsField::ShadingQuality:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleShadingQualityFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleShadingQualityFromUI);
        break;
    case ESettingsField::GlobalIlluminationQuality:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleGlobalIlluminationQualityFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleGlobalIlluminationQualityFromUI);
        break;
    case ESettingsField::ReflectionQuality:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleReflectionQualityFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleReflectionQualityFromUI);
        break;
    case ESettingsField::DynamicGlobalIlluminationMethod:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDynamicGlobalIlluminationMethodFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleDynamicGlobalIlluminationMethodFromUI);
        break;
    case ESettingsField::ReflectionMethod:
        Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleReflectionMethodFromUI);
        Button->OnClicked.AddDynamic(this, &USettingsMenuWidget::CycleReflectionMethodFromUI);
        break;
    default: break;
    }

    BoundFieldButtons.Add(TWeakObjectPtr<UButton>(Button), Field);
}

void USettingsMenuWidget::UnbindFieldButton(ESettingsField Field, UButton* Button)
{
    if (!IsValid(Button))
    {
        return;
    }

    if (USettingsCycleButton* CycleButton = Cast<USettingsCycleButton>(Button))
    {
        CycleButton->OnClicked.RemoveDynamic(CycleButton, &USettingsCycleButton::HandleClicked);
        return;
    }

    switch (Field)
    {
    case ESettingsField::BloomIntensity: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleBloomIntensityFromUI); break;
    case ESettingsField::BloomThreshold: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleBloomThresholdFromUI); break;
    case ESettingsField::AmbientOcclusionIntensity: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleAmbientOcclusionIntensityFromUI); break;
    case ESettingsField::Exposure: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleExposureFromUI); break;
    case ESettingsField::RayTracing: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleRayTracingFromUI); break;
    case ESettingsField::AdaptiveRayTracingBudget: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleAdaptiveRayTracingBudgetFromUI); break;
    case ESettingsField::HeightFog: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleHeightFogFromUI); break;
    case ESettingsField::SkyboxCloud: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleSkyboxCloudFromUI); break;
    case ESettingsField::Cloud: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleCloudFromUI); break;
    case ESettingsField::WeatherSurfaceEffect: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleWeatherSurfaceEffectFromUI); break;
    case ESettingsField::WeatherRipples: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleWeatherRipplesFromUI); break;
    case ESettingsField::UnderwaterShafts: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleUnderwaterShaftsFromUI); break;
    case ESettingsField::MotionBlurAmount: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleMotionBlurAmountFromUI); break;
    case ESettingsField::LensFlareIntensity: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleLensFlareIntensityFromUI); break;
    case ESettingsField::VignetteIntensity: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleVignetteIntensityFromUI); break;
    case ESettingsField::ChromaticAberrationIntensity: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleChromaticAberrationIntensityFromUI); break;
    case ESettingsField::FilmGrainIntensity: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleFilmGrainIntensityFromUI); break;
    case ESettingsField::DepthOfField: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDepthOfFieldFromUI); break;
    case ESettingsField::GPUOcclusionCulling: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleGPUOcclusionCullingFromUI); break;
    case ESettingsField::DarkMode: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDarkModeFromUI); break;
    case ESettingsField::Fullscreen: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleFullscreenFromUI); break;
    case ESettingsField::FullscreenResolution: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleFullscreenResolutionFromUI); break;
    case ESettingsField::VSync: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleVSyncFromUI); break;
    case ESettingsField::Shadows: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleShadowsFromUI); break;
    case ESettingsField::TouchInterface: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleTouchInterfaceFromUI); break;
    case ESettingsField::AutoCameraFollow: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleAutoCameraFollowFromUI); break;
    case ESettingsField::InvertLookX: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleInvertLookXFromUI); break;
    case ESettingsField::InvertLookY: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleInvertLookYFromUI); break;
    case ESettingsField::CinematicMode: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleCinematicModeFromUI); break;
    case ESettingsField::SimulationDistanceMeters: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleSimulationDistanceMetersFromUI); break;
    case ESettingsField::FrameRateLimit: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleFrameRateLimitFromUI); break;
    case ESettingsField::ShadowDistanceMeters: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleShadowDistanceMetersFromUI); break;
    case ESettingsField::ShadowQuality: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleShadowQualityFromUI); break;
    case ESettingsField::TextureQuality: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleTextureQualityFromUI); break;
    case ESettingsField::MaxTextureResolution: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleMaxTextureResolutionFromUI); break;
    case ESettingsField::QualityProfile: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleQualityProfileFromUI); break;
    case ESettingsField::MaxRenderDistanceMeters: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleMaxRenderDistanceMetersFromUI); break;
    case ESettingsField::ViewDistanceQuality: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleViewDistanceQualityFromUI); break;
    case ESettingsField::StreamingDistanceMultiplier: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleStreamingDistanceMultiplierFromUI); break;
    case ESettingsField::StreamingUnloadDistanceMultiplier: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleStreamingUnloadDistanceMultiplierFromUI); break;
    case ESettingsField::ObjectStreamingRadiusMeters: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleObjectStreamingRadiusMetersFromUI); break;
    case ESettingsField::StreamingSceneSpawnBudget: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleStreamingSceneSpawnBudgetFromUI); break;
    case ESettingsField::StreamingNodeBudgetPerFrame: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleStreamingNodeBudgetPerFrameFromUI); break;
    case ESettingsField::AntiAliasingQuality: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleAntiAliasingQualityFromUI); break;
    case ESettingsField::AntiAliasingMethod: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleAntiAliasingMethodFromUI); break;
    case ESettingsField::TAAUpscaling: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleTAAUpscalingFromUI); break;
    case ESettingsField::RenderScale: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleRenderScaleFromUI); break;
    case ESettingsField::DynamicResolution: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDynamicResolutionFromUI); break;
    case ESettingsField::DynamicResolutionUpscaler: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDynamicResolutionUpscalerFromUI); break;
    case ESettingsField::DLSSQualityMode: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDLSSQualityModeFromUI); break;
    case ESettingsField::DynamicResolutionMinScale: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDynamicResolutionMinScaleFromUI); break;
    case ESettingsField::DynamicResolutionMaxScale: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDynamicResolutionMaxScaleFromUI); break;
    case ESettingsField::DynamicResolutionTargetFPS: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDynamicResolutionTargetFPSFromUI); break;
    case ESettingsField::PostProcessingQuality: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CyclePostProcessingQualityFromUI); break;
    case ESettingsField::EffectsQuality: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleEffectsQualityFromUI); break;
    case ESettingsField::FoliageQuality: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleFoliageQualityFromUI); break;
    case ESettingsField::ShadingQuality: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleShadingQualityFromUI); break;
    case ESettingsField::GlobalIlluminationQuality: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleGlobalIlluminationQualityFromUI); break;
    case ESettingsField::ReflectionQuality: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleReflectionQualityFromUI); break;
    case ESettingsField::DynamicGlobalIlluminationMethod: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleDynamicGlobalIlluminationMethodFromUI); break;
    case ESettingsField::ReflectionMethod: Button->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CycleReflectionMethodFromUI); break;
    default: break;
    }
}

void USettingsMenuWidget::RemoveControlBinding(ESettingsField Field)
{
    for (int32 Index = ControlBindings.Num() - 1; Index >= 0; --Index)
    {
        USettingsControlBinding* Binding = ControlBindings[Index];
        if (!IsValid(Binding) || Binding->GetField() == Field)
        {
            if (IsValid(Binding)) Binding->Unbind();
            ControlBindings.RemoveAtSwap(Index);
        }
    }
}

float USettingsMenuWidget::GetPendingNumericValue(ESettingsField Field) const
{
    switch (Field)
    {
    case ESettingsField::MouseSensitivity: return PendingMouseSensitivity;
    case ESettingsField::MasterVolume: return PendingMasterVolume;
    case ESettingsField::EnvironmentVolume: return PendingEnvironmentVolume;
    case ESettingsField::SfxVolume: return PendingSfxVolume;
    case ESettingsField::WaterVolume: return PendingWaterVolume;
    case ESettingsField::VehicleVolume: return PendingVehicleVolume;
    case ESettingsField::ScriptVolume: return PendingScriptVolume;
    case ESettingsField::TouchButtonScale: return PendingTouchButtonScale;
    case ESettingsField::BloomIntensity: return PendingBloomIntensity;
    case ESettingsField::BloomThreshold: return PendingBloomThreshold;
    case ESettingsField::MotionBlurAmount: return PendingMotionBlurAmount;
    case ESettingsField::LensFlareIntensity: return PendingLensFlareIntensity;
    case ESettingsField::VignetteIntensity: return PendingVignetteIntensity;
    case ESettingsField::ChromaticAberrationIntensity: return PendingChromaticAberrationIntensity;
    case ESettingsField::FilmGrainIntensity: return PendingFilmGrainIntensity;
    case ESettingsField::AmbientOcclusionIntensity: return PendingAmbientOcclusionIntensity;
    case ESettingsField::AutoExposureMinEV: return PendingAutoExposureMinEV;
    case ESettingsField::AutoExposureMaxEV: return PendingAutoExposureMaxEV;
    case ESettingsField::AutoExposureSpeedUp: return PendingAutoExposureSpeedUp;
    case ESettingsField::AutoExposureSpeedDown: return PendingAutoExposureSpeedDown;
    case ESettingsField::AutoExposureBias: return PendingAutoExposureBias;
    case ESettingsField::ColorSaturation: return PendingColorSaturation;
    case ESettingsField::ColorContrast: return PendingColorContrast;
    case ESettingsField::ColorGamma: return PendingColorGamma;
    case ESettingsField::WhiteTemp: return PendingWhiteTemp;
    case ESettingsField::SharpenIntensity: return PendingSharpenIntensity;
    case ESettingsField::StreamingDistanceMultiplier: return PendingStreamingDistanceMultiplier;
    case ESettingsField::StreamingUnloadDistanceMultiplier: return PendingStreamingUnloadDistanceMultiplier;
    case ESettingsField::SimulationDistanceMeters: return PendingSimulationDistanceMeters;
    case ESettingsField::ObjectStreamingRadiusMeters: return PendingObjectStreamingRadiusMeters;
    case ESettingsField::StreamingSceneSpawnBudget: return static_cast<float>(PendingStreamingSceneSpawnBudget);
    case ESettingsField::StreamingNodeBudgetPerFrame: return static_cast<float>(PendingStreamingNodeBudgetPerFrame);
    case ESettingsField::RenderScale: return static_cast<float>(PendingRenderScale);
    case ESettingsField::DynamicResolutionMinScale: return static_cast<float>(PendingDynamicResolutionMinScale);
    case ESettingsField::DynamicResolutionMaxScale: return static_cast<float>(PendingDynamicResolutionMaxScale);
    default: return 0.0f;
    }
}

void USettingsMenuWidget::RefreshRegisteredControls()
{
    TGuardValue<bool> RefreshGuard(bRefreshingControls, true);
    for (USettingsControlBinding* Binding : ControlBindings)
    {
        if (!IsValid(Binding)) continue;
        const ESettingsField Field = Binding->GetField();
        UObject* Control = Binding->GetControlObject();
        if (USlider* Slider = Cast<USlider>(Control))
        {
            const float Desired = GetPendingNumericValue(Field);
            if (!FMath::IsNearlyEqual(Slider->GetValue(), Desired, KINDA_SMALL_NUMBER))
            {
                Slider->SetValue(Desired);
            }
        }
        else if (UComboBoxString* Dropdown = Cast<UComboBoxString>(Control))
        {
            const FString Desired = GetPendingSettingValueText(Field).ToString();
            if (Dropdown->FindOptionIndex(Desired) != INDEX_NONE
                && Dropdown->GetSelectedOption() != Desired)
            {
                Dropdown->SetSelectedOption(Desired);
            }
        }
        else if (UButton* Button = Cast<UButton>(Control))
        {
            SetButtonTextFromUI(Button, IsUsingNativeLayout() ? GetPendingSettingValueText(Field) : GetSettingButtonText(Field));
        }
    }
    UpdateDependentControlStates();
}

bool USettingsMenuWidget::IsSettingFieldInteractable(const ESettingsField Field) const
{
    switch (Field)
    {
    case ESettingsField::QualityProfile:
    case ESettingsField::ViewDistanceQuality:
    case ESettingsField::ShadowQuality:
    case ESettingsField::TextureQuality:
    case ESettingsField::AntiAliasingQuality:
    case ESettingsField::PostProcessingQuality:
    case ESettingsField::EffectsQuality:
    case ESettingsField::FoliageQuality:
    case ESettingsField::ShadingQuality:
    case ESettingsField::GlobalIlluminationQuality:
    case ESettingsField::ReflectionQuality:
        return !bPendingCinematicMode;
    case ESettingsField::WeatherRipples:
        return bPendingWeatherSurfaceEffect;
    case ESettingsField::DynamicResolution:
        return UGameSettings::IsDynamicResolutionSupported();
    case ESettingsField::TAAUpscaling:
        return !(UGameSettings::IsDynamicResolutionSupported() && bPendingDynamicResolution)
            && (PendingAntiAliasingMethod == 2 || PendingAntiAliasingMethod == 4);
    case ESettingsField::RenderScale:
        return !(UGameSettings::IsDynamicResolutionSupported() && bPendingDynamicResolution);
    case ESettingsField::DynamicResolutionUpscaler:
        return UGameSettings::IsDLSSSupported()
            || (UGameSettings::IsDynamicResolutionSupported() && bPendingDynamicResolution);
    case ESettingsField::DynamicResolutionMinScale:
    case ESettingsField::DynamicResolutionMaxScale:
    case ESettingsField::DynamicResolutionTargetFPS:
        return UGameSettings::IsDynamicResolutionSupported() && bPendingDynamicResolution;
    case ESettingsField::DLSSQualityMode:
        return UGameSettings::IsDLSSSupported()
            && (PendingDynamicResolutionUpscaler == 0 || PendingDynamicResolutionUpscaler == 1);
    default:
        return true;
    }
}

void USettingsMenuWidget::UpdateDependentControlStates()
{
    for (int32 Index = 0; Index < NativeControlFields.Num(); ++Index)
    {
        const ESettingsField Field = NativeControlFields[Index];
        const bool bInteractable = IsSettingFieldInteractable(Field);
        if (NativeControlRows.IsValidIndex(Index) && IsValid(NativeControlRows[Index]))
        {
            NativeControlRows[Index]->SetIsEnabled(bInteractable);
            NativeControlRows[Index]->SetRenderOpacity(bInteractable ? 1.0f : 0.45f);
        }
        else if (NativeControls.IsValidIndex(Index) && IsValid(NativeControls[Index]))
        {
            NativeControls[Index]->SetIsEnabled(bInteractable);
            NativeControls[Index]->SetRenderOpacity(bInteractable ? 1.0f : 0.45f);
        }
    }
    for (USettingControlWidget* GenWidget : GeneratedSettingWidgets)
    {
        if (!IsValid(GenWidget)) continue;
        const bool bInteractable = IsSettingFieldInteractable(GenWidget->GetSettingField());
        GenWidget->SetIsEnabled(bInteractable);
        GenWidget->SetRenderOpacity(bInteractable ? 1.0f : 0.45f);
    }
}

void USettingsMenuWidget::CopySettingsToPending(const UGameSettings* Settings)
{
    if (!Settings)
    {
        return;
    }

    PendingMouseSensitivity = Settings->GetClampedMouseSensitivity();
    PendingMasterVolume = Settings->GetCategoryVolume(EAudioVolumeCategory::Master);
    PendingEnvironmentVolume = Settings->GetCategoryVolume(EAudioVolumeCategory::Environment);
    PendingSfxVolume = Settings->GetCategoryVolume(EAudioVolumeCategory::Sfx);
    PendingWaterVolume = Settings->GetCategoryVolume(EAudioVolumeCategory::Water);
    PendingVehicleVolume = Settings->GetCategoryVolume(EAudioVolumeCategory::Vehicle);
    PendingScriptVolume = Settings->GetCategoryVolume(EAudioVolumeCategory::Script);
    PendingBloomIntensity = FMath::Clamp(Settings->BloomIntensity, BloomIntensityMin, BloomIntensityMax);
    PendingBloomThreshold = FMath::Clamp(Settings->BloomThreshold, BloomThresholdMin, BloomThresholdMax);
    PendingAmbientOcclusionIntensity = FMath::Clamp(Settings->AmbientOcclusionIntensity, AmbientOcclusionMin, AmbientOcclusionMax);
    PendingExposure = Settings->Exposure <= -10.5f
        ? ExposureAutoValue
        : FMath::Clamp(FMath::RoundToInt(Settings->Exposure), ExposureManualMin, ExposureManualMax);
    PendingAutoExposureMinEV = FMath::IsFinite(Settings->AutoExposureMinEV) ? FMath::Clamp(Settings->AutoExposureMinEV, -10.0f, 10.0f) : -5.0f;
    PendingAutoExposureMaxEV = FMath::IsFinite(Settings->AutoExposureMaxEV) ? FMath::Clamp(Settings->AutoExposureMaxEV, PendingAutoExposureMinEV, 20.0f) : FMath::Max(PendingAutoExposureMinEV, 13.0f);
    PendingAutoExposureSpeedUp = FMath::IsFinite(Settings->AutoExposureSpeedUp) ? FMath::Clamp(Settings->AutoExposureSpeedUp, 0.1f, 20.0f) : 3.0f;
    PendingAutoExposureSpeedDown = FMath::IsFinite(Settings->AutoExposureSpeedDown) ? FMath::Clamp(Settings->AutoExposureSpeedDown, 0.1f, 20.0f) : 1.5f;
    PendingAutoExposureBias = FMath::IsFinite(Settings->AutoExposureBias) ? FMath::Clamp(Settings->AutoExposureBias, -4.0f, 4.0f) : 0.5f;
    PendingColorSaturation = FMath::IsFinite(Settings->ColorSaturation) ? FMath::Clamp(Settings->ColorSaturation, 0.0f, 2.0f) : 1.0f;
    PendingColorContrast = FMath::IsFinite(Settings->ColorContrast) ? FMath::Clamp(Settings->ColorContrast, 0.5f, 2.0f) : 1.0f;
    PendingColorGamma = FMath::IsFinite(Settings->ColorGamma) ? FMath::Clamp(Settings->ColorGamma, 0.5f, 2.0f) : 1.0f;
    PendingWhiteTemp = FMath::IsFinite(Settings->WhiteTemp) ? FMath::Clamp(Settings->WhiteTemp, 3000.0f, 10000.0f) : 6500.0f;
    PendingSharpenIntensity = FMath::IsFinite(Settings->SharpenIntensity) ? FMath::Clamp(Settings->SharpenIntensity, 0.0f, 2.0f) : 0.0f;
    bPendingRayTracing = Settings->bRayTracing;
    bPendingAdaptiveRayTracingBudget = Settings->bAdaptiveRayTracingBudget;
    bPendingHeightFog = Settings->bHeightFog;
    bPendingSkyboxCloud = Settings->bSkyboxCloud;
    bPendingCloud = Settings->bCloud;
    bPendingWeatherSurfaceEffect = Settings->bWeatherSurfaceEffect;
    bPendingWeatherRipples = Settings->bWeatherRipples;
    bPendingUnderwaterShafts = Settings->bUnderwaterShafts;
    PendingMotionBlurAmount = FMath::Clamp(Settings->MotionBlurAmount, MotionBlurMin, MotionBlurMax);
    PendingLensFlareIntensity = FMath::Clamp(Settings->LensFlareIntensity, LensFlareMin, LensFlareMax);
    PendingVignetteIntensity = FMath::Clamp(Settings->VignetteIntensity, VignetteMin, VignetteMax);
    PendingChromaticAberrationIntensity = FMath::Clamp(Settings->ChromaticAberrationIntensity, ChromaticAberrationMin, ChromaticAberrationMax);
    PendingFilmGrainIntensity = FMath::Clamp(Settings->FilmGrainIntensity, FilmGrainMin, FilmGrainMax);
    bPendingDepthOfField = Settings->bDepthOfField;
    bPendingGPUOcclusionCulling = Settings->bGPUOcclusionCulling;
    bPendingDarkMode = Settings->bEditorDarkMode;
    bPendingFullscreen = Settings->bFullscreen;
#if WITH_EDITOR
    if (!GIsEditor && !IsRunningCommandlet() && GEngine && GEngine->GameViewport)
#else
    if (!IsRunningCommandlet() && GEngine && GEngine->GameViewport)
#endif
    {
        if (const TSharedPtr<SWindow> Window = GEngine->GameViewport->GetWindow(); Window.IsValid())
        {
            bPendingFullscreen = (Window->GetWindowMode() != EWindowMode::Windowed);
        }
    }
    PendingFullscreenResolutionWidth = Settings->FullscreenResolutionWidth;
    PendingFullscreenResolutionHeight = Settings->FullscreenResolutionHeight;
    bPendingVSync = Settings->bVSyncEnabled;
    bPendingShadows = Settings->bEnableShadows;
    bPendingTouchInterface = Settings->bEnableTouchInterface;
    PendingTouchButtonScale = Settings->GetClampedTouchButtonScale();
    bPendingAutoCameraFollow = Settings->bAutoFollowPlayerFacingCamera;
    bPendingInvertLookX = Settings->bInvertLookX;
    bPendingInvertLookY = Settings->bInvertLookY;
    bPendingCinematicMode = Settings->bCinematicMode;
    PendingSimulationDistanceMeters = Settings->GetClampedSimulationDistanceMeters();
    PendingFrameRateLimit = FMath::Max(0, Settings->FrameRateLimit);
    PendingShadowQuality = FMath::Clamp(Settings->ShadowQuality, QualityMin, QualityMax);
    PendingShadowDistanceMeters = Settings->GetClampedShadowDistanceMeters();
    PendingTextureQuality = FMath::Clamp(Settings->TextureQuality, QualityMin, QualityMax);
    PendingMaxTextureResolution = FMath::Clamp(Settings->MaxTextureResolution, TextureResolutionMin, TextureResolutionMax);
    PendingViewDistanceQuality = FMath::Clamp(Settings->ViewDistanceQuality, QualityMin, QualityMax);
    PendingMaxRenderDistanceMeters = Settings->GetClampedMaxRenderDistanceMeters();
    PendingAntiAliasingQuality = FMath::Clamp(Settings->AntiAliasingQuality, QualityMin, QualityMax);
    PendingAntiAliasingMethod = FMath::Clamp(Settings->AntiAliasingMethod, 0, 4);
    bPendingTAAUpscaling = Settings->bTAAUpscaling;
    PendingRenderScale = FMath::Clamp(Settings->RenderScale, 50, 200);
    bPendingDynamicResolution = Settings->bDynamicResolution;
    PendingDynamicResolutionUpscaler = FMath::Clamp(Settings->DynamicResolutionUpscaler, 0, 4);
    PendingDLSSQualityMode = FMath::Clamp(Settings->DLSSQualityMode, 0, 5);
    PendingDynamicResolutionMinScale = FMath::Clamp(Settings->DynamicResolutionMinScale, 20, 100);
    PendingDynamicResolutionMaxScale = FMath::Clamp(Settings->DynamicResolutionMaxScale, PendingDynamicResolutionMinScale, 100);
    PendingDynamicResolutionTargetFPS = FMath::Clamp(Settings->DynamicResolutionTargetFPS, 30, 240);
    PendingPostProcessingQuality = FMath::Clamp(Settings->PostProcessingQuality, QualityMin, QualityMax);
    PendingEffectsQuality = FMath::Clamp(Settings->EffectsQuality, QualityMin, QualityMax);
    PendingFoliageQuality = FMath::Clamp(Settings->FoliageQuality, QualityMin, QualityMax);
    PendingShadingQuality = FMath::Clamp(Settings->ShadingQuality, QualityMin, QualityMax);
    PendingGlobalIlluminationQuality = FMath::Clamp(Settings->GlobalIlluminationQuality, QualityMin, QualityMax);
    PendingReflectionQuality = FMath::Clamp(Settings->ReflectionQuality, QualityMin, QualityMax);
    PendingDynamicGlobalIlluminationMethod = FMath::Clamp(Settings->DynamicGlobalIlluminationMethod, QualityMin, QualityMax);
    PendingReflectionMethod = FMath::Clamp(Settings->ReflectionMethod, ReflectionMethodMin, ReflectionMethodMax);
    PendingKeyMappings = Settings->KeyMappings;
    ListeningKeyActionId = NAME_None;
}

void USettingsMenuWidget::ApplyPendingToSettings(UGameSettings* Settings) const
{
    if (!Settings)
    {
        return;
    }

    Settings->MouseSensitivity = PendingMouseSensitivity;
    Settings->MasterVolume = PendingMasterVolume;
    Settings->EnvironmentVolume = PendingEnvironmentVolume;
    Settings->SfxVolume = PendingSfxVolume;
    Settings->WaterVolume = PendingWaterVolume;
    Settings->VehicleVolume = PendingVehicleVolume;
    Settings->ScriptVolume = PendingScriptVolume;
    Settings->BloomIntensity = PendingBloomIntensity;
    Settings->BloomThreshold = PendingBloomThreshold;
    Settings->AmbientOcclusionIntensity = PendingAmbientOcclusionIntensity;
    Settings->Exposure = static_cast<float>(PendingExposure);
    Settings->AutoExposureMinEV = FMath::Clamp(PendingAutoExposureMinEV, -10.0f, 10.0f);
    Settings->AutoExposureMaxEV = FMath::Clamp(PendingAutoExposureMaxEV, Settings->AutoExposureMinEV, 20.0f);
    Settings->AutoExposureSpeedUp = FMath::Clamp(PendingAutoExposureSpeedUp, 0.1f, 20.0f);
    Settings->AutoExposureSpeedDown = FMath::Clamp(PendingAutoExposureSpeedDown, 0.1f, 20.0f);
    Settings->AutoExposureBias = FMath::Clamp(PendingAutoExposureBias, -4.0f, 4.0f);
    Settings->ColorSaturation = FMath::Clamp(PendingColorSaturation, 0.0f, 2.0f);
    Settings->ColorContrast = FMath::Clamp(PendingColorContrast, 0.5f, 2.0f);
    Settings->ColorGamma = FMath::Clamp(PendingColorGamma, 0.5f, 2.0f);
    Settings->WhiteTemp = FMath::Clamp(PendingWhiteTemp, 3000.0f, 10000.0f);
    Settings->SharpenIntensity = FMath::Clamp(PendingSharpenIntensity, 0.0f, 2.0f);
    Settings->bRayTracing = bPendingRayTracing;
    Settings->bAdaptiveRayTracingBudget = bPendingAdaptiveRayTracingBudget;
    Settings->bHeightFog = bPendingHeightFog;
    Settings->bSkyboxCloud = bPendingSkyboxCloud;
    Settings->bCloud = bPendingCloud;
    Settings->bWeatherSurfaceEffect = bPendingWeatherSurfaceEffect;
    Settings->bWeatherRipples = bPendingWeatherRipples;
    Settings->bUnderwaterShafts = bPendingUnderwaterShafts;
    Settings->MotionBlurAmount = PendingMotionBlurAmount;
    Settings->LensFlareIntensity = PendingLensFlareIntensity;
    Settings->VignetteIntensity = PendingVignetteIntensity;
    Settings->ChromaticAberrationIntensity = PendingChromaticAberrationIntensity;
    Settings->FilmGrainIntensity = PendingFilmGrainIntensity;
    Settings->bDepthOfField = bPendingDepthOfField;
    Settings->bGPUOcclusionCulling = bPendingGPUOcclusionCulling;
    Settings->bEditorDarkMode = bPendingDarkMode;
    Settings->bFullscreen = bPendingFullscreen;
    Settings->FullscreenResolutionWidth = PendingFullscreenResolutionWidth;
    Settings->FullscreenResolutionHeight = PendingFullscreenResolutionHeight;
    Settings->bVSyncEnabled = bPendingVSync;
    Settings->bEnableShadows = bPendingShadows;
    Settings->bEnableTouchInterface = bPendingTouchInterface;
    Settings->TouchButtonScale = FMath::Clamp(PendingTouchButtonScale, 0.50f, 2.00f);
    Settings->bAutoFollowPlayerFacingCamera = bPendingAutoCameraFollow;
    Settings->bInvertLookX = bPendingInvertLookX;
    Settings->bInvertLookY = bPendingInvertLookY;
    Settings->bCinematicMode = bPendingCinematicMode;
    Settings->SimulationDistanceMeters = FMath::Clamp(PendingSimulationDistanceMeters, 50.0f, 1000.0f);
    Settings->FrameRateLimit = FMath::Max(0, PendingFrameRateLimit);
    Settings->ShadowQuality = PendingShadowQuality;
    Settings->ShadowDistanceMeters = V3DShadowDistance::Normalize(PendingShadowDistanceMeters);
    Settings->TextureQuality = PendingTextureQuality;
    Settings->MaxTextureResolution = PendingMaxTextureResolution;
    Settings->ViewDistanceQuality = PendingViewDistanceQuality;
    Settings->MaxRenderDistanceMeters = PendingMaxRenderDistanceMeters;
    Settings->AntiAliasingQuality = PendingAntiAliasingQuality;
    Settings->AntiAliasingMethod = FMath::Clamp(PendingAntiAliasingMethod, 0, 4);
    Settings->bTAAUpscaling = bPendingTAAUpscaling;
    Settings->RenderScale = FMath::Clamp(PendingRenderScale, 50, 200);
    Settings->bDynamicResolution = bPendingDynamicResolution;
    Settings->DynamicResolutionUpscaler = FMath::Clamp(PendingDynamicResolutionUpscaler, 0, 4);
    Settings->DLSSQualityMode = FMath::Clamp(PendingDLSSQualityMode, 0, 5);
    Settings->DynamicResolutionMinScale = FMath::Clamp(PendingDynamicResolutionMinScale, 20, 100);
    Settings->DynamicResolutionMaxScale = FMath::Clamp(PendingDynamicResolutionMaxScale, PendingDynamicResolutionMinScale, 100);
    Settings->DynamicResolutionTargetFPS = FMath::Clamp(PendingDynamicResolutionTargetFPS, 30, 240);
    Settings->PostProcessingQuality = PendingPostProcessingQuality;
    Settings->EffectsQuality = PendingEffectsQuality;
    Settings->FoliageQuality = PendingFoliageQuality;
    Settings->ShadingQuality = PendingShadingQuality;
    Settings->GlobalIlluminationQuality = PendingGlobalIlluminationQuality;
    Settings->ReflectionQuality = PendingReflectionQuality;
    Settings->DynamicGlobalIlluminationMethod = PendingDynamicGlobalIlluminationMethod;
    Settings->ReflectionMethod = PendingReflectionMethod;
    Settings->KeyMappings = PendingKeyMappings;
}

void USettingsMenuWidget::RefreshSettingsValues()
{
    TGuardValue<bool> RefreshGuard(bRefreshingControls, true);
    for (int32 Index = 0; Index < ValueTextBlocks.Num() && Index < ValueFields.Num(); ++Index)
    {
        if (UTextBlock* TextBlock = ValueTextBlocks[Index].Get())
        {
            TextBlock->SetText(GetPendingSettingValueText(ValueFields[Index]));
        }
    }

    for (const TPair<TWeakObjectPtr<UButton>, ESettingsField>& Pair : BoundFieldButtons)
    {
        if (UButton* Button = Pair.Key.Get())
        {
            SetButtonTextFromUI(Button, GetSettingButtonText(Pair.Value));
        }
    }
    RefreshRegisteredControls();
    RefreshGeneratedSettingWidgets();
    RefreshKeyMappingButtons();
}

void USettingsMenuWidget::CycleSettingValueFromUI(ESettingsField Field, int32 Direction)
{
    if (bRefreshingControls) return;
    if (IsAutomaticStreamingField(Field)) return;
    if (Field == ESettingsField::DarkMode
        || Field == ESettingsField::InvertLookX
        || Field == ESettingsField::InvertLookY
        || Field == ESettingsField::CinematicMode)
    {
        ToggleSettingFromUI(Field);
        return;
    }
    CyclePendingValue(Field, Direction);
    ApplyAndSaveSettingsFromUI();
}

void USettingsMenuWidget::CycleSettingByNameFromUI(FName FieldNameValue, int32 Direction)
{
    ESettingsField Field = ESettingsField::BloomIntensity;
    if (TryMatchFieldName(FieldNameValue.ToString(), Field))
    {
        CycleSettingValueFromUI(Field, Direction);
    }
}

void USettingsMenuWidget::CycleSettingByButtonTextFromUI(UButton* SourceButton, int32 Direction)
{
    if (!SourceButton)
    {
        return;
    }

    ESettingsField Field = ESettingsField::BloomIntensity;
    if (TryGetSettingFieldFromButtonText(GetButtonTextFromUI(SourceButton), Field))
    {
        CycleSettingValueFromUI(Field, Direction);
    }
}

void USettingsMenuWidget::ApplyAndSaveSettingsFromUI()
{
#if WITH_EDITOR
    if (bRefreshingControls || IsDesignTime()) return;
#else
    if (bRefreshingControls) return;
#endif
    UWorld* World = GetWorld();
    if (UGameManagerSubSystem* SubSystem = UGameManagerSubSystem::GetSubSystem(World))
    {
        UGameSettings* LiveSettings = SubSystem->GetGameSettings();
        const bool bPrevFullscreen = LiveSettings ? LiveSettings->bFullscreen : bPendingFullscreen;
        const int32 PrevResW = LiveSettings ? LiveSettings->FullscreenResolutionWidth : PendingFullscreenResolutionWidth;
        const int32 PrevResH = LiveSettings ? LiveSettings->FullscreenResolutionHeight : PendingFullscreenResolutionHeight;

        ApplyPendingToSettings(LiveSettings);

        if (LiveSettings && (LiveSettings->bFullscreen != bPrevFullscreen
            || LiveSettings->FullscreenResolutionWidth != PrevResW
            || LiveSettings->FullscreenResolutionHeight != PrevResH))
        {
            bPendingDisplayModeApply = true;
        }

        // Coalesce rapid clicks/slider drags via CoreTicker (runs even while paused, outside Slate event stack).
        if (!bPendingDeferredSettingsApply)
        {
            bPendingDeferredSettingsApply = true;
            TWeakObjectPtr<USettingsMenuWidget> WeakSelf(this);
            FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakSelf](float) -> bool
            {
                USettingsMenuWidget* Self = WeakSelf.Get();
                if (!IsValid(Self)) return false;
                Self->bPendingDeferredSettingsApply = false;
                const bool bApplyDisplayMode = Self->bPendingDisplayModeApply;
                Self->bPendingDisplayModeApply = false;
                if (UGameManagerSubSystem* DeferredSub = UGameManagerSubSystem::GetSubSystem(Self->GetWorld()))
                {
                    DeferredSub->UpdateSettings();
                    if (bApplyDisplayMode)
                    {
                        if (UGameSettings* DeferredSettings = DeferredSub->GetGameSettings())
                        {
                            DeferredSettings->ApplyDisplayModeSettings(true);
                        }
                    }
                }
                return false;
            }), 0.05f);
        }
    }

    RefreshSettingsValues();
}

void USettingsMenuWidget::ConfirmSettingsFromUI()
{
    ApplyAndSaveSettingsFromUI();
}

void USettingsMenuWidget::DiscardPendingSettingsFromUI()
{
    InitializeSettingsFromSavedData();
}

void USettingsMenuWidget::CloseSettingsFromUI()
{
    if (FSlateApplication::IsInitialized())
    {
        FSlateApplication::Get().DismissAllMenus();
        FSlateApplication::Get().ReleaseAllPointerCapture();
    }
    // Back/Cancel closes without committing pending changes. The owner decides whether to return
    // to the start menu or pause menu; both surfaces use this same widget contract.
    DiscardPendingSettingsFromUI();
    OnCloseRequested.Broadcast();
}

bool USettingsMenuWidget::HandleEscapeOrBackInput(const FKey& Key)
{
    if (!ListeningKeyActionId.IsNone())
    {
        if (Key == EKeys::Escape)
        {
            ListeningKeyActionId = NAME_None;
            RefreshKeyMappingButtons();
            return true;
        }
        return false;
    }

    if (Key == EKeys::Escape || Key == EKeys::Gamepad_FaceButton_Right)
    {
        CloseSettingsFromUI();
        return true;
    }
    return false;
}

FReply USettingsMenuWidget::NativeOnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent)
{
    if (!ListeningKeyActionId.IsNone())
    {
        if (InKeyEvent.IsRepeat()) return FReply::Handled();
        const FKey PressedKey = InKeyEvent.GetKey();
        if (PressedKey == EKeys::Escape)
        {
            ListeningKeyActionId = NAME_None;
            RefreshKeyMappingButtons();
            return FReply::Handled();
        }
        if (PressedKey.IsValid() && !PressedKey.IsAxis1D() && !PressedKey.IsAxis2D() && !PressedKey.IsAxis3D())
        {
            const FName TargetAction = ListeningKeyActionId;
            ListeningKeyActionId = NAME_None;
            const FKey DefaultKey = FindDefaultKeyForAction(TargetAction);
            if (DefaultKey.IsValid() && PressedKey == DefaultKey)
            {
                PendingKeyMappings.Remove(TargetAction);
            }
            else
            {
                PendingKeyMappings.Add(TargetAction, PressedKey.GetFName());
            }
            ApplyAndSaveSettingsFromUI();
            return FReply::Handled();
        }
        return FReply::Handled();
    }

    if (!InKeyEvent.IsRepeat()
        && (InKeyEvent.GetKey() == EKeys::Escape || InKeyEvent.GetKey() == EKeys::Gamepad_FaceButton_Right))
    {
        CloseSettingsFromUI();
        return FReply::Handled();
    }
    return Super::NativeOnKeyDown(InGeometry, InKeyEvent);
}

TArray<ESettingsField> USettingsMenuWidget::GetSettingFieldList() const
{
    return GetDefaultSettingsFields();
}

FText USettingsMenuWidget::GetSettingLabelText(ESettingsField Field) const
{
    switch (Field)
    {
    case ESettingsField::MouseSensitivity: return FText::FromString(TEXT("Mouse Sensitivity"));
    case ESettingsField::BloomIntensity: return FText::FromString(TEXT("Bloom Intensity"));
    case ESettingsField::BloomThreshold: return FText::FromString(TEXT("Bloom Threshold"));
    case ESettingsField::AmbientOcclusionIntensity: return FText::FromString(TEXT("Ambient Occlusion"));
    case ESettingsField::Exposure: return FText::FromString(TEXT("Exposure"));
    case ESettingsField::AutoExposureMinEV: return FText::FromString(TEXT("Auto Exposure Min"));
    case ESettingsField::AutoExposureMaxEV: return FText::FromString(TEXT("Auto Exposure Max"));
    case ESettingsField::AutoExposureSpeedUp: return FText::FromString(TEXT("Auto Exposure Speed Up"));
    case ESettingsField::AutoExposureSpeedDown: return FText::FromString(TEXT("Auto Exposure Speed Down"));
    case ESettingsField::AutoExposureBias: return FText::FromString(TEXT("Exposure Compensation"));
    case ESettingsField::ColorSaturation: return FText::FromString(TEXT("Color Saturation"));
    case ESettingsField::ColorContrast: return FText::FromString(TEXT("Color Contrast"));
    case ESettingsField::ColorGamma: return FText::FromString(TEXT("Color Gamma"));
    case ESettingsField::WhiteTemp: return FText::FromString(TEXT("Color Temperature"));
    case ESettingsField::SharpenIntensity: return FText::FromString(TEXT("Sharpen"));
    case ESettingsField::RayTracing: return FText::FromString(TEXT("Ray Tracing"));
    case ESettingsField::AdaptiveRayTracingBudget: return FText::FromString(TEXT("Adaptive RT Budget"));
    case ESettingsField::HeightFog: return FText::FromString(TEXT("Height Fog"));
    case ESettingsField::SkyboxCloud: return FText::FromString(TEXT("Cloud"));
    case ESettingsField::Cloud: return FText::FromString(TEXT("Volumetric Cloud"));
    case ESettingsField::WeatherSurfaceEffect: return FText::FromString(TEXT("Weather Surface Effect"));
    case ESettingsField::WeatherRipples: return FText::FromString(TEXT("  Rain Ripples"));
    case ESettingsField::UnderwaterShafts: return FText::FromString(TEXT("Underwater Shafts"));
    case ESettingsField::MasterVolume: return FText::FromString(TEXT("Master Volume"));
    case ESettingsField::EnvironmentVolume: return FText::FromString(TEXT("Environment Volume"));
    case ESettingsField::SfxVolume: return FText::FromString(TEXT("SFX Volume"));
    case ESettingsField::WaterVolume: return FText::FromString(TEXT("Water Volume"));
    case ESettingsField::VehicleVolume: return FText::FromString(TEXT("Vehicle Volume"));
    case ESettingsField::ScriptVolume: return FText::FromString(TEXT("Script & UI Volume"));
    case ESettingsField::MotionBlurAmount: return FText::FromString(TEXT("Motion Blur"));
    case ESettingsField::LensFlareIntensity: return FText::FromString(TEXT("Lens Flare"));
    case ESettingsField::VignetteIntensity: return FText::FromString(TEXT("Vignette"));
    case ESettingsField::ChromaticAberrationIntensity: return FText::FromString(TEXT("Chromatic Aberration"));
    case ESettingsField::FilmGrainIntensity: return FText::FromString(TEXT("Film Grain"));
    case ESettingsField::DepthOfField: return FText::FromString(TEXT("Depth of Field"));
    case ESettingsField::GPUOcclusionCulling: return FText::FromString(TEXT("GPU Occlusion Culling"));
    case ESettingsField::DarkMode: return FText::FromString(TEXT("Dark Mode"));
    case ESettingsField::Fullscreen: return FText::FromString(TEXT("Fullscreen"));
    case ESettingsField::FullscreenResolution: return FText::FromString(TEXT("Fullscreen Resolution"));
    case ESettingsField::VSync: return FText::FromString(TEXT("V-Sync"));
    case ESettingsField::FrameRateLimit: return FText::FromString(TEXT("Max Frame Rate"));
    case ESettingsField::Shadows: return FText::FromString(TEXT("Shadows"));
    case ESettingsField::TouchInterface: return FText::FromString(TEXT("Touch Interface"));
    case ESettingsField::TouchButtonScale: return FText::FromString(TEXT("Touch Button Size"));
    case ESettingsField::AutoCameraFollow: return FText::FromString(TEXT("Auto Follow Camera"));
    case ESettingsField::InvertLookX: return FText::FromString(TEXT("Invert Look X"));
    case ESettingsField::InvertLookY: return FText::FromString(TEXT("Invert Look Y"));
    case ESettingsField::CinematicMode: return FText::FromString(TEXT("Cinematic Mode"));
    case ESettingsField::SimulationDistanceMeters: return FText::FromString(TEXT("Simulation Distance"));
    case ESettingsField::ShadowQuality: return FText::FromString(TEXT("Shadow Quality"));
    case ESettingsField::ShadowDistanceMeters: return FText::FromString(TEXT("Shadow Distance"));
    case ESettingsField::TextureQuality: return FText::FromString(TEXT("Texture Quality"));
    case ESettingsField::MaxTextureResolution: return FText::FromString(TEXT("Max Texture Resolution"));
    case ESettingsField::ViewDistanceQuality: return FText::FromString(TEXT("Render Distance Quality"));
    case ESettingsField::MaxRenderDistanceMeters: return FText::FromString(TEXT("Max Render Distance"));
    case ESettingsField::QualityProfile: return FText::FromString(TEXT("Quality Profile"));
    case ESettingsField::StreamingDistanceMultiplier: return FText::FromString(TEXT("Streaming Distance Multiplier"));
    case ESettingsField::StreamingUnloadDistanceMultiplier: return FText::FromString(TEXT("Streaming Unload Multiplier"));
    case ESettingsField::ObjectStreamingRadiusMeters: return FText::FromString(TEXT("Object Streaming Radius"));
    case ESettingsField::StreamingSceneSpawnBudget: return FText::FromString(TEXT("Scene Spawn Budget"));
    case ESettingsField::StreamingNodeBudgetPerFrame: return FText::FromString(TEXT("Node Budget Per Frame"));
    case ESettingsField::AntiAliasingQuality: return FText::FromString(TEXT("Anti-Aliasing Quality"));
    case ESettingsField::AntiAliasingMethod: return FText::FromString(TEXT("Anti-Aliasing Method"));
    case ESettingsField::TAAUpscaling: return FText::FromString(TEXT("TAA Upscaling"));
    case ESettingsField::RenderScale: return FText::FromString(TEXT("Render Scale"));
    case ESettingsField::DynamicResolution: return FText::FromString(TEXT("Dynamic Resolution"));
    case ESettingsField::DynamicResolutionUpscaler: return FText::FromString(TEXT("  Upscaler"));
    case ESettingsField::DLSSQualityMode: return FText::FromString(TEXT("  DLSS Quality"));
    case ESettingsField::DynamicResolutionMinScale: return FText::FromString(TEXT("  Min Render Scale"));
    case ESettingsField::DynamicResolutionMaxScale: return FText::FromString(TEXT("  Max Render Scale"));
    case ESettingsField::DynamicResolutionTargetFPS: return FText::FromString(TEXT("  Target FPS"));
    case ESettingsField::PostProcessingQuality: return FText::FromString(TEXT("Post Processing"));
    case ESettingsField::EffectsQuality: return FText::FromString(TEXT("Effects"));
    case ESettingsField::FoliageQuality: return FText::FromString(TEXT("Foliage"));
    case ESettingsField::ShadingQuality: return FText::FromString(TEXT("Shading"));
    case ESettingsField::GlobalIlluminationQuality: return FText::FromString(TEXT("GI Quality"));
    case ESettingsField::ReflectionQuality: return FText::FromString(TEXT("Reflection Quality"));
    case ESettingsField::DynamicGlobalIlluminationMethod: return FText::FromString(TEXT("GI Method"));
    case ESettingsField::ReflectionMethod: return FText::FromString(TEXT("Reflection Method"));
    default: break;
    }
    return FText::FromString(TEXT("Unknown"));
}

FText USettingsMenuWidget::GetPendingSettingValueText(ESettingsField Field) const
{
    return GetFieldValueTextFromPending(Field);
}

FText USettingsMenuWidget::GetSettingButtonText(ESettingsField Field) const
{
    return FText::FromString(FString::Printf(TEXT("%s: %s"), *GetSettingLabelText(Field).ToString(), *GetPendingSettingValueText(Field).ToString()));
}

TArray<FText> USettingsMenuWidget::GetSettingOptionTexts(ESettingsField Field) const
{
    TArray<FText> Options;

    switch (Field)
    {
    case ESettingsField::MouseSensitivity:
        for (int32 Index = 1; Index <= 100; ++Index)
            Options.Add(FText::FromString(FString::Printf(TEXT("%.2fx"), Index * 0.05f)));
        break;
    case ESettingsField::TouchButtonScale:
        for (int32 Index = 10; Index <= 40; ++Index)
            Options.Add(FText::FromString(FString::Printf(TEXT("%.2fx"), Index * 0.05f)));
        break;
    case ESettingsField::BloomIntensity:
        for (float Value = BloomIntensityMin; Value <= BloomIntensityMax + KINDA_SMALL_NUMBER; Value += BloomStep)
        {
            Options.Add(FText::FromString(FString::Printf(TEXT("%.2f"), Value)));
        }
        break;
    case ESettingsField::BloomThreshold:
        for (float Value = BloomThresholdMin; Value <= BloomThresholdMax + KINDA_SMALL_NUMBER; Value += BloomStep)
        {
            Options.Add(FText::FromString(FString::Printf(TEXT("%.2f"), Value)));
        }
        break;
    case ESettingsField::AmbientOcclusionIntensity:
        for (float Value = AmbientOcclusionMin; Value <= AmbientOcclusionMax + KINDA_SMALL_NUMBER; Value += AmbientOcclusionStep)
        {
            Options.Add(FText::FromString(FString::Printf(TEXT("%.2f"), Value)));
        }
        break;
    case ESettingsField::Exposure:
        Options.Add(FText::FromString(TEXT("Auto")));
        for (int32 Value = ExposureManualMin; Value <= ExposureManualMax; ++Value)
        {
            Options.Add(FText::FromString(FString::Printf(TEXT("%d EV"), Value)));
        }
        break;
    case ESettingsField::RayTracing:
    case ESettingsField::AdaptiveRayTracingBudget:
    case ESettingsField::HeightFog:
    case ESettingsField::SkyboxCloud:
    case ESettingsField::Cloud:
    case ESettingsField::WeatherSurfaceEffect:
    case ESettingsField::WeatherRipples:
    case ESettingsField::UnderwaterShafts:
    case ESettingsField::DepthOfField:
    case ESettingsField::GPUOcclusionCulling:
    case ESettingsField::DarkMode:
    case ESettingsField::Fullscreen:
    case ESettingsField::VSync:
    case ESettingsField::Shadows:
    case ESettingsField::TouchInterface:
    case ESettingsField::AutoCameraFollow:
    case ESettingsField::InvertLookX:
    case ESettingsField::InvertLookY:
    case ESettingsField::CinematicMode:
    case ESettingsField::TAAUpscaling:
    case ESettingsField::DynamicResolution:
        Options.Add(GetBoolText(false));
        Options.Add(GetBoolText(true));
        break;
    case ESettingsField::AntiAliasingMethod:
        Options.Add(FText::FromString(TEXT("None")));
        Options.Add(FText::FromString(TEXT("FXAA")));
        Options.Add(FText::FromString(TEXT("TAA")));
        Options.Add(FText::FromString(TEXT("MSAA")));
        Options.Add(FText::FromString(TEXT("TSR")));
        break;
    case ESettingsField::DynamicResolutionUpscaler:
        Options.Add(FText::FromString(UGameSettings::IsDLSSSupported() ? TEXT("Auto (DLSS)") : TEXT("Auto (TSR)")));
        Options.Add(FText::FromString(UGameSettings::IsDLSSSupported() ? TEXT("DLSS") : TEXT("DLSS (Fallback: TSR)")));
        Options.Add(FText::FromString(TEXT("TSR")));
        Options.Add(FText::FromString(TEXT("TAAU")));
        Options.Add(FText::FromString(TEXT("Spatial")));
        break;
    case ESettingsField::DLSSQualityMode:
        Options.Add(FText::FromString(TEXT("Auto")));
        Options.Add(FText::FromString(TEXT("Ultra Performance")));
        Options.Add(FText::FromString(TEXT("Performance")));
        Options.Add(FText::FromString(TEXT("Balanced")));
        Options.Add(FText::FromString(TEXT("Quality")));
        Options.Add(FText::FromString(TEXT("DLAA")));
        break;
    case ESettingsField::DynamicResolutionTargetFPS:
        Options.Add(FText::FromString(TEXT("30 FPS")));
        Options.Add(FText::FromString(TEXT("60 FPS")));
        Options.Add(FText::FromString(TEXT("90 FPS")));
        Options.Add(FText::FromString(TEXT("120 FPS")));
        Options.Add(FText::FromString(TEXT("144 FPS")));
        break;
    case ESettingsField::DynamicGlobalIlluminationMethod:
        for (int32 Value = QualityMin; Value <= QualityMax; ++Value)
        {
            Options.Add(GetDynamicGlobalIlluminationMethodText(Value));
        }
        break;
    case ESettingsField::ReflectionMethod:
        for (int32 Value = ReflectionMethodMin; Value <= ReflectionMethodMax; ++Value)
        {
            Options.Add(GetReflectionMethodText(Value));
        }
        break;
    case ESettingsField::QualityProfile:
        for (int32 Quality = 0; Quality <= 3; ++Quality) Options.Add(GetQualityText(Quality));
        Options.Add(FText::FromString(TEXT("Custom")));
        break;
    case ESettingsField::ShadowDistanceMeters:
        for (int32 Value = V3DShadowDistance::Minimum; Value <= V3DShadowDistance::Maximum; Value += V3DShadowDistance::Step)
            Options.Add(FText::FromString(FString::Printf(TEXT("%d m"), Value)));
        break;
    case ESettingsField::MaxRenderDistanceMeters:
        for (int32 Value = 1024; Value <= 32768; Value += 1024)
            Options.Add(FText::FromString(FString::Printf(TEXT("%d m"), Value)));
        break;
    case ESettingsField::MaxTextureResolution:
        {
            static const int32 OptionsPx[] = {256, 512, 768, 1024, 1536, 2048, 4096};
            for (const int32 Value : OptionsPx)
            {
                Options.Add(FText::FromString(FString::Printf(TEXT("%d px"), Value)));
            }
        }
        break;
    case ESettingsField::FullscreenResolution:
        {
            Options.Add(FText::FromString(TEXT("Current (Auto)")));
            TArray<FIntPoint> ResList;
            UGameSettings::GetAvailableFullscreenResolutions(ResList);
            for (const FIntPoint& Res : ResList)
            {
                Options.Add(FText::FromString(FString::Printf(TEXT("%dx%d"), Res.X, Res.Y)));
            }
        }
        break;
    case ESettingsField::FrameRateLimit:
        {
            static const int32 FpsOptions[] = {0, 30, 60, 90, 120, 144, 165, 240};
            for (const int32 Fps : FpsOptions)
            {
                Options.Add(Fps <= 0
                    ? FText::FromString(TEXT("Unlimited"))
                    : FText::FromString(FString::Printf(TEXT("%d FPS"), Fps)));
            }
        }
        break;
    default:
        for (int32 Value = QualityMin; Value <= QualityMax; ++Value)
        {
            Options.Add(GetQualityText(Value));
        }
        break;
    }

    return Options;
}

FText USettingsMenuWidget::GetButtonTextFromUI(UButton* SourceButton) const
{
    if (!SourceButton)
    {
        return FText::GetEmpty();
    }

    if (UTextBlock* TextBlock = Cast<UTextBlock>(SourceButton->GetContent()))
    {
        return TextBlock->GetText();
    }

    return FText::GetEmpty();
}

bool USettingsMenuWidget::SetButtonTextFromUI(UButton* SourceButton, const FText& NewText) const
{
    if (!SourceButton)
    {
        return false;
    }

    if (UTextBlock* TextBlock = Cast<UTextBlock>(SourceButton->GetContent()))
    {
        TextBlock->SetText(NewText);
        return true;
    }

    return false;
}

bool USettingsMenuWidget::TryGetSettingFieldFromButtonText(const FText& ButtonText, ESettingsField& OutField) const
{
    return TryMatchFieldName(StripValuePart(ButtonText.ToString()), OutField);
}

void USettingsMenuWidget::CyclePendingValue(ESettingsField Field, int32 Direction)
{
    switch (Field)
    {
    case ESettingsField::MouseSensitivity: CycleFloat(PendingMouseSensitivity, 0.05f, 5.0f, 0.05f, Direction); break;
    case ESettingsField::MasterVolume: CycleFloat(PendingMasterVolume, 0.0f, 1.0f, 0.05f, Direction); break;
    case ESettingsField::EnvironmentVolume: CycleFloat(PendingEnvironmentVolume, 0.0f, 1.0f, 0.05f, Direction); break;
    case ESettingsField::SfxVolume: CycleFloat(PendingSfxVolume, 0.0f, 1.0f, 0.05f, Direction); break;
    case ESettingsField::WaterVolume: CycleFloat(PendingWaterVolume, 0.0f, 1.0f, 0.05f, Direction); break;
    case ESettingsField::VehicleVolume: CycleFloat(PendingVehicleVolume, 0.0f, 1.0f, 0.05f, Direction); break;
    case ESettingsField::ScriptVolume: CycleFloat(PendingScriptVolume, 0.0f, 1.0f, 0.05f, Direction); break;
    case ESettingsField::TouchButtonScale: CycleFloat(PendingTouchButtonScale, 0.50f, 2.00f, 0.05f, Direction); break;
    case ESettingsField::BloomIntensity: CycleFloat(PendingBloomIntensity, BloomIntensityMin, BloomIntensityMax, BloomStep, Direction); break;
    case ESettingsField::BloomThreshold: CycleFloat(PendingBloomThreshold, BloomThresholdMin, BloomThresholdMax, BloomStep, Direction); break;
    case ESettingsField::MotionBlurAmount: CycleFloat(PendingMotionBlurAmount, MotionBlurMin, MotionBlurMax, MotionBlurStep, Direction); break;
    case ESettingsField::LensFlareIntensity: CycleFloat(PendingLensFlareIntensity, LensFlareMin, LensFlareMax, LensFlareStep, Direction); break;
    case ESettingsField::VignetteIntensity: CycleFloat(PendingVignetteIntensity, VignetteMin, VignetteMax, VignetteStep, Direction); break;
    case ESettingsField::ChromaticAberrationIntensity: CycleFloat(PendingChromaticAberrationIntensity, ChromaticAberrationMin, ChromaticAberrationMax, ChromaticAberrationStep, Direction); break;
    case ESettingsField::FilmGrainIntensity: CycleFloat(PendingFilmGrainIntensity, FilmGrainMin, FilmGrainMax, FilmGrainStep, Direction); break;
    case ESettingsField::AmbientOcclusionIntensity: CycleFloat(PendingAmbientOcclusionIntensity, AmbientOcclusionMin, AmbientOcclusionMax, AmbientOcclusionStep, Direction); break;
    case ESettingsField::Exposure: CycleInt(PendingExposure, ExposureAutoValue, ExposureManualMax, Direction); break;
    case ESettingsField::AutoExposureMinEV:
        CycleFloat(PendingAutoExposureMinEV, -10.0f, 10.0f, 0.5f, Direction);
        if (PendingAutoExposureMaxEV < PendingAutoExposureMinEV) PendingAutoExposureMaxEV = PendingAutoExposureMinEV;
        break;
    case ESettingsField::AutoExposureMaxEV:
        CycleFloat(PendingAutoExposureMaxEV, -10.0f, 20.0f, 0.5f, Direction);
        if (PendingAutoExposureMaxEV < PendingAutoExposureMinEV) PendingAutoExposureMinEV = PendingAutoExposureMaxEV;
        break;
    case ESettingsField::AutoExposureSpeedUp:
        CycleFloat(PendingAutoExposureSpeedUp, 0.1f, 20.0f, 0.5f, Direction);
        break;
    case ESettingsField::AutoExposureSpeedDown:
        CycleFloat(PendingAutoExposureSpeedDown, 0.1f, 20.0f, 0.5f, Direction);
        break;
    case ESettingsField::AutoExposureBias:
        CycleFloat(PendingAutoExposureBias, -4.0f, 4.0f, 0.1f, Direction);
        break;
    case ESettingsField::ColorSaturation:
        CycleFloat(PendingColorSaturation, 0.0f, 2.0f, 0.05f, Direction);
        break;
    case ESettingsField::ColorContrast:
        CycleFloat(PendingColorContrast, 0.5f, 2.0f, 0.05f, Direction);
        break;
    case ESettingsField::ColorGamma:
        CycleFloat(PendingColorGamma, 0.5f, 2.0f, 0.05f, Direction);
        break;
    case ESettingsField::WhiteTemp:
        CycleFloat(PendingWhiteTemp, 3000.0f, 10000.0f, 250.0f, Direction);
        break;
    case ESettingsField::SharpenIntensity:
        CycleFloat(PendingSharpenIntensity, 0.0f, 2.0f, 0.1f, Direction);
        break;
    case ESettingsField::RayTracing: bPendingRayTracing = !bPendingRayTracing; break;
    case ESettingsField::AdaptiveRayTracingBudget: bPendingAdaptiveRayTracingBudget = !bPendingAdaptiveRayTracingBudget; break;
    case ESettingsField::HeightFog: bPendingHeightFog = !bPendingHeightFog; break;
    case ESettingsField::SkyboxCloud: bPendingSkyboxCloud = !bPendingSkyboxCloud; break;
    case ESettingsField::Cloud: bPendingCloud = !bPendingCloud; break;
    case ESettingsField::WeatherSurfaceEffect: bPendingWeatherSurfaceEffect = !bPendingWeatherSurfaceEffect; break;
    case ESettingsField::WeatherRipples: if (bPendingWeatherSurfaceEffect) bPendingWeatherRipples = !bPendingWeatherRipples; break;
    case ESettingsField::UnderwaterShafts: bPendingUnderwaterShafts = !bPendingUnderwaterShafts; break;
    case ESettingsField::DepthOfField: bPendingDepthOfField = !bPendingDepthOfField; break;
    case ESettingsField::GPUOcclusionCulling: bPendingGPUOcclusionCulling = !bPendingGPUOcclusionCulling; break;
    case ESettingsField::DarkMode: bPendingDarkMode = !bPendingDarkMode; break;
    case ESettingsField::Fullscreen: bPendingFullscreen = !bPendingFullscreen; break;
    case ESettingsField::FullscreenResolution:
        {
            TArray<FIntPoint> ResList;
            UGameSettings::GetAvailableFullscreenResolutions(ResList);
            const int32 TotalCount = ResList.Num() + 1;
            int32 CurrentIdx = 0;
            if (PendingFullscreenResolutionWidth > 0 && PendingFullscreenResolutionHeight > 0)
            {
                for (int32 I = 0; I < ResList.Num(); ++I)
                {
                    if (ResList[I].X == PendingFullscreenResolutionWidth && ResList[I].Y == PendingFullscreenResolutionHeight)
                    {
                        CurrentIdx = I + 1;
                        break;
                    }
                }
            }
            const int32 NextIdx = (CurrentIdx + NormalizedDirection(Direction) + TotalCount) % TotalCount;
            if (NextIdx == 0)
            {
                PendingFullscreenResolutionWidth = 0;
                PendingFullscreenResolutionHeight = 0;
            }
            else if (ResList.IsValidIndex(NextIdx - 1))
            {
                PendingFullscreenResolutionWidth = ResList[NextIdx - 1].X;
                PendingFullscreenResolutionHeight = ResList[NextIdx - 1].Y;
            }
            break;
        }
    case ESettingsField::VSync: bPendingVSync = !bPendingVSync; break;
    case ESettingsField::Shadows: bPendingShadows = !bPendingShadows; break;
    case ESettingsField::TouchInterface: bPendingTouchInterface = !bPendingTouchInterface; break;
    case ESettingsField::AutoCameraFollow: bPendingAutoCameraFollow = !bPendingAutoCameraFollow; break;
    case ESettingsField::InvertLookX: bPendingInvertLookX = !bPendingInvertLookX; break;
    case ESettingsField::InvertLookY: bPendingInvertLookY = !bPendingInvertLookY; break;
    case ESettingsField::ShadowDistanceMeters:
        {
            int32 Step = V3DShadowDistance::Normalize(PendingShadowDistanceMeters) / V3DShadowDistance::Step;
            CycleInt(Step, 1, 32, Direction);
            PendingShadowDistanceMeters = Step * V3DShadowDistance::Step;
        }
        break;
    case ESettingsField::ShadowQuality: CycleInt(PendingShadowQuality, QualityMin, QualityMax, Direction); break;
    case ESettingsField::TextureQuality: CycleInt(PendingTextureQuality, QualityMin, QualityMax, Direction); break;
    case ESettingsField::MaxTextureResolution: CycleTextureResolution(PendingMaxTextureResolution, Direction); break;
    case ESettingsField::FrameRateLimit:
        {
            static const int32 FpsValues[] = {0, 30, 60, 90, 120, 144, 165, 240};
            constexpr int32 Count = static_cast<int32>(UE_ARRAY_COUNT(FpsValues));
            int32 Idx = 0;
            for (int32 I = 0; I < Count; ++I) { if (FpsValues[I] == PendingFrameRateLimit) { Idx = I; break; } }
            PendingFrameRateLimit = FpsValues[(Idx + (Direction >= 0 ? 1 : -1) + Count) % Count];
        }
        break;
    case ESettingsField::QualityProfile:
        {
            int32 Quality = GetPendingQualityProfileIndex();
            if (Quality == INDEX_NONE) Quality = Direction < 0 ? 0 : -1;
            CycleInt(Quality, 0, 3, Direction);
            SetPendingQualityProfile(Quality);
        }
        break;
    case ESettingsField::ViewDistanceQuality: CycleInt(PendingViewDistanceQuality, QualityMin, QualityMax, Direction); break;
    case ESettingsField::MaxRenderDistanceMeters:
        {
            int32 Step = PendingMaxRenderDistanceMeters / 1024;
            CycleInt(Step, 1, 32, Direction);
            PendingMaxRenderDistanceMeters = Step * 1024;
        }
        break;
    case ESettingsField::StreamingDistanceMultiplier: CycleFloat(PendingStreamingDistanceMultiplier, StreamingDistanceMin, StreamingDistanceMax, StreamingDistanceStep, Direction); break;
    case ESettingsField::StreamingUnloadDistanceMultiplier: CycleFloat(PendingStreamingUnloadDistanceMultiplier, StreamingUnloadMin, StreamingUnloadMax, StreamingUnloadStep, Direction); break;
    case ESettingsField::SimulationDistanceMeters: CycleFloat(PendingSimulationDistanceMeters, 50.0f, 1000.0f, 25.0f, Direction); break;
    case ESettingsField::ObjectStreamingRadiusMeters: CycleFloat(PendingObjectStreamingRadiusMeters, ObjectRadiusMin, ObjectRadiusMax, ObjectRadiusStep, Direction); break;
    case ESettingsField::StreamingSceneSpawnBudget: CycleInt(PendingStreamingSceneSpawnBudget, 1, 32, Direction); break;
    case ESettingsField::StreamingNodeBudgetPerFrame: CycleInt(PendingStreamingNodeBudgetPerFrame, 1, 256, Direction); break;
    case ESettingsField::AntiAliasingQuality: CycleInt(PendingAntiAliasingQuality, QualityMin, QualityMax, Direction); break;
    case ESettingsField::AntiAliasingMethod: CycleInt(PendingAntiAliasingMethod, 0, 4, Direction); break;
    case ESettingsField::TAAUpscaling:
        if (!IsSettingFieldInteractable(ESettingsField::TAAUpscaling)) return;
        bPendingTAAUpscaling = !bPendingTAAUpscaling;
        break;
    case ESettingsField::RenderScale:
        PendingRenderScale = WrapIndex(PendingRenderScale + NormalizedDirection(Direction) * 5, 50, 200);
        break;
    case ESettingsField::DynamicResolution:
        if (UGameSettings::IsDynamicResolutionSupported()) bPendingDynamicResolution = !bPendingDynamicResolution;
        break;
    case ESettingsField::DynamicResolutionUpscaler: CycleInt(PendingDynamicResolutionUpscaler, 0, 4, Direction); break;
    case ESettingsField::DLSSQualityMode: CycleInt(PendingDLSSQualityMode, 0, 5, Direction); break;
    case ESettingsField::DynamicResolutionMinScale:
        PendingDynamicResolutionMinScale = WrapIndex(PendingDynamicResolutionMinScale + NormalizedDirection(Direction) * 5, 20, 100);
        if (PendingDynamicResolutionMaxScale < PendingDynamicResolutionMinScale)
            PendingDynamicResolutionMaxScale = PendingDynamicResolutionMinScale;
        break;
    case ESettingsField::DynamicResolutionMaxScale:
        PendingDynamicResolutionMaxScale = WrapIndex(PendingDynamicResolutionMaxScale + NormalizedDirection(Direction) * 5, PendingDynamicResolutionMinScale, 100);
        break;
    case ESettingsField::DynamicResolutionTargetFPS:
        {
            static const int32 DynFpsValues[] = {30, 60, 90, 120, 144};
            int32 Idx = 1;
            for (int32 I = 0; I < static_cast<int32>(UE_ARRAY_COUNT(DynFpsValues)); ++I)
                if (DynFpsValues[I] == PendingDynamicResolutionTargetFPS) { Idx = I; break; }
            PendingDynamicResolutionTargetFPS = DynFpsValues[WrapIndex(Idx + NormalizedDirection(Direction), 0, static_cast<int32>(UE_ARRAY_COUNT(DynFpsValues)) - 1)];
        }
        break;
    case ESettingsField::PostProcessingQuality: CycleInt(PendingPostProcessingQuality, QualityMin, QualityMax, Direction); break;
    case ESettingsField::EffectsQuality: CycleInt(PendingEffectsQuality, QualityMin, QualityMax, Direction); break;
    case ESettingsField::FoliageQuality: CycleInt(PendingFoliageQuality, QualityMin, QualityMax, Direction); break;
    case ESettingsField::ShadingQuality: CycleInt(PendingShadingQuality, QualityMin, QualityMax, Direction); break;
    case ESettingsField::GlobalIlluminationQuality: CycleInt(PendingGlobalIlluminationQuality, QualityMin, QualityMax, Direction); break;
    case ESettingsField::ReflectionQuality: CycleInt(PendingReflectionQuality, QualityMin, QualityMax, Direction); break;
    case ESettingsField::DynamicGlobalIlluminationMethod: CycleInt(PendingDynamicGlobalIlluminationMethod, QualityMin, QualityMax, Direction); break;
    case ESettingsField::ReflectionMethod: CycleInt(PendingReflectionMethod, ReflectionMethodMin, ReflectionMethodMax, Direction); break;
    default: break;
    }
}

bool USettingsMenuWidget::TryMatchFieldName(const FString& Input, ESettingsField& OutField) const
{
    const FString NormalizedInput = NormalizeFieldText(StripValuePart(Input));
    for (ESettingsField Field : GetDefaultSettingsFields())
    {
        const FString Label = NormalizeFieldText(GetSettingLabelText(Field).ToString());
        const FString Name = NormalizeFieldText(FieldName(Field).ToString());
        if (NormalizedInput == Label || NormalizedInput == Name)
        {
            OutField = Field;
            return true;
        }
    }
    return false;
}

FText USettingsMenuWidget::GetFieldValueTextFromPending(ESettingsField Field) const
{
    switch (Field)
    {
    case ESettingsField::MouseSensitivity: return FText::FromString(FString::Printf(TEXT("%.2fx"), PendingMouseSensitivity));
    case ESettingsField::MasterVolume: return FText::FromString(FString::Printf(TEXT("%d%%"), FMath::RoundToInt(PendingMasterVolume * 100.0f)));
    case ESettingsField::EnvironmentVolume: return FText::FromString(FString::Printf(TEXT("%d%%"), FMath::RoundToInt(PendingEnvironmentVolume * 100.0f)));
    case ESettingsField::SfxVolume: return FText::FromString(FString::Printf(TEXT("%d%%"), FMath::RoundToInt(PendingSfxVolume * 100.0f)));
    case ESettingsField::WaterVolume: return FText::FromString(FString::Printf(TEXT("%d%%"), FMath::RoundToInt(PendingWaterVolume * 100.0f)));
    case ESettingsField::VehicleVolume: return FText::FromString(FString::Printf(TEXT("%d%%"), FMath::RoundToInt(PendingVehicleVolume * 100.0f)));
    case ESettingsField::ScriptVolume: return FText::FromString(FString::Printf(TEXT("%d%%"), FMath::RoundToInt(PendingScriptVolume * 100.0f)));
    case ESettingsField::TouchButtonScale: return FText::FromString(FString::Printf(TEXT("%.2fx"), PendingTouchButtonScale));
    case ESettingsField::BloomIntensity: return FText::FromString(FString::Printf(TEXT("%.2f"), PendingBloomIntensity));
    case ESettingsField::BloomThreshold: return FText::FromString(FString::Printf(TEXT("%.2f"), PendingBloomThreshold));
    case ESettingsField::MotionBlurAmount: return PendingMotionBlurAmount <= 0.001f ? FText::FromString(TEXT("Off")) : FText::FromString(FString::Printf(TEXT("%.0f%%"), PendingMotionBlurAmount * 100.0f));
    case ESettingsField::LensFlareIntensity: return PendingLensFlareIntensity <= 0.001f ? FText::FromString(TEXT("Off")) : FText::FromString(FString::Printf(TEXT("%.2f"), PendingLensFlareIntensity));
    case ESettingsField::VignetteIntensity: return PendingVignetteIntensity <= 0.001f ? FText::FromString(TEXT("Off")) : FText::FromString(FString::Printf(TEXT("%.0f%%"), PendingVignetteIntensity * 100.0f));
    case ESettingsField::ChromaticAberrationIntensity: return PendingChromaticAberrationIntensity <= 0.001f ? FText::FromString(TEXT("Off")) : FText::FromString(FString::Printf(TEXT("%.2f"), PendingChromaticAberrationIntensity));
    case ESettingsField::FilmGrainIntensity: return PendingFilmGrainIntensity <= 0.001f ? FText::FromString(TEXT("Off")) : FText::FromString(FString::Printf(TEXT("%.0f%%"), PendingFilmGrainIntensity * 100.0f));
    case ESettingsField::AmbientOcclusionIntensity: return FText::FromString(FString::Printf(TEXT("%.2f"), PendingAmbientOcclusionIntensity));
    case ESettingsField::Exposure:
        return PendingExposure == ExposureAutoValue
            ? FText::FromString(TEXT("Auto"))
            : FText::FromString(FString::Printf(TEXT("%d EV"), PendingExposure));
    case ESettingsField::AutoExposureMinEV:
        return FText::FromString(FString::Printf(TEXT("%.1f EV"), PendingAutoExposureMinEV));
    case ESettingsField::AutoExposureMaxEV:
        return FText::FromString(FString::Printf(TEXT("%.1f EV"), PendingAutoExposureMaxEV));
    case ESettingsField::AutoExposureSpeedUp:
        return FText::FromString(FString::Printf(TEXT("%.1f"), PendingAutoExposureSpeedUp));
    case ESettingsField::AutoExposureSpeedDown:
        return FText::FromString(FString::Printf(TEXT("%.1f"), PendingAutoExposureSpeedDown));
    case ESettingsField::AutoExposureBias:
        return FText::FromString(FString::Printf(TEXT("%+.1f EV"), PendingAutoExposureBias));
    case ESettingsField::ColorSaturation:
        return FText::FromString(FString::Printf(TEXT("%.0f%%"), PendingColorSaturation * 100.0f));
    case ESettingsField::ColorContrast:
        return FText::FromString(FString::Printf(TEXT("%.0f%%"), PendingColorContrast * 100.0f));
    case ESettingsField::ColorGamma:
        return FText::FromString(FString::Printf(TEXT("%.0f%%"), PendingColorGamma * 100.0f));
    case ESettingsField::WhiteTemp:
        return FText::FromString(FString::Printf(TEXT("%.0f K"), PendingWhiteTemp));
    case ESettingsField::SharpenIntensity:
        return PendingSharpenIntensity <= 0.001f ? FText::FromString(TEXT("Off")) : FText::FromString(FString::Printf(TEXT("%.1f"), PendingSharpenIntensity));
    case ESettingsField::RayTracing: return GetBoolText(bPendingRayTracing);
    case ESettingsField::AdaptiveRayTracingBudget: return GetBoolText(bPendingAdaptiveRayTracingBudget);
    case ESettingsField::HeightFog: return GetBoolText(bPendingHeightFog);
    case ESettingsField::SkyboxCloud: return GetBoolText(bPendingSkyboxCloud);
    case ESettingsField::Cloud: return GetBoolText(bPendingCloud);
    case ESettingsField::WeatherSurfaceEffect: return GetBoolText(bPendingWeatherSurfaceEffect);
    case ESettingsField::WeatherRipples: return GetBoolText(bPendingWeatherRipples);
    case ESettingsField::UnderwaterShafts: return GetBoolText(bPendingUnderwaterShafts);
    case ESettingsField::DepthOfField: return GetBoolText(bPendingDepthOfField);
    case ESettingsField::GPUOcclusionCulling: return GetBoolText(bPendingGPUOcclusionCulling);
    case ESettingsField::DarkMode: return GetBoolText(bPendingDarkMode);
    case ESettingsField::Fullscreen: return GetBoolText(bPendingFullscreen);
    case ESettingsField::FullscreenResolution:
        return (PendingFullscreenResolutionWidth >= 640 && PendingFullscreenResolutionHeight >= 480)
            ? FText::FromString(FString::Printf(TEXT("%dx%d"), PendingFullscreenResolutionWidth, PendingFullscreenResolutionHeight))
            : FText::FromString(TEXT("Current (Auto)"));
    case ESettingsField::VSync: return GetBoolText(bPendingVSync);
    case ESettingsField::Shadows: return GetBoolText(bPendingShadows);
    case ESettingsField::TouchInterface: return GetBoolText(bPendingTouchInterface);
    case ESettingsField::AutoCameraFollow: return GetBoolText(bPendingAutoCameraFollow);
    case ESettingsField::InvertLookX: return GetBoolText(bPendingInvertLookX);
    case ESettingsField::InvertLookY: return GetBoolText(bPendingInvertLookY);
    case ESettingsField::CinematicMode: return GetBoolText(bPendingCinematicMode);
    case ESettingsField::SimulationDistanceMeters: return FText::FromString(FString::Printf(TEXT("%.0f m"), PendingSimulationDistanceMeters));
    case ESettingsField::FrameRateLimit:
        return PendingFrameRateLimit <= 0
            ? FText::FromString(TEXT("Unlimited"))
            : FText::FromString(FString::Printf(TEXT("%d FPS"), PendingFrameRateLimit));
    case ESettingsField::ShadowQuality: return GetQualityText(bPendingCinematicMode ? 4 : PendingShadowQuality);
    case ESettingsField::ShadowDistanceMeters: return FText::FromString(FString::Printf(TEXT("%d m"), PendingShadowDistanceMeters));
    case ESettingsField::TextureQuality: return GetQualityText(bPendingCinematicMode ? 4 : PendingTextureQuality);
    case ESettingsField::MaxTextureResolution: return FText::FromString(FString::Printf(TEXT("%d px"), PendingMaxTextureResolution));
    case ESettingsField::QualityProfile:
        {
            if (bPendingCinematicMode)
            {
                return FText::FromString(TEXT("Cinematic"));
            }
            const int32 Profile = GetPendingQualityProfileIndex();
            return Profile == INDEX_NONE ? FText::FromString(TEXT("Custom")) : GetQualityText(Profile);
        }
    case ESettingsField::ViewDistanceQuality: return GetQualityText(bPendingCinematicMode ? 4 : PendingViewDistanceQuality);
    case ESettingsField::MaxRenderDistanceMeters: return FText::FromString(FString::Printf(TEXT("%d m"), PendingMaxRenderDistanceMeters));
    case ESettingsField::StreamingDistanceMultiplier: return FText::FromString(FString::Printf(TEXT("%.0fx"), PendingStreamingDistanceMultiplier));
    case ESettingsField::StreamingUnloadDistanceMultiplier: return FText::FromString(FString::Printf(TEXT("%.2fx"), PendingStreamingUnloadDistanceMultiplier));
    case ESettingsField::ObjectStreamingRadiusMeters: return FText::FromString(FString::Printf(TEXT("%.0f m"), PendingObjectStreamingRadiusMeters));
    case ESettingsField::StreamingSceneSpawnBudget: return FText::AsNumber(PendingStreamingSceneSpawnBudget);
    case ESettingsField::StreamingNodeBudgetPerFrame: return FText::AsNumber(PendingStreamingNodeBudgetPerFrame);
    case ESettingsField::AntiAliasingQuality: return GetQualityText(bPendingCinematicMode ? 4 : PendingAntiAliasingQuality);
    case ESettingsField::AntiAliasingMethod:
        {
            const TArray<FText> Opts = GetSettingOptionTexts(ESettingsField::AntiAliasingMethod);
            return Opts.IsValidIndex(PendingAntiAliasingMethod) ? Opts[PendingAntiAliasingMethod] : FText::FromString(TEXT("TSR"));
        }
    case ESettingsField::TAAUpscaling: return GetBoolText(bPendingTAAUpscaling);
    case ESettingsField::RenderScale: return FText::FromString(FString::Printf(TEXT("%d%%"), PendingRenderScale));
    case ESettingsField::DynamicResolution:
        return UGameSettings::IsDynamicResolutionSupported()
            ? GetBoolText(bPendingDynamicResolution)
            : NSLOCTEXT("V3DUI", "DynamicResolutionUnsupported", "Unsupported");
    case ESettingsField::DynamicResolutionUpscaler:
        {
            const TArray<FText> Opts = GetSettingOptionTexts(ESettingsField::DynamicResolutionUpscaler);
            return Opts.IsValidIndex(PendingDynamicResolutionUpscaler) ? Opts[PendingDynamicResolutionUpscaler] : FText::FromString(TEXT("Auto"));
        }
    case ESettingsField::DLSSQualityMode:
        {
            const TArray<FText> Opts = GetSettingOptionTexts(ESettingsField::DLSSQualityMode);
            return Opts.IsValidIndex(PendingDLSSQualityMode) ? Opts[PendingDLSSQualityMode] : FText::FromString(TEXT("Auto"));
        }
    case ESettingsField::DynamicResolutionMinScale: return FText::FromString(FString::Printf(TEXT("%d%%"), PendingDynamicResolutionMinScale));
    case ESettingsField::DynamicResolutionMaxScale: return FText::FromString(FString::Printf(TEXT("%d%%"), PendingDynamicResolutionMaxScale));
    case ESettingsField::DynamicResolutionTargetFPS: return FText::FromString(FString::Printf(TEXT("%d FPS"), PendingDynamicResolutionTargetFPS));
    case ESettingsField::PostProcessingQuality: return GetQualityText(bPendingCinematicMode ? 4 : PendingPostProcessingQuality);
    case ESettingsField::EffectsQuality: return GetQualityText(bPendingCinematicMode ? 4 : PendingEffectsQuality);
    case ESettingsField::FoliageQuality: return GetQualityText(bPendingCinematicMode ? 4 : PendingFoliageQuality);
    case ESettingsField::ShadingQuality: return GetQualityText(bPendingCinematicMode ? 4 : PendingShadingQuality);
    case ESettingsField::GlobalIlluminationQuality: return GetQualityText(bPendingCinematicMode ? 4 : PendingGlobalIlluminationQuality);
    case ESettingsField::ReflectionQuality: return GetQualityText(bPendingCinematicMode ? 4 : PendingReflectionQuality);
    case ESettingsField::DynamicGlobalIlluminationMethod: return GetDynamicGlobalIlluminationMethodText(PendingDynamicGlobalIlluminationMethod);
    case ESettingsField::ReflectionMethod: return GetReflectionMethodText(PendingReflectionMethod);
    default: break;
    }
    return FText::FromString(TEXT("-"));
}

FText USettingsMenuWidget::GetQualityText(int32 Value) const
{
    if (Value >= 4)
    {
        return FText::FromString(TEXT("Cinematic"));
    }
    switch (FMath::Clamp(Value, QualityMin, QualityMax))
    {
    case 0: return FText::FromString(TEXT("Low"));
    case 1: return FText::FromString(TEXT("Medium"));
    case 2: return FText::FromString(TEXT("High"));
    case 3: return FText::FromString(TEXT("Epic"));
    default: break;
    }
    return FText::AsNumber(Value);
}

FText USettingsMenuWidget::GetBoolText(bool bValue) const
{
    return FText::FromString(bValue ? TEXT("On") : TEXT("Off"));
}

FText USettingsMenuWidget::GetDynamicGlobalIlluminationMethodText(int32 Value) const
{
    switch (FMath::Clamp(Value, QualityMin, QualityMax))
    {
    case 0: return FText::FromString(TEXT("None"));
    case 1: return FText::FromString(TEXT("Lumen"));
    case 2: return FText::FromString(TEXT("Screen Space"));
    case 3: return FText::FromString(TEXT("Plugin"));
    default: break;
    }
    return FText::AsNumber(Value);
}

FText USettingsMenuWidget::GetReflectionMethodText(int32 Value) const
{
    switch (FMath::Clamp(Value, ReflectionMethodMin, ReflectionMethodMax))
    {
    case 0: return FText::FromString(TEXT("None"));
    case 1: return FText::FromString(TEXT("Lumen"));
    case 2: return FText::FromString(TEXT("Screen Space"));
    default: break;
    }
    return FText::AsNumber(Value);
}

void USettingsMenuWidget::CycleBloomIntensityFromUI() { CycleSettingValueFromUI(ESettingsField::BloomIntensity); }
void USettingsMenuWidget::CycleBloomThresholdFromUI() { CycleSettingValueFromUI(ESettingsField::BloomThreshold); }
void USettingsMenuWidget::CycleAmbientOcclusionIntensityFromUI() { CycleSettingValueFromUI(ESettingsField::AmbientOcclusionIntensity); }
void USettingsMenuWidget::CycleExposureFromUI() { CycleSettingValueFromUI(ESettingsField::Exposure); }
void USettingsMenuWidget::CycleRayTracingFromUI() { CycleSettingValueFromUI(ESettingsField::RayTracing); }
void USettingsMenuWidget::CycleAdaptiveRayTracingBudgetFromUI() { CycleSettingValueFromUI(ESettingsField::AdaptiveRayTracingBudget); }
void USettingsMenuWidget::CycleHeightFogFromUI() { CycleSettingValueFromUI(ESettingsField::HeightFog); }
void USettingsMenuWidget::CycleSkyboxCloudFromUI() { CycleSettingValueFromUI(ESettingsField::SkyboxCloud); }
void USettingsMenuWidget::CycleCloudFromUI() { CycleSettingValueFromUI(ESettingsField::Cloud); }
void USettingsMenuWidget::CycleWeatherSurfaceEffectFromUI() { CycleSettingValueFromUI(ESettingsField::WeatherSurfaceEffect); }
void USettingsMenuWidget::CycleWeatherRipplesFromUI() { CycleSettingValueFromUI(ESettingsField::WeatherRipples); }
void USettingsMenuWidget::CycleUnderwaterShaftsFromUI() { CycleSettingValueFromUI(ESettingsField::UnderwaterShafts); }
void USettingsMenuWidget::CycleMotionBlurAmountFromUI() { CycleSettingValueFromUI(ESettingsField::MotionBlurAmount); }
void USettingsMenuWidget::CycleLensFlareIntensityFromUI() { CycleSettingValueFromUI(ESettingsField::LensFlareIntensity); }
void USettingsMenuWidget::CycleVignetteIntensityFromUI() { CycleSettingValueFromUI(ESettingsField::VignetteIntensity); }
void USettingsMenuWidget::CycleChromaticAberrationIntensityFromUI() { CycleSettingValueFromUI(ESettingsField::ChromaticAberrationIntensity); }
void USettingsMenuWidget::CycleFilmGrainIntensityFromUI() { CycleSettingValueFromUI(ESettingsField::FilmGrainIntensity); }
void USettingsMenuWidget::CycleDepthOfFieldFromUI() { CycleSettingValueFromUI(ESettingsField::DepthOfField); }
void USettingsMenuWidget::CycleGPUOcclusionCullingFromUI() { CycleSettingValueFromUI(ESettingsField::GPUOcclusionCulling); }
void USettingsMenuWidget::CycleDarkModeFromUI() { CycleSettingValueFromUI(ESettingsField::DarkMode); }
void USettingsMenuWidget::CycleFullscreenFromUI() { CycleSettingValueFromUI(ESettingsField::Fullscreen); }
void USettingsMenuWidget::CycleFullscreenResolutionFromUI() { CycleSettingValueFromUI(ESettingsField::FullscreenResolution); }
void USettingsMenuWidget::CycleVSyncFromUI() { CycleSettingValueFromUI(ESettingsField::VSync); }
void USettingsMenuWidget::CycleShadowsFromUI() { CycleSettingValueFromUI(ESettingsField::Shadows); }
void USettingsMenuWidget::CycleTouchInterfaceFromUI() { CycleSettingValueFromUI(ESettingsField::TouchInterface); }
void USettingsMenuWidget::CycleAutoCameraFollowFromUI() { CycleSettingValueFromUI(ESettingsField::AutoCameraFollow); }
void USettingsMenuWidget::CycleInvertLookXFromUI() { CycleSettingValueFromUI(ESettingsField::InvertLookX); }
void USettingsMenuWidget::CycleInvertLookYFromUI() { CycleSettingValueFromUI(ESettingsField::InvertLookY); }
void USettingsMenuWidget::CycleCinematicModeFromUI() { ToggleSettingFromUI(ESettingsField::CinematicMode); }
void USettingsMenuWidget::CycleSimulationDistanceMetersFromUI() { CycleSettingValueFromUI(ESettingsField::SimulationDistanceMeters); }

void USettingsMenuWidget::ShowCinematicWarningDialog(const bool bShow)
{
    if (!bShow)
    {
        if (IsValid(NativeCinematicWarningOverlay))
        {
            NativeCinematicWarningOverlay->SetVisibility(ESlateVisibility::Collapsed);
        }
        return;
    }

    if (!IsValid(NativeCinematicWarningOverlay) && IsValid(WidgetTree) && IsValid(NativeLayout))
    {
        UBorder* OverlayBackdrop = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass());
        OverlayBackdrop->SetBrushColor(FLinearColor(0.0f, 0.0f, 0.0f, 0.72f));
        OverlayBackdrop->SetHorizontalAlignment(HAlign_Center);
        OverlayBackdrop->SetVerticalAlignment(VAlign_Center);
        if (UCanvasPanelSlot* BackdropSlot = NativeLayout->AddChildToCanvas(OverlayBackdrop))
        {
            BackdropSlot->SetAnchors(FAnchors(0.0f, 0.0f, 1.0f, 1.0f));
            BackdropSlot->SetOffsets(FMargin(0.0f));
            BackdropSlot->SetZOrder(100);
        }

        USizeBox* DialogSize = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass());
        DialogSize->SetWidthOverride(640.0f);
        OverlayBackdrop->SetContent(DialogSize);

        UBorder* Card = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass());
        Card->SetBrushColor(FLinearColor(0.09f, 0.10f, 0.13f, 0.98f));
        Card->SetPadding(FMargin(28.0f));
        DialogSize->SetContent(Card);

        UVerticalBox* VBox = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass());
        Card->SetContent(VBox);

        UTextBlock* TitleText = AddText(
            VBox,
            NSLOCTEXT("V3DUI", "CinematicWarningTitle", "Enable Cinematic Mode?"),
            true);
        if (IsValid(TitleText))
        {
            TitleText->SetColorAndOpacity(FSlateColor(FLinearColor(1.0f, 0.78f, 0.25f, 1.0f)));
            if (UVerticalBoxSlot* TitleSlot = Cast<UVerticalBoxSlot>(TitleText->Slot))
            {
                TitleSlot->SetPadding(FMargin(0.0f, 0.0f, 0.0f, 14.0f));
            }
        }

        UTextBlock* BodyText = AddText(
            VBox,
            NSLOCTEXT(
                "V3DUI",
                "CinematicWarningBody",
                "Cinematic Mode locks all quality settings to Cinematic, renders every dynamic light as a real light with zero decal fallback, and forces LOD 0 globally.\n\n"
                "This significantly increases GPU/VRAM and RAM usage and may cause low frame rates or out-of-memory crashes. If the application crashes, Cinematic Mode will automatically turn off on the next launch."),
            false);
        if (IsValid(BodyText))
        {
            BodyText->SetAutoWrapText(true);
            BodyText->SetColorAndOpacity(FSlateColor(FLinearColor(0.92f, 0.94f, 0.98f, 1.0f)));
            if (UVerticalBoxSlot* BodySlot = Cast<UVerticalBoxSlot>(BodyText->Slot))
            {
                BodySlot->SetPadding(FMargin(0.0f, 0.0f, 0.0f, 22.0f));
            }
        }

        UHorizontalBox* ButtonRow = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass());
        if (UVerticalBoxSlot* RowSlot = VBox->AddChildToVerticalBox(ButtonRow))
        {
            RowSlot->SetHorizontalAlignment(HAlign_Right);
        }

        UButton* CancelBtn = AddButton(ButtonRow, NSLOCTEXT("V3DUI", "Cancel", "Cancel"));
        if (IsValid(CancelBtn))
        {
            CancelBtn->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::CancelEnableCinematicModeFromUI);
            CancelBtn->OnClicked.AddDynamic(this, &USettingsMenuWidget::CancelEnableCinematicModeFromUI);
            if (UWidget* CancelParent = CancelBtn->GetParent())
            {
                if (UHorizontalBoxSlot* CancelSlot = Cast<UHorizontalBoxSlot>(CancelParent->Slot))
                {
                    CancelSlot->SetPadding(FMargin(0.0f, 0.0f, 12.0f, 0.0f));
                }
            }
        }

        UButton* ConfirmBtn = AddButton(ButtonRow, NSLOCTEXT("V3DUI", "EnableCinematic", "Enable Cinematic Mode"));
        if (IsValid(ConfirmBtn))
        {
            ConfirmBtn->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::ConfirmEnableCinematicModeFromUI);
            ConfirmBtn->OnClicked.AddDynamic(this, &USettingsMenuWidget::ConfirmEnableCinematicModeFromUI);
        }

        NativeCinematicWarningOverlay = OverlayBackdrop;
    }

    if (IsValid(NativeCinematicWarningOverlay))
    {
        NativeCinematicWarningOverlay->SetVisibility(ESlateVisibility::Visible);
    }
    else
    {
        // Fallback when using a custom Blueprint layout without NativeLayout: enable directly.
        ConfirmEnableCinematicModeFromUI();
    }
}

void USettingsMenuWidget::ConfirmEnableCinematicModeFromUI()
{
    ShowCinematicWarningDialog(false);
    bPendingCinematicMode = true;
    ApplyAndSaveSettingsFromUI();
}

void USettingsMenuWidget::CancelEnableCinematicModeFromUI()
{
    ShowCinematicWarningDialog(false);
    RefreshSettingsValues();
}

void USettingsMenuWidget::CycleFrameRateLimitFromUI() { CycleSettingValueFromUI(ESettingsField::FrameRateLimit); }
void USettingsMenuWidget::CycleShadowDistanceMetersFromUI() { CycleSettingValueFromUI(ESettingsField::ShadowDistanceMeters); }
void USettingsMenuWidget::CycleShadowQualityFromUI() { CycleSettingValueFromUI(ESettingsField::ShadowQuality); }
void USettingsMenuWidget::CycleTextureQualityFromUI() { CycleSettingValueFromUI(ESettingsField::TextureQuality); }
void USettingsMenuWidget::CycleMaxTextureResolutionFromUI() { CycleSettingValueFromUI(ESettingsField::MaxTextureResolution); }
int32 USettingsMenuWidget::GetPendingQualityProfileIndex() const
{
    const int32 Q = FMath::Clamp(PendingViewDistanceQuality, 0, 3);
    const bool bMatches = PendingViewDistanceQuality == Q && PendingShadowQuality == Q
        && PendingTextureQuality == Q && PendingAntiAliasingQuality == Q
        && PendingPostProcessingQuality == Q && PendingEffectsQuality == Q
        && PendingFoliageQuality == Q && PendingShadingQuality == Q
        && PendingGlobalIlluminationQuality == Q && PendingReflectionQuality == Q
        && PendingMaxTextureResolution == 256 * (Q + 1)
        && PendingMaxRenderDistanceMeters == (1024 << Q)
        && PendingShadowDistanceMeters == V3DShadowDistance::Profile(Q)
        && bPendingRayTracing == (Q >= 2) && bPendingCloud == (Q >= 1) && bPendingHeightFog
        && PendingDynamicGlobalIlluminationMethod == (Q >= 2 ? 1 : 0)
        && PendingReflectionMethod == (Q >= 2 ? 1 : (Q == 1 ? 2 : 0));
    return bMatches ? Q : INDEX_NONE;
}

void USettingsMenuWidget::SetPendingQualityProfile(const int32 Quality)
{
    UGameSettings* Snapshot = NewObject<UGameSettings>();
    ApplyPendingToSettings(Snapshot);
    Snapshot->ApplyQualityProfile(static_cast<EQualitySettings>(FMath::Clamp(Quality, 0, 3)));
    CopySettingsToPending(Snapshot);
}

void USettingsMenuWidget::CycleQualityProfileFromUI() { CycleSettingValueFromUI(ESettingsField::QualityProfile); }
void USettingsMenuWidget::CycleMaxRenderDistanceMetersFromUI() { CycleSettingValueFromUI(ESettingsField::MaxRenderDistanceMeters); }
void USettingsMenuWidget::CycleViewDistanceQualityFromUI() { CycleSettingValueFromUI(ESettingsField::ViewDistanceQuality); }
void USettingsMenuWidget::CycleStreamingDistanceMultiplierFromUI() { /* automatic from ViewDistanceQuality */ }
void USettingsMenuWidget::CycleStreamingUnloadDistanceMultiplierFromUI() { /* automatic from ViewDistanceQuality */ }
void USettingsMenuWidget::CycleObjectStreamingRadiusMetersFromUI() { /* automatic from ViewDistanceQuality */ }
void USettingsMenuWidget::CycleStreamingSceneSpawnBudgetFromUI() { /* automatic from ViewDistanceQuality */ }
void USettingsMenuWidget::CycleStreamingNodeBudgetPerFrameFromUI() { /* automatic from ViewDistanceQuality */ }
void USettingsMenuWidget::CycleAntiAliasingQualityFromUI() { CycleSettingValueFromUI(ESettingsField::AntiAliasingQuality); }
void USettingsMenuWidget::CycleAntiAliasingMethodFromUI() { CycleSettingValueFromUI(ESettingsField::AntiAliasingMethod); }
void USettingsMenuWidget::CycleTAAUpscalingFromUI() { CycleSettingValueFromUI(ESettingsField::TAAUpscaling); }
void USettingsMenuWidget::CycleRenderScaleFromUI() { CycleSettingValueFromUI(ESettingsField::RenderScale); }
void USettingsMenuWidget::CycleDynamicResolutionFromUI() { CycleSettingValueFromUI(ESettingsField::DynamicResolution); }
void USettingsMenuWidget::CycleDynamicResolutionUpscalerFromUI() { CycleSettingValueFromUI(ESettingsField::DynamicResolutionUpscaler); }
void USettingsMenuWidget::CycleDLSSQualityModeFromUI() { CycleSettingValueFromUI(ESettingsField::DLSSQualityMode); }
void USettingsMenuWidget::CycleDynamicResolutionMinScaleFromUI() { CycleSettingValueFromUI(ESettingsField::DynamicResolutionMinScale); }
void USettingsMenuWidget::CycleDynamicResolutionMaxScaleFromUI() { CycleSettingValueFromUI(ESettingsField::DynamicResolutionMaxScale); }
void USettingsMenuWidget::CycleDynamicResolutionTargetFPSFromUI() { CycleSettingValueFromUI(ESettingsField::DynamicResolutionTargetFPS); }
void USettingsMenuWidget::CyclePostProcessingQualityFromUI() { CycleSettingValueFromUI(ESettingsField::PostProcessingQuality); }
void USettingsMenuWidget::CycleEffectsQualityFromUI() { CycleSettingValueFromUI(ESettingsField::EffectsQuality); }
void USettingsMenuWidget::CycleFoliageQualityFromUI() { CycleSettingValueFromUI(ESettingsField::FoliageQuality); }
void USettingsMenuWidget::CycleShadingQualityFromUI() { CycleSettingValueFromUI(ESettingsField::ShadingQuality); }
void USettingsMenuWidget::CycleGlobalIlluminationQualityFromUI() { CycleSettingValueFromUI(ESettingsField::GlobalIlluminationQuality); }
void USettingsMenuWidget::CycleReflectionQualityFromUI() { CycleSettingValueFromUI(ESettingsField::ReflectionQuality); }
void USettingsMenuWidget::CycleDynamicGlobalIlluminationMethodFromUI() { CycleSettingValueFromUI(ESettingsField::DynamicGlobalIlluminationMethod); }
void USettingsMenuWidget::CycleReflectionMethodFromUI() { CycleSettingValueFromUI(ESettingsField::ReflectionMethod); }

void USettingsMenuWidget::SelectSettingsTab(const ESettingsTab Tab)
{
    ActiveTab = Tab;
    ListeningKeyActionId = NAME_None;
    ActiveRenderingSection = INDEX_NONE;
    ActiveControlsSection = INDEX_NONE;
    if (IsValid(NativeRenderingScroll))
    {
        NativeRenderingScroll->SetVisibility(ActiveTab == ESettingsTab::Rendering ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
        NativeRenderingScroll->ScrollToStart();
    }
    if (IsValid(NativeAudioScroll))
    {
        NativeAudioScroll->SetVisibility(ActiveTab == ESettingsTab::Audio ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
    }
    if (IsValid(NativeControlsScroll))
    {
        NativeControlsScroll->SetVisibility(ActiveTab == ESettingsTab::Controls ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
        NativeControlsScroll->ScrollToStart();
    }
    if (IsValid(NativeAboutScroll))
    {
        NativeAboutScroll->SetVisibility(ActiveTab == ESettingsTab::About ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
        NativeAboutScroll->ScrollToStart();
    }
    RefreshSectionVisibility();
    UpdateTabAppearance();
    RefreshKeyMappingButtons();
}

void USettingsMenuWidget::OpenSettingsSection(const ESettingsTab Tab, const int32 SectionIndex)
{
    ListeningKeyActionId = NAME_None;
    if (Tab == ESettingsTab::Rendering)
    {
        ActiveRenderingSection = SectionIndex;
        if (IsValid(NativeRenderingScroll)) NativeRenderingScroll->ScrollToStart();
    }
    else if (Tab == ESettingsTab::Controls)
    {
        ActiveControlsSection = SectionIndex;
        if (IsValid(NativeControlsScroll)) NativeControlsScroll->ScrollToStart();
    }
    RefreshSectionVisibility();
    RefreshKeyMappingButtons();
}

void USettingsMenuWidget::HandleRenderingSectionBackClicked()
{
    OpenSettingsSection(ESettingsTab::Rendering, INDEX_NONE);
}

void USettingsMenuWidget::HandleControlsSectionBackClicked()
{
    OpenSettingsSection(ESettingsTab::Controls, INDEX_NONE);
}

void USettingsMenuWidget::RefreshSectionVisibility()
{
    const bool bInRenderingSection = RenderingSectionTitles.IsValidIndex(ActiveRenderingSection);
    if (IsValid(NativeRenderingSectionMenu))
    {
        NativeRenderingSectionMenu->SetVisibility(bInRenderingSection ? ESlateVisibility::Collapsed : ESlateVisibility::Visible);
    }
    if (IsValid(NativeRenderingSectionHeaderRow))
    {
        NativeRenderingSectionHeaderRow->SetVisibility(bInRenderingSection ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
    }
    if (IsValid(NativeRenderingSectionTitle) && bInRenderingSection)
    {
        NativeRenderingSectionTitle->SetText(FText::FromString(RenderingSectionTitles[ActiveRenderingSection]));
    }
    for (int32 i = 0; i < NativeRenderingSectionContainers.Num(); ++i)
    {
        if (IsValid(NativeRenderingSectionContainers[i]))
        {
            NativeRenderingSectionContainers[i]->SetVisibility(
                (bInRenderingSection && i == ActiveRenderingSection) ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
        }
    }

    const bool bInControlsSection = ControlsSectionTitles.IsValidIndex(ActiveControlsSection);
    if (IsValid(NativeControlsSectionMenu))
    {
        NativeControlsSectionMenu->SetVisibility(bInControlsSection ? ESlateVisibility::Collapsed : ESlateVisibility::Visible);
    }
    if (IsValid(NativeControlsSectionHeaderRow))
    {
        NativeControlsSectionHeaderRow->SetVisibility(bInControlsSection ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
    }
    if (IsValid(NativeControlsSectionTitle) && bInControlsSection)
    {
        NativeControlsSectionTitle->SetText(FText::FromString(ControlsSectionTitles[ActiveControlsSection]));
    }
    for (int32 i = 0; i < NativeControlsSectionContainers.Num(); ++i)
    {
        if (IsValid(NativeControlsSectionContainers[i]))
        {
            NativeControlsSectionContainers[i]->SetVisibility(
                (bInControlsSection && i == ActiveControlsSection) ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
        }
    }
}

void USettingsMenuWidget::HandleRenderingTabClicked()
{
    SelectSettingsTab(ESettingsTab::Rendering);
}

void USettingsMenuWidget::HandleAudioTabClicked()
{
    SelectSettingsTab(ESettingsTab::Audio);
}

void USettingsMenuWidget::HandleControlsTabClicked()
{
    SelectSettingsTab(ESettingsTab::Controls);
}

void USettingsMenuWidget::HandleAboutTabClicked()
{
    SelectSettingsTab(ESettingsTab::About);
}

void USettingsMenuWidget::BeginListeningForKeyMapping(const FName ActionId)
{
    if (ActionId.IsNone()) return;
    ListeningKeyActionId = (ListeningKeyActionId == ActionId) ? NAME_None : ActionId;
    SetKeyboardFocus();
    RefreshKeyMappingButtons();
}

void USettingsMenuWidget::ResetKeyMappingsFromUI()
{
    ListeningKeyActionId = NAME_None;
    PendingKeyMappings.Reset();
    ApplyAndSaveSettingsFromUI();
}

FText USettingsMenuWidget::GetKeyMappingButtonText(const FName ActionId) const
{
    if (ListeningKeyActionId == ActionId)
    {
        return NSLOCTEXT("V3DUI", "PressAnyKey", "Press any key... (Esc: Cancel)");
    }
    if (const FName* OverrideName = PendingKeyMappings.Find(ActionId))
    {
        const FKey OverrideKey(*OverrideName);
        if (OverrideKey.IsValid())
        {
            return OverrideKey.GetDisplayName();
        }
    }
    const FKey DefaultKey = FindDefaultKeyForAction(ActionId);
    return DefaultKey.IsValid() ? DefaultKey.GetDisplayName() : NSLOCTEXT("V3DUI", "Unbound", "Unbound");
}

void USettingsMenuWidget::RefreshKeyMappingButtons()
{
    for (int32 Index = 0; Index < NativeKeyMappingButtons.Num() && Index < NativeKeyActionIds.Num(); ++Index)
    {
        if (UButton* Button = NativeKeyMappingButtons[Index].Get())
        {
            SetButtonTextFromUI(Button, GetKeyMappingButtonText(NativeKeyActionIds[Index]));
        }
    }
}

void USettingsMenuWidget::UpdateTabAppearance()
{
    const V3DHUDStyle::FAuthoringPalette Palette = V3DHUDStyle::GetAuthoringPalette(V3DHUDStyle::IsDarkMode(this));
    const FLinearColor ActiveColor = Palette.Selection;
    const FLinearColor InactiveColor = Palette.Panel;
    if (IsValid(NativeRenderingTabButton))
    {
        V3DHUDStyle::ApplyButton(*NativeRenderingTabButton,
            ActiveTab == ESettingsTab::Rendering ? ActiveColor : InactiveColor, HoveredButtonTint);
    }
    if (IsValid(NativeAudioTabButton))
    {
        V3DHUDStyle::ApplyButton(*NativeAudioTabButton,
            ActiveTab == ESettingsTab::Audio ? ActiveColor : InactiveColor, HoveredButtonTint);
    }
    if (IsValid(NativeControlsTabButton))
    {
        V3DHUDStyle::ApplyButton(*NativeControlsTabButton,
            ActiveTab == ESettingsTab::Controls ? ActiveColor : InactiveColor, HoveredButtonTint);
    }
    if (IsValid(NativeAboutTabButton))
    {
        V3DHUDStyle::ApplyButton(*NativeAboutTabButton,
            ActiveTab == ESettingsTab::About ? ActiveColor : InactiveColor, HoveredButtonTint);
    }
}

void USettingsMenuWidget::BuildNativeLayout()
{
    if (!IsValid(FontObject)) FontObject = V3DHUDStyle::FindFontRuntime();
    NativeControls.Reset();
    NativeOptionLabels.Reset();
    NativeValueLabels.Reset();
    NativeFieldLabels.Reset();
    NativeControlFields.Reset();
    NativeKeyActionLabels.Reset();
    NativeKeyMappingButtons.Reset();
    NativeKeyActionIds.Reset();
    NativeApply = nullptr;
    NativeRenderingTabButton = nullptr;
    NativeAudioTabButton = nullptr;
    NativeControlsTabButton = nullptr;
    NativeAboutTabButton = nullptr;
    NativeRenderingScroll = nullptr;
    NativeAudioScroll = nullptr;
    NativeControlsScroll = nullptr;
    NativeAboutScroll = nullptr;
    NativeRenderingSectionMenu = nullptr;
    NativeRenderingSectionHeaderRow = nullptr;
    NativeRenderingSectionBackButton = nullptr;
    NativeRenderingSectionTitle = nullptr;
    NativeRenderingSectionContainers.Reset();
    NativeControlsSectionMenu = nullptr;
    NativeControlsSectionHeaderRow = nullptr;
    NativeControlsSectionBackButton = nullptr;
    NativeControlsSectionTitle = nullptr;
    NativeControlsSectionContainers.Reset();
    NativeSectionMenuButtons.Reset();
    NativeAboutBodyTexts.Reset();
    for (USettingsSectionButtonBinding* Binding : SectionButtonBindings)
    {
        if (IsValid(Binding)) Binding->Unbind();
    }
    SectionButtonBindings.Reset();
    RenderingSectionTitles.Reset();
    ControlsSectionTitles.Reset();
    ActiveRenderingSection = INDEX_NONE;
    ActiveControlsSection = INDEX_NONE;
    NativeKeyMappingsHeader = nullptr;
    NativeResetKeyMappingsButton = nullptr;
    NativeCinematicWarningOverlay = nullptr;

    UBorder* Panel = AddPanel(PanelSize, FVector2D::ZeroVector);
    UVerticalBox* Content = WidgetTree->ConstructWidget<UVerticalBox>();
    Panel->SetContent(Content);
    UOverlay* Header = WidgetTree->ConstructWidget<UOverlay>();
    Content->AddChildToVerticalBox(Header);
    NativeTitle = AddText(Header, NSLOCTEXT("V3DUI", "Settings", "Settings"), true);
    if (UOverlaySlot* TitleSlot = Cast<UOverlaySlot>(NativeTitle->Slot))
    {
        TitleSlot->SetHorizontalAlignment(HAlign_Center);
        TitleSlot->SetVerticalAlignment(VAlign_Center);
        TitleSlot->SetPadding(FMargin(0.f, 8.f));
    }
    NativeBack = AddButton(Header, NSLOCTEXT("V3DUI", "Back", "Back"));
    if (UWidget* BackContent = IsValid(NativeBack) ? NativeBack->GetContent() : nullptr) if (UButtonSlot* BackContentSlot = Cast<UButtonSlot>(BackContent->Slot)) BackContentSlot->SetPadding(FMargin(12.f));
    if (USizeBox* Size = Cast<USizeBox>(NativeBack->GetParent())) Size->SetMinDesiredWidth(128.f);
    if (UWidget* BackParent = IsValid(NativeBack) ? NativeBack->GetParent() : nullptr) if (UOverlaySlot* BackOverlaySlot = Cast<UOverlaySlot>(BackParent->Slot))
    {
        BackOverlaySlot->SetHorizontalAlignment(HAlign_Left);
        BackOverlaySlot->SetVerticalAlignment(VAlign_Center);
        BackOverlaySlot->SetPadding(FMargin(32.f, 0.f));
    }

    // Tab bar: Rendering | Audio | Controls
    UHorizontalBox* TabBar = WidgetTree->ConstructWidget<UHorizontalBox>();
    if (UVerticalBoxSlot* TabBarSlot = Content->AddChildToVerticalBox(TabBar))
    {
        TabBarSlot->SetPadding(FMargin(32.f, 8.f, 32.f, 12.f));
    }
    NativeRenderingTabButton = AddButton(TabBar, NSLOCTEXT("V3DUI", "TabRendering", "Rendering"));
    if (USizeBox* TabSize = Cast<USizeBox>(NativeRenderingTabButton->GetParent()))
    {
        if (UHorizontalBoxSlot* TabSlot = Cast<UHorizontalBoxSlot>(TabSize->Slot))
        {
            TabSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
            TabSlot->SetPadding(FMargin(0.f, 0.f, 6.f, 0.f));
        }
    }
    NativeAudioTabButton = AddButton(TabBar, NSLOCTEXT("V3DUI", "TabAudio", "Audio"));
    if (USizeBox* TabSize = Cast<USizeBox>(NativeAudioTabButton->GetParent()))
    {
        if (UHorizontalBoxSlot* TabSlot = Cast<UHorizontalBoxSlot>(TabSize->Slot))
        {
            TabSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
            TabSlot->SetPadding(FMargin(6.f, 0.f, 6.f, 0.f));
        }
    }
    NativeControlsTabButton = AddButton(TabBar, NSLOCTEXT("V3DUI", "TabControls", "Controls"));
    if (USizeBox* TabSize = Cast<USizeBox>(NativeControlsTabButton->GetParent()))
    {
        if (UHorizontalBoxSlot* TabSlot = Cast<UHorizontalBoxSlot>(TabSize->Slot))
        {
            TabSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
            TabSlot->SetPadding(FMargin(6.f, 0.f, 6.f, 0.f));
        }
    }
    NativeAboutTabButton = AddButton(TabBar, NSLOCTEXT("V3DUI", "TabAbout", "Info & Licenses"));
    if (USizeBox* TabSize = Cast<USizeBox>(NativeAboutTabButton->GetParent()))
    {
        if (UHorizontalBoxSlot* TabSlot = Cast<UHorizontalBoxSlot>(TabSize->Slot))
        {
            TabSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
            TabSlot->SetPadding(FMargin(6.f, 0.f, 0.f, 0.f));
        }
    }

    // Tab content container (Overlay hosting Rendering, Audio, and Controls scroll boxes)
    UOverlay* TabBody = WidgetTree->ConstructWidget<UOverlay>();
    Content->AddChildToVerticalBox(TabBody)->SetSize(FSlateChildSize(ESlateSizeRule::Fill));

    NativeControlRows.Reset();
    NativeSectionHeaders.Reset();

    auto ConfigureInteractiveScrollBox = [](UScrollBox* Box)
    {
        V3DHUDStyle::ConfigureScrollBox(Box, 3.0f);
    };

    NativeRenderingScroll = WidgetTree->ConstructWidget<UScrollBox>();
    ConfigureInteractiveScrollBox(NativeRenderingScroll);
    if (UOverlaySlot* RenderSlot = TabBody->AddChildToOverlay(NativeRenderingScroll))
    {
        RenderSlot->SetHorizontalAlignment(HAlign_Fill);
        RenderSlot->SetVerticalAlignment(VAlign_Fill);
    }
    UVerticalBox* RenderingList = WidgetTree->ConstructWidget<UVerticalBox>();
    NativeRenderingScroll->AddChild(RenderingList);

    NativeAudioScroll = WidgetTree->ConstructWidget<UScrollBox>();
    ConfigureInteractiveScrollBox(NativeAudioScroll);
    if (UOverlaySlot* AudioSlot = TabBody->AddChildToOverlay(NativeAudioScroll))
    {
        AudioSlot->SetHorizontalAlignment(HAlign_Fill);
        AudioSlot->SetVerticalAlignment(VAlign_Fill);
    }
    UVerticalBox* AudioList = WidgetTree->ConstructWidget<UVerticalBox>();
    NativeAudioScroll->AddChild(AudioList);

    NativeControlsScroll = WidgetTree->ConstructWidget<UScrollBox>();
    ConfigureInteractiveScrollBox(NativeControlsScroll);
    if (UOverlaySlot* ControlsSlot = TabBody->AddChildToOverlay(NativeControlsScroll))
    {
        ControlsSlot->SetHorizontalAlignment(HAlign_Fill);
        ControlsSlot->SetVerticalAlignment(VAlign_Fill);
    }
    UVerticalBox* ControlsList = WidgetTree->ConstructWidget<UVerticalBox>();
    NativeControlsScroll->AddChild(ControlsList);

    auto AppendSettingRow = [this](UVerticalBox* TargetList, ESettingsField Field)
    {
        const ESettingsControlType Type = GetSettingControlType(Field);
        UVerticalBox* Row = WidgetTree->ConstructWidget<UVerticalBox>();
        const bool bEnvField = IsEnvironmentField(Field);
        const bool bSubField = IsSubSettingField(Field);
        const FMargin RowPad = bEnvField
            ? (bSubField ? FMargin(68.f, 4.f, 8.f, 8.f) : FMargin(40.f, 4.f, 8.f, 8.f))
            : (bSubField ? FMargin(36.f, 4.f, 8.f, 8.f) : FMargin(8.f));
        TargetList->AddChildToVerticalBox(Row)->SetPadding(RowPad);
        UTextBlock* Label = WidgetTree->ConstructWidget<UTextBlock>();
        Label->SetText(GetSettingLabelText(Field));
        Label->SetAutoWrapText(true);
        UVerticalBox* Controls = WidgetTree->ConstructWidget<UVerticalBox>();
        if (Type == ESettingsControlType::Dropdown)
        {
            Row->AddChildToVerticalBox(Label)->SetPadding(FMargin(8.f));
            Row->AddChildToVerticalBox(Controls)->SetPadding(FMargin(8.f));
        }
        else
        {
            UHorizontalBox* Line = WidgetTree->ConstructWidget<UHorizontalBox>();
            Row->AddChildToVerticalBox(Line);
            UHorizontalBoxSlot* LabelSlot = Line->AddChildToHorizontalBox(Label);
            LabelSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
            LabelSlot->SetVerticalAlignment(VAlign_Center);
            LabelSlot->SetPadding(FMargin(8.f));
            UHorizontalBoxSlot* ControlSlot = Line->AddChildToHorizontalBox(Controls);
            ControlSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
            ControlSlot->SetVerticalAlignment(VAlign_Center);
            ControlSlot->SetPadding(FMargin(8.f));
        }
        UTextBlock* Value = WidgetTree->ConstructWidget<UTextBlock>();
        Value->SetText(GetPendingSettingValueText(Field));
        Value->SetJustification(ETextJustify::Center);
        UWidget* Control = nullptr;
        switch (Type)
        {
        case ESettingsControlType::Slider:
            {
                USlider* Slider = WidgetTree->ConstructWidget<USlider>();
                float Min = 0.f, Max = 1.f, Step = .01f;
                GetSettingSliderRange(Field, Min, Max, Step);
                Slider->SetMinValue(Min);
                Slider->SetMaxValue(Max);
                Slider->SetStepSize(Step);
                Slider->SetValue(GetPendingNumericSettingValue(Field));
                Controls->AddChildToVerticalBox(Slider);
                Control = Slider;
            }
            break;
        case ESettingsControlType::Dropdown:
            {
                UComboBoxString* Dropdown = WidgetTree->ConstructWidget<UComboBoxString>();
                Dropdown->OnGenerateWidgetEvent.BindDynamic(this, &USettingsMenuWidget::GenerateNativeOption);
                for (const FText& Option : GetSettingOptionTexts(Field)) Dropdown->AddOption(Option.ToString());
                Dropdown->SetSelectedOption(GetPendingSettingValueText(Field).ToString());
                Controls->AddChildToVerticalBox(Dropdown);
                Control = Dropdown;
            }
            break;
        case ESettingsControlType::Toggle:
            Control = AddButton(Controls, GetPendingSettingValueText(Field));
            break;
        }
        Controls->AddChildToVerticalBox(Value);
        if (Type != ESettingsControlType::Slider) Value->SetVisibility(ESlateVisibility::Collapsed);
        NativeControlFields.Add(Field);
        NativeControls.Add(Control);
        NativeControlRows.Add(Row);
        NativeValueLabels.Add(Value);
        NativeFieldLabels.Add(Label);
    };

    // Helper to build a drill-down section header row (< Back + Section Title)
    auto BuildSectionHeaderRow = [this](UVerticalBox* ParentBox, TObjectPtr<UButton>& OutBackBtn, TObjectPtr<UTextBlock>& OutTitle) -> UWidget*
    {
        UHorizontalBox* Row = WidgetTree->ConstructWidget<UHorizontalBox>();
        ParentBox->AddChildToVerticalBox(Row)->SetPadding(FMargin(12.f, 8.f, 12.f, 12.f));
        OutBackBtn = AddButton(Row, NSLOCTEXT("V3DUI", "SectionBack", "Back"));
        if (USizeBox* BtnSize = Cast<USizeBox>(OutBackBtn->GetParent()))
        {
            BtnSize->SetMinDesiredWidth(130.f);
            if (UHorizontalBoxSlot* BtnSlot = Cast<UHorizontalBoxSlot>(BtnSize->Slot))
            {
                BtnSlot->SetVerticalAlignment(VAlign_Center);
                BtnSlot->SetPadding(FMargin(0.f, 0.f, 16.f, 0.f));
            }
        }
        OutTitle = WidgetTree->ConstructWidget<UTextBlock>();
        OutTitle->SetAutoWrapText(true);
        if (UHorizontalBoxSlot* TitleSlot = Row->AddChildToHorizontalBox(OutTitle))
        {
            TitleSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
            TitleSlot->SetVerticalAlignment(VAlign_Center);
        }
        NativeSectionHeaders.Add(OutTitle);
        return Row;
    };

    // Rendering drill-down sections
    RenderingSectionTitles = {
        TEXT("Display & Performance"),
        TEXT("Lighting & Ray Tracing"),
        TEXT("Quality & Upscaling"),
        TEXT("Post-Processing"),
        TEXT("Environment & Weather")
    };
    NativeRenderingSectionMenu = WidgetTree->ConstructWidget<UVerticalBox>();
    RenderingList->AddChildToVerticalBox(NativeRenderingSectionMenu)->SetPadding(FMargin(16.f, 12.f));
    NativeRenderingSectionHeaderRow = BuildSectionHeaderRow(
        RenderingList, NativeRenderingSectionBackButton, NativeRenderingSectionTitle);
    for (int32 SecIdx = 0; SecIdx < RenderingSectionTitles.Num(); ++SecIdx)
    {
        UVerticalBox* SecContainer = WidgetTree->ConstructWidget<UVerticalBox>();
        RenderingList->AddChildToVerticalBox(SecContainer);
        NativeRenderingSectionContainers.Add(SecContainer);
    }

    auto GetRenderingSectionIndex = [](const ESettingsField Field) -> int32
    {
        if (IsEnvironmentField(Field)) return 4;
        switch (Field)
        {
        case ESettingsField::DarkMode:
        case ESettingsField::Fullscreen:
        case ESettingsField::FullscreenResolution:
        case ESettingsField::VSync:
        case ESettingsField::FrameRateLimit:
        case ESettingsField::CinematicMode:
        case ESettingsField::QualityProfile:
        case ESettingsField::SimulationDistanceMeters:
        case ESettingsField::GPUOcclusionCulling:
            return 0;
        case ESettingsField::RayTracing:
        case ESettingsField::AdaptiveRayTracingBudget:
        case ESettingsField::Shadows:
        case ESettingsField::ShadowQuality:
        case ESettingsField::ShadowDistanceMeters:
        case ESettingsField::ShadingQuality:
        case ESettingsField::GlobalIlluminationQuality:
        case ESettingsField::DynamicGlobalIlluminationMethod:
        case ESettingsField::ReflectionQuality:
        case ESettingsField::ReflectionMethod:
            return 1;
        case ESettingsField::PostProcessingQuality:
        case ESettingsField::BloomIntensity:
        case ESettingsField::BloomThreshold:
        case ESettingsField::AmbientOcclusionIntensity:
        case ESettingsField::Exposure:
        case ESettingsField::AutoExposureMinEV:
        case ESettingsField::AutoExposureMaxEV:
        case ESettingsField::AutoExposureSpeedUp:
        case ESettingsField::AutoExposureSpeedDown:
        case ESettingsField::AutoExposureBias:
        case ESettingsField::ColorSaturation:
        case ESettingsField::ColorContrast:
        case ESettingsField::ColorGamma:
        case ESettingsField::WhiteTemp:
        case ESettingsField::SharpenIntensity:
        case ESettingsField::MotionBlurAmount:
        case ESettingsField::LensFlareIntensity:
        case ESettingsField::VignetteIntensity:
        case ESettingsField::ChromaticAberrationIntensity:
        case ESettingsField::FilmGrainIntensity:
        case ESettingsField::DepthOfField:
            return 3;
        default:
            return 2;
        }
    };

    // Controls drill-down sections
    ControlsSectionTitles = {
        TEXT("Camera & Input"),
        TEXT("Key Mappings")
    };
    NativeControlsSectionMenu = WidgetTree->ConstructWidget<UVerticalBox>();
    ControlsList->AddChildToVerticalBox(NativeControlsSectionMenu)->SetPadding(FMargin(16.f, 12.f));
    NativeControlsSectionHeaderRow = BuildSectionHeaderRow(
        ControlsList, NativeControlsSectionBackButton, NativeControlsSectionTitle);
    for (int32 SecIdx = 0; SecIdx < ControlsSectionTitles.Num(); ++SecIdx)
    {
        UVerticalBox* SecContainer = WidgetTree->ConstructWidget<UVerticalBox>();
        ControlsList->AddChildToVerticalBox(SecContainer);
        NativeControlsSectionContainers.Add(SecContainer);
    }

    bool bAddedAudioHeader = false;
    for (ESettingsField Field : GetDefaultSettingsFields())
    {
        if (!bAddedAudioHeader && IsAudioField(Field))
        {
            bAddedAudioHeader = true;
            UTextBlock* AudioHeader = WidgetTree->ConstructWidget<UTextBlock>();
            AudioHeader->SetText(NSLOCTEXT("V3DUI", "AudioVolumeHeader", "Volume"));
            AudioList->AddChildToVerticalBox(AudioHeader)->SetPadding(FMargin(16.f, 16.f, 16.f, 8.f));
            NativeSectionHeaders.Add(AudioHeader);
        }
        if (IsAudioField(Field))
        {
            AppendSettingRow(AudioList, Field);
        }
        else if (IsControlsTabField(Field))
        {
            AppendSettingRow(NativeControlsSectionContainers[0], Field);
        }
        else
        {
            const int32 SecIdx = GetRenderingSectionIndex(Field);
            AppendSettingRow(NativeRenderingSectionContainers[SecIdx], Field);
        }
    }

    // Populate Rendering section menu buttons
    for (int32 SecIdx = 0; SecIdx < RenderingSectionTitles.Num(); ++SecIdx)
    {
        UButton* SecBtn = AddButton(NativeRenderingSectionMenu, FText::FromString(RenderingSectionTitles[SecIdx]));
        if (USizeBox* BtnSize = Cast<USizeBox>(SecBtn->GetParent()))
        {
            if (UVerticalBoxSlot* BtnSlot = Cast<UVerticalBoxSlot>(BtnSize->Slot))
            {
                BtnSlot->SetPadding(FMargin(0.f, 6.f));
            }
        }
        USettingsSectionButtonBinding* Binding = NewObject<USettingsSectionButtonBinding>(this);
        Binding->BindButton(this, ESettingsTab::Rendering, SecIdx, SecBtn);
        SectionButtonBindings.Add(Binding);
        NativeSectionMenuButtons.Add(SecBtn);
    }

    // Populate Controls section menu buttons
    for (int32 SecIdx = 0; SecIdx < ControlsSectionTitles.Num(); ++SecIdx)
    {
        UButton* SecBtn = AddButton(NativeControlsSectionMenu, FText::FromString(ControlsSectionTitles[SecIdx]));
        if (USizeBox* BtnSize = Cast<USizeBox>(SecBtn->GetParent()))
        {
            if (UVerticalBoxSlot* BtnSlot = Cast<UVerticalBoxSlot>(BtnSize->Slot))
            {
                BtnSlot->SetPadding(FMargin(0.f, 6.f));
            }
        }
        USettingsSectionButtonBinding* Binding = NewObject<USettingsSectionButtonBinding>(this);
        Binding->BindButton(this, ESettingsTab::Controls, SecIdx, SecBtn);
        SectionButtonBindings.Add(Binding);
        NativeSectionMenuButtons.Add(SecBtn);
    }

    // Key Mappings section inside ControlsSectionContainers[1]
    UVerticalBox* KeyMappingsBox = NativeControlsSectionContainers[1];
    UHorizontalBox* KeyHeaderRow = WidgetTree->ConstructWidget<UHorizontalBox>();
    KeyMappingsBox->AddChildToVerticalBox(KeyHeaderRow)->SetPadding(FMargin(16.f, 8.f, 16.f, 8.f));
    NativeKeyMappingsHeader = WidgetTree->ConstructWidget<UTextBlock>();
    NativeKeyMappingsHeader->SetText(NSLOCTEXT("V3DUI", "KeyMappingsHeader", "Key Mappings"));
    if (UHorizontalBoxSlot* HeaderSlot = KeyHeaderRow->AddChildToHorizontalBox(NativeKeyMappingsHeader))
    {
        HeaderSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
        HeaderSlot->SetVerticalAlignment(VAlign_Center);
    }
    NativeResetKeyMappingsButton = AddButton(KeyHeaderRow, NSLOCTEXT("V3DUI", "ResetKeyMappings", "Reset Defaults"));
    if (USizeBox* ResetSize = Cast<USizeBox>(NativeResetKeyMappingsButton->GetParent()))
    {
        ResetSize->SetMinDesiredWidth(220.f);
    }

    for (const FRebindableActionDef& Def : GetRebindableActionDefs())
    {
        UHorizontalBox* KeyRow = WidgetTree->ConstructWidget<UHorizontalBox>();
        KeyMappingsBox->AddChildToVerticalBox(KeyRow)->SetPadding(FMargin(16.f, 4.f));

        UTextBlock* ActionLabel = WidgetTree->ConstructWidget<UTextBlock>();
        ActionLabel->SetText(FText::FromString(Def.DisplayLabel));
        ActionLabel->SetAutoWrapText(true);
        if (UHorizontalBoxSlot* ActionSlot = KeyRow->AddChildToHorizontalBox(ActionLabel))
        {
            ActionSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
            ActionSlot->SetVerticalAlignment(VAlign_Center);
            ActionSlot->SetPadding(FMargin(8.f));
        }

        UButton* KeyButton = AddButton(KeyRow, GetKeyMappingButtonText(Def.ActionId));
        if (USizeBox* KeySize = Cast<USizeBox>(KeyButton->GetParent()))
        {
            KeySize->SetMinDesiredWidth(280.f);
            if (UHorizontalBoxSlot* ButtonSlot = Cast<UHorizontalBoxSlot>(KeySize->Slot))
            {
                ButtonSlot->SetVerticalAlignment(VAlign_Center);
                ButtonSlot->SetPadding(FMargin(8.f));
            }
        }

        NativeKeyActionIds.Add(FName(Def.ActionId));
        NativeKeyActionLabels.Add(ActionLabel);
        NativeKeyMappingButtons.Add(KeyButton);
    }

    // Info & Open-Source Licenses tab
    NativeAboutScroll = WidgetTree->ConstructWidget<UScrollBox>();
    ConfigureInteractiveScrollBox(NativeAboutScroll);
    if (UOverlaySlot* AboutSlot = TabBody->AddChildToOverlay(NativeAboutScroll))
    {
        AboutSlot->SetHorizontalAlignment(HAlign_Fill);
        AboutSlot->SetVerticalAlignment(VAlign_Fill);
    }
    UVerticalBox* AboutList = WidgetTree->ConstructWidget<UVerticalBox>();
    NativeAboutScroll->AddChild(AboutList);

    auto AppendAboutSection = [this, AboutList](const FString& Heading, const FString& Body)
    {
        UTextBlock* Head = WidgetTree->ConstructWidget<UTextBlock>();
        Head->SetText(FText::FromString(Heading));
        AboutList->AddChildToVerticalBox(Head)->SetPadding(FMargin(16.f, 18.f, 16.f, 6.f));
        NativeSectionHeaders.Add(Head);

        UTextBlock* BodyText = WidgetTree->ConstructWidget<UTextBlock>();
        BodyText->SetText(FText::FromString(Body));
        BodyText->SetAutoWrapText(true);
        AboutList->AddChildToVerticalBox(BodyText)->SetPadding(FMargin(16.f, 2.f, 16.f, 10.f));
        NativeAboutBodyTexts.Add(BodyText);
    };

    AppendAboutSection(
        TEXT("Program Information"),
        TEXT("V3DSimulator - Version 1.0.0\n")
        TEXT("V3D Binary & Project Format Specification: Version 1\n")
        TEXT("Engine: Unreal Engine 5.8\n")
        TEXT("Copyright (c) 2026 BxKangKi. Licensed under the MIT License."));

    AppendAboutSection(
        TEXT("Open Source Licenses"),
        TEXT("1. V3DSimulator & V3D Format (MIT License)\n")
        TEXT("   Copyright (c) 2026 BxKangKi. Permission is hereby granted, free of charge, to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software.\n\n")
        TEXT("2. Lua 5.4 (MIT License)\n")
        TEXT("   Copyright (c) 1994-2026 Lua.org, PUC-Rio. Used for project/world runtime scripting.\n\n")
        TEXT("3. cgltf (MIT License)\n")
        TEXT("   Copyright (c) 2018-2026 Johannes Kuhlmann. Used for glTF / GLB model import.\n\n")
        TEXT("4. Google Draco (Apache License 2.0)\n")
        TEXT("   Copyright (c) Google LLC. Used for 3D mesh geometry compression.\n\n")
        TEXT("5. stb_image / stb_truetype (MIT / Public Domain)\n")
        TEXT("   Copyright (c) Sean Barrett. Used for image & font decoding.\n\n")
        TEXT("6. zlib (zlib License)\n")
        TEXT("   Copyright (c) Jean-loup Gailly and Mark Adler. Used for compressed archive I/O.\n\n")
        TEXT("7. Unreal Engine (Epic Games EULA)\n")
        TEXT("   Unreal(R) is a trademark or registered trademark of Epic Games, Inc."));

    SelectSettingsTab(ActiveTab);
}

void USettingsMenuWidget::BindNativeWidgets()
{
    if (!IsUsingNativeLayout()) return;
    AssignedSettingsListBox.Reset();
    SetTitleText(NativeTitle);
    SetApplyButton(NativeApply);
    SetBackButton(NativeBack);
    SetConfirmButton(nullptr);
    SetCancelButton(nullptr);

    if (IsValid(NativeRenderingTabButton))
    {
        NativeRenderingTabButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::HandleRenderingTabClicked);
        NativeRenderingTabButton->OnClicked.AddDynamic(this, &USettingsMenuWidget::HandleRenderingTabClicked);
    }
    if (IsValid(NativeAudioTabButton))
    {
        NativeAudioTabButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::HandleAudioTabClicked);
        NativeAudioTabButton->OnClicked.AddDynamic(this, &USettingsMenuWidget::HandleAudioTabClicked);
    }
    if (IsValid(NativeControlsTabButton))
    {
        NativeControlsTabButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::HandleControlsTabClicked);
        NativeControlsTabButton->OnClicked.AddDynamic(this, &USettingsMenuWidget::HandleControlsTabClicked);
    }
    if (IsValid(NativeAboutTabButton))
    {
        NativeAboutTabButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::HandleAboutTabClicked);
        NativeAboutTabButton->OnClicked.AddDynamic(this, &USettingsMenuWidget::HandleAboutTabClicked);
    }
    if (IsValid(NativeRenderingSectionBackButton))
    {
        NativeRenderingSectionBackButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::HandleRenderingSectionBackClicked);
        NativeRenderingSectionBackButton->OnClicked.AddDynamic(this, &USettingsMenuWidget::HandleRenderingSectionBackClicked);
    }
    if (IsValid(NativeControlsSectionBackButton))
    {
        NativeControlsSectionBackButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::HandleControlsSectionBackClicked);
        NativeControlsSectionBackButton->OnClicked.AddDynamic(this, &USettingsMenuWidget::HandleControlsSectionBackClicked);
    }
    if (IsValid(NativeResetKeyMappingsButton))
    {
        NativeResetKeyMappingsButton->OnClicked.RemoveDynamic(this, &USettingsMenuWidget::ResetKeyMappingsFromUI);
        NativeResetKeyMappingsButton->OnClicked.AddDynamic(this, &USettingsMenuWidget::ResetKeyMappingsFromUI);
    }

    for (USettingsKeyMappingBinding* Binding : KeyMappingBindings)
    {
        if (IsValid(Binding)) Binding->Unbind();
    }
    KeyMappingBindings.Reset();
    for (int32 Index = 0; Index < NativeKeyMappingButtons.Num() && Index < NativeKeyActionIds.Num(); ++Index)
    {
        UButton* Button = NativeKeyMappingButtons[Index].Get();
        if (!IsValid(Button)) continue;
        USettingsKeyMappingBinding* Binding = NewObject<USettingsKeyMappingBinding>(this);
        if (IsValid(Binding))
        {
            Binding->BindButton(this, NativeKeyActionIds[Index], Button);
            KeyMappingBindings.Add(Binding);
        }
    }

    // Bind current native controls after Blueprint construction.
    // Replace only adapters that were replaced by that graph; retain live adapters on refresh.
    for (int32 Index = 0; Index < NativeControls.Num(); ++Index)
    {
        const ESettingsField Field = NativeControlFields[Index];
        RegisteredValueTextWidgets.FindOrAdd(Field) = NativeValueLabels[Index].Get();
        UWidget* Control = NativeControls[Index];
        bool bAlreadyBound = false;
        for (USettingsControlBinding* Binding : ControlBindings)
            if (IsValid(Binding) && Binding->GetField() == Field && Binding->GetControlObject() == Control)
                bAlreadyBound = true;
        if (bAlreadyBound) continue;
        if (USlider* Slider = Cast<USlider>(Control)) RegisterSettingSlider(Field, Slider);
        else if (UComboBoxString* Dropdown = Cast<UComboBoxString>(Control)) RegisterSettingDropdown(Field, Dropdown);
        else if (UButton* Button = Cast<UButton>(Control)) RegisterSettingToggleButton(Field, Button);
    }
    CollectAssignedWidgetReferences();
    SelectSettingsTab(ActiveTab);
    RefreshSettingsValues();
}

void USettingsMenuWidget::ApplyNativeStyle()
{
    Super::ApplyNativeStyle();
    if (!IsValid(FontObject))
    {
        FontObject = V3DHUDStyle::FindFontRuntime();
    }
    if (NativeTitle)
    {
        FSlateFontInfo Font = NativeTitle->GetFont();
        V3DHUDStyle::ApplyFont(Font, FontObject, TitleFontSize, FontOutlineSize);
        NativeTitle->SetFont(Font);
    }
    if (NativeBack)
    {
        if (UWidget* BackContent = IsValid(NativeBack) ? NativeBack->GetContent() : nullptr) if (UButtonSlot* BackContentSlot = Cast<UButtonSlot>(BackContent->Slot)) BackContentSlot->SetPadding(FMargin(12.f));
        if (UTextBlock* Label = Cast<UTextBlock>(NativeBack->GetContent()))
        {
            FSlateFontInfo Font = Label->GetFont();
            V3DHUDStyle::ApplyFont(Font, FontObject, FMath::RoundToInt(BodyFontSize * 4.f / 3.f), FontOutlineSize);
            Label->SetFont(Font);
        }
    }
    UpdateTabAppearance();
    const bool bDarkMode = V3DHUDStyle::IsDarkMode(this);
    const V3DHUDStyle::FAuthoringPalette Palette = V3DHUDStyle::GetAuthoringPalette(bDarkMode);
    if (IsValid(NativeKeyMappingsHeader))
    {
        FSlateFontInfo Font = NativeKeyMappingsHeader->GetFont();
        V3DHUDStyle::ApplyFont(Font, FontObject, FMath::RoundToInt(BodyFontSize * 4.f / 3.f), FontOutlineSize);
        NativeKeyMappingsHeader->SetFont(Font);
        NativeKeyMappingsHeader->SetColorAndOpacity(FSlateColor(TextColor));
    }
    for (UTextBlock* SectionHeader : NativeSectionHeaders)
    {
        if (!IsValid(SectionHeader)) continue;
        FSlateFontInfo Font = SectionHeader->GetFont();
        V3DHUDStyle::ApplyFont(Font, FontObject, FMath::RoundToInt(BodyFontSize * 4.f / 3.f), FontOutlineSize);
        SectionHeader->SetFont(Font);
        SectionHeader->SetColorAndOpacity(FSlateColor(TextColor));
    }
    for (UTextBlock* AboutBody : NativeAboutBodyTexts)
    {
        if (!IsValid(AboutBody)) continue;
        FSlateFontInfo Font = AboutBody->GetFont();
        V3DHUDStyle::ApplyFont(Font, FontObject, FMath::Max(12, FMath::RoundToInt(BodyFontSize * 0.9f)), FontOutlineSize);
        AboutBody->SetFont(Font);
        AboutBody->SetColorAndOpacity(FSlateColor(TextColor));
    }
    for (UButton* MenuBtn : NativeSectionMenuButtons)
    {
        if (!IsValid(MenuBtn)) continue;
        V3DHUDStyle::ApplyButton(*MenuBtn, Palette.Panel, HoveredButtonTint);
    }
    for (UTextBlock* ActionLabel : NativeKeyActionLabels)
    {
        if (!IsValid(ActionLabel)) continue;
        FSlateFontInfo Font = ActionLabel->GetFont();
        V3DHUDStyle::ApplyFont(Font, FontObject, BodyFontSize, FontOutlineSize);
        ActionLabel->SetFont(Font);
        ActionLabel->SetColorAndOpacity(FSlateColor(TextColor));
    }
    for (UButton* KeyButton : NativeKeyMappingButtons)
    {
        if (!IsValid(KeyButton)) continue;
        if (UTextBlock* Label = Cast<UTextBlock>(KeyButton->GetContent()))
        {
            FSlateFontInfo Font = Label->GetFont();
            V3DHUDStyle::ApplyFont(Font, FontObject, FMath::RoundToInt(BodyFontSize * 0.85f), FontOutlineSize);
            Label->SetFont(Font);
        }
    }
    for (int32 Index = 0; Index < NativeFieldLabels.Num(); ++Index)
    {
        UTextBlock* Label = NativeFieldLabels[Index];
        if (!IsValid(Label) || !NativeControlFields.IsValidIndex(Index)) continue;
        const ESettingsField Field = NativeControlFields[Index];
        const bool bToggle = GetSettingControlType(Field) == ESettingsControlType::Toggle;
        const bool bIsEnv = IsEnvironmentField(Field);
        const bool bIsSubOption = IsSubSettingField(Field);
        int32 LabelFontSize = bToggle ? FMath::RoundToInt(BodyFontSize * 4.f / 3.f) : BodyFontSize;
        if (bIsEnv)
        {
            // Environments header uses BodyFontSize * 4/3 (~32pt);
            // Level-1 Environment items step down to BodyFontSize (24pt),
            // and Level-2 sub-items (e.g. Rain Ripples) step down slightly further (~20pt).
            LabelFontSize = bIsSubOption
                ? FMath::Max(12, FMath::RoundToInt(BodyFontSize * 0.85f))
                : BodyFontSize;
        }
        else if (bIsSubOption)
        {
            LabelFontSize = FMath::Max(12, FMath::RoundToInt(BodyFontSize * 0.88f));
        }
        FSlateFontInfo Font = Label->GetFont();
        V3DHUDStyle::ApplyFont(Font, FontObject, LabelFontSize, FontOutlineSize);
        Label->SetFont(Font);
        Label->SetColorAndOpacity(FSlateColor(TextColor));
    }
    NativeOptionLabels.RemoveAll([](const TObjectPtr<UTextBlock>& Item) { return !IsValid(Item); });
    for (UTextBlock* Label : NativeOptionLabels)
    {
        if (!IsValid(Label)) continue;
        FSlateFontInfo Font = Label->GetFont();
        V3DHUDStyle::ApplyFont(Font, FontObject, BodyFontSize, FontOutlineSize);
        Label->SetFont(Font);
        Label->SetColorAndOpacity(FSlateColor(TextColor));
    }
    for (UTextBlock* Value : NativeValueLabels)
    {
        if (!IsValid(Value)) continue;
        FSlateFontInfo Font = Value->GetFont();
        V3DHUDStyle::ApplyFont(Font, FontObject, FMath::Max(8, BodyFontSize / 2), FontOutlineSize);
        Value->SetFont(Font);
        Value->SetColorAndOpacity(FSlateColor(TextColor));
    }
    for (UWidget* Control : NativeControls)
    {
        if (USlider* Slider = Cast<USlider>(Control))
        {
            FSliderStyle Style = Slider->GetWidgetStyle();
            Style.BarThickness = 24.f;
            Style.NormalThumbImage.ImageSize = FVector2f(16.f, 32.f);
            Style.HoveredThumbImage.ImageSize = FVector2f(16.f, 32.f);
            Style.NormalBarImage.TintColor = FSlateColor(Palette.Panel);
            Style.HoveredBarImage.TintColor = FSlateColor(Palette.Hover);
            V3DWidgetStyle::SetOwnedStyle(*Slider, Style);
            Slider->SetSliderHandleColor(Palette.Selection);
            Slider->SetSliderBarColor(FLinearColor::White);
        }
        else if (UComboBoxString* Dropdown = Cast<UComboBoxString>(Control))
        {
            V3DHUDStyle::ApplyComboBox(*Dropdown, Palette, bDarkMode);
        }
        else if (UButton* Button = Cast<UButton>(Control))
        {
            if (UTextBlock* Label = Cast<UTextBlock>(Button->GetContent()))
            {
                FSlateFontInfo Font = Label->GetFont();
                V3DHUDStyle::ApplyFont(Font, FontObject, FMath::RoundToInt(BodyFontSize * 2.f / 3.f), FontOutlineSize);
                Label->SetFont(Font);
            }
        }
    }
}


UWidget* USettingsMenuWidget::GenerateNativeOption(FString Option)
{
    if (!IsValid(FontObject)) FontObject = V3DHUDStyle::FindFontRuntime();
    UTextBlock* Text = WidgetTree ? WidgetTree->ConstructWidget<UTextBlock>() : NewObject<UTextBlock>(this);
    Text->SetText(FText::FromString(Option));
    FSlateFontInfo Font = Text->GetFont();
    V3DHUDStyle::ApplyFont(Font, FontObject, BodyFontSize, FontOutlineSize);
    Text->SetFont(Font);
    Text->SetColorAndOpacity(FSlateColor(TextColor));
    NativeOptionLabels.RemoveAll([](const TObjectPtr<UTextBlock>& Item) { return !IsValid(Item); });
    NativeOptionLabels.Add(Text);
    return Text;
}

void USettingsMenuWidget::ReleaseSlateResources(bool bReleaseChildren)
{
    Super::ReleaseSlateResources(bReleaseChildren);
    NativeOptionLabels.Reset();
}
