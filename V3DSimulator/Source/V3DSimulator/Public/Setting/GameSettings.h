// Copyright © 2025 BxKangKi. Licensed under the MIT License.
// Copyright © 2025 Epic Games, Inc. All rights reserved.

/**
 * @file GameSettings.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Interface/JsonData.h"
#include "Engine/EngineTypes.h"
#include "InputCoreTypes.h"
#include "GameSettings.generated.h"

class UPostProcessComponent;
class UActorComponent;

UENUM(BlueprintType)
enum class EQualitySettings : uint8 {
    Low UMETA(DisplayName = "Low"),
    Medium UMETA(DisplayName = "Medium"),
    High UMETA(DisplayName = "High"),
    Epic UMETA(DisplayName = "Epic")
};

UENUM(BlueprintType)
enum class EAudioVolumeCategory : uint8
{
    Master      UMETA(DisplayName="Master"),
    Environment UMETA(DisplayName="Environment"),
    Sfx         UMETA(DisplayName="SFX"),
    Water       UMETA(DisplayName="Water"),
    Vehicle     UMETA(DisplayName="Vehicle"),
    Script      UMETA(DisplayName="Script & UI")
};

UCLASS(BlueprintType)
class V3DSIMULATOR_API UGameSettings : public UObject, public IJsonData
{
    GENERATED_BODY()

public:
    virtual TSharedRef<FJsonObject> Serialization() override;
    virtual bool Deserialization(TSharedPtr<FJsonObject> Json) override;

    /** Camera input multiplier. 1.0 preserves the controller's configured look speed. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Input", meta=(ClampMin="0.05", ClampMax="5.0", UIMin="0.05", UIMax="5.0"))
    float MouseSensitivity = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Input")
    bool bInvertLookX = false;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Input")
    bool bInvertLookY = false;

    /** Also validates values assigned by Blueprint or hand-edited settings.json files. */
    UFUNCTION(BlueprintPure, Category="Settings|Input")
    float GetClampedMouseSensitivity() const;

    /** Persistent keybinding overrides: logical action ID (e.g. "Jump", "Chat") -> FKey name. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Input")
    TMap<FName, FName> KeyMappings;

    /** Persists Project Editor dark mode preference across sessions. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Editor")
    bool bEditorDarkMode = false;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Graphics")
    bool bFullscreen = false;

    /** Fullscreen resolution width (0 = Auto / native desktop resolution, Minecraft-style). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Graphics", meta=(ClampMin="0", ClampMax="7680"))
    int32 FullscreenResolutionWidth = 0;

    /** Fullscreen resolution height (0 = Auto / native desktop resolution, Minecraft-style). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Graphics", meta=(ClampMin="0", ClampMax="4320"))
    int32 FullscreenResolutionHeight = 0;

    /** Last remembered windowed-mode client width (0 = default engine size). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Graphics", meta=(ClampMin="0", ClampMax="7680"))
    int32 WindowedResolutionWidth = 0;

    /** Last remembered windowed-mode client height (0 = default engine size). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Graphics", meta=(ClampMin="0", ClampMax="4320"))
    int32 WindowedResolutionHeight = 0;

    /** Returns available display resolutions sorted high-to-low (excluding 0x0 Auto). */
    static void GetAvailableFullscreenResolutions(TArray<FIntPoint>& OutResolutions);

    /** Syncs bFullscreen with the live OS window mode (e.g. after macOS green-button fullscreen). */
    bool SyncFullscreenFlagFromLiveWindow();

    /** Captures the live OS window client size when currently in Windowed mode. */
    bool CaptureLiveWindowedSize();

    /** Applies the saved Fullscreen/Windowed mode and remembered resolution. */
    void ApplyDisplayModeSettings(bool bForceApply = false);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Graphics")
    bool bVSyncEnabled = false;

    /** 0 = Unlimited, otherwise target FPS cap (30, 60, 90, 120, 144, 165, 240). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Graphics")
    int32 FrameRateLimit = 0;

    UFUNCTION(BlueprintPure, Category="Settings|Input")
    FKey GetKeyMappingOverride(FName ActionId) const;

    UFUNCTION(BlueprintCallable, Category="Settings|Input")
    void SetKeyMappingOverride(FName ActionId, FKey NewKey);

    UFUNCTION(BlueprintCallable, Category="Settings|Input")
    void ResetKeyMappingsToDefaults();

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess")
    float BloomIntensity = 0.675f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess")
    float BloomThreshold = -1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess")
    float AmbientOcclusionIntensity = 0.5f;

    /** -11 = Basic Auto Exposure. -10..20 = fixed manual EV100. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess", meta=(ClampMin="-11.0", ClampMax="20.0"))
    float Exposure = -11.0f;

    /** Minimum EV100 limit when Auto Exposure is enabled. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess", meta=(ClampMin="-10.0", ClampMax="10.0"))
    float AutoExposureMinEV = -5.0f;

    /** Maximum EV100 limit when Auto Exposure is enabled. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess", meta=(ClampMin="-10.0", ClampMax="20.0"))
    float AutoExposureMaxEV = 13.0f;

    /** Speed at which eye adaptation adjusts from dark to bright scenes (EV/sec). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess", meta=(ClampMin="0.1", ClampMax="20.0"))
    float AutoExposureSpeedUp = 3.0f;

    /** Speed at which eye adaptation adjusts from bright to dark scenes (EV/sec). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess", meta=(ClampMin="0.1", ClampMax="20.0"))
    float AutoExposureSpeedDown = 1.5f;

    /** Exposure compensation bias in EV stops (-4.0 to +4.0). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess", meta=(ClampMin="-4.0", ClampMax="4.0"))
    float AutoExposureBias = 0.5f;

    /** Color grading saturation multiplier (0.0 = Grayscale, 1.0 = Default, 2.0 = Vivid). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess", meta=(ClampMin="0.0", ClampMax="2.0"))
    float ColorSaturation = 1.0f;

    /** Color grading contrast multiplier (0.5 to 2.0, 1.0 = Default). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess", meta=(ClampMin="0.5", ClampMax="2.0"))
    float ColorContrast = 1.0f;

    /** Color grading gamma multiplier (0.5 to 2.0, 1.0 = Default). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess", meta=(ClampMin="0.5", ClampMax="2.0"))
    float ColorGamma = 1.0f;

    /** White balance color temperature in Kelvin (3000K warm to 10000K cool, 6500K neutral). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess", meta=(ClampMin="3000.0", ClampMax="10000.0"))
    float WhiteTemp = 6500.0f;

    /** Tonemapper sharpen intensity (r.Tonemapper.Sharpen, 0.0 = Off, up to 2.0). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess", meta=(ClampMin="0.0", ClampMax="2.0"))
    float SharpenIntensity = 0.0f;

    /** Motion Blur strength (0.0 = Off, 0.5 = Default, 1.0 = Full). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess", meta=(ClampMin="0.0", ClampMax="1.0"))
    float MotionBlurAmount = 0.5f;

    /** Lens Flare intensity (0.0 = Off, up to 2.0). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess", meta=(ClampMin="0.0", ClampMax="2.0"))
    float LensFlareIntensity = 0.0f;

    /** Vignette intensity (0.0 = Off, 0.4 = Default, 1.0 = Full). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess", meta=(ClampMin="0.0", ClampMax="1.0"))
    float VignetteIntensity = 0.4f;

    /** Chromatic Aberration / Scene Fringe intensity (0.0 = Off, up to 5.0). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess", meta=(ClampMin="0.0", ClampMax="5.0"))
    float ChromaticAberrationIntensity = 0.0f;

    /** Film Grain intensity (0.0 = Off, up to 1.0). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess", meta=(ClampMin="0.0", ClampMax="1.0"))
    float FilmGrainIntensity = 0.0f;

    /** Enables Depth of Field post-processing (r.DepthOfFieldQuality). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|PostProcess")
    bool bDepthOfField = true;

    /** Enables GPU-based occlusion culling (HZB + hardware occlusion queries). Disable on open/GPU-bound scenes or if camera turns hitch. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Rendering")
    bool bGPUOcclusionCulling = true;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Rendering")
    // Requests hardware Lumen and RT shadows; unsupported renderers use raster shadows.
    bool bRayTracing = true;

    /** Dynamically adjusts RT geometry memory budget and culling/Lumen parameters to prevent RT budget warnings and spikes. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Quality")
    bool bAdaptiveRayTracingBudget = true;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|World")
    bool bHeightFog = true;

    /** Quality-independent Skybox Cloud toggle (not modified by Quality presets). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|World")
    bool bSkyboxCloud = true;

    /** Volumetric Cloud toggle (controlled by Quality presets and user settings). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|World")
    bool bCloud = true;

    /** Randomized cloud intensity range [Min, Max] applied to clear/dynamic cloud variation. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|World", meta=(ClampMin="0.0", ClampMax="1.0"))
    float CloudIntensityMin = 0.12f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|World", meta=(ClampMin="0.0", ClampMax="1.0"))
    float CloudIntensityMax = 0.60f;

    /** Master toggle for weather surface effects (wetness, snow accumulation, ripples). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|World")
    bool bWeatherSurfaceEffect = true;

    /** Enables raindrop ripple effects when Weather Surface Effect is active (persisted independently in settings.json). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|World")
    bool bWeatherRipples = true;

    /** Enables volumetric underwater sunlight shafts (also broadcast to MPC_ShaderLibrary). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|World")
    bool bUnderwaterShafts = true;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Quality")
    bool bEnableShadows = true;

    /** Enables the on-screen touch interface overlay (analog stick + action buttons). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Input")
    bool bEnableTouchInterface = false;

    /** Scales the on-screen touch analog stick and action buttons (0.50x to 2.00x). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Input", meta=(ClampMin="0.5", ClampMax="2.0"))
    float TouchButtonScale = 1.0f;

    UFUNCTION(BlueprintPure, Category="Settings|Input")
    float GetClampedTouchButtonScale() const { return FMath::IsFinite(TouchButtonScale) ? FMath::Clamp(TouchButtonScale, 0.5f, 2.0f) : 1.0f; }

    /** Disables manual camera look input and automatically rotates the camera toward player facing. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Input")
    bool bAutoFollowPlayerFacingCamera = false;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Quality", meta=(ClampMin="0", ClampMax="3"))
    int32 ShadowQuality = 2;

    /** Shadow coverage from the camera; bounded by MaxRenderDistanceMeters. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Rendering", meta=(ClampMin="256", ClampMax="8192", UIMin="256", UIMax="8192", Delta="256", Units="m"))
    int32 ShadowDistanceMeters = 2048;

    UFUNCTION(BlueprintPure, Category="Settings|Rendering")
    int32 GetClampedShadowDistanceMeters() const;

    UFUNCTION(BlueprintPure, Category="Settings|Rendering")
    float GetEffectiveShadowDistanceCentimeters() const;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Quality", meta=(ClampMin="0", ClampMax="3"))
    int32 TextureQuality = 2;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Rendering", meta=(ClampMin="64", ClampMax="8192"))
    int32 MaxTextureResolution = 768;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Quality", meta=(ClampMin="0", ClampMax="3"))
    int32 ViewDistanceQuality = 2;

    /** Absolute camera range in metres, independent of quality; snapped to 1024 m steps. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Rendering", meta=(ClampMin="1024", ClampMax="32768", UIMin="1024", UIMax="32768", Delta="1024", Units="m"))
    int32 MaxRenderDistanceMeters = 8192;

    UFUNCTION(BlueprintPure, Category="Settings|Rendering")
    int32 GetClampedMaxRenderDistanceMeters() const;

    /** Unreal world units (centimetres), also written to ShaderLibraryMPC.MaxRenderDistance. */
    UFUNCTION(BlueprintPure, Category="Settings|Rendering")
    float GetMaxRenderDistanceCentimeters() const;


    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Quality", meta=(ClampMin="0", ClampMax="3"))
    int32 AntiAliasingQuality = 2;

    /** 0=None, 1=FXAA, 2=TAA, 3=MSAA, 4=TSR (maps to r.AntiAliasingMethod). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Rendering", meta=(ClampMin="0", ClampMax="4"))
    int32 AntiAliasingMethod = 4;

    /** Enables Temporal AA Upscaling (r.TemporalAA.Upsampling). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Rendering")
    bool bTAAUpscaling = true;

    /** Fixed render scale percentage (50..200%, default 100%, maps to r.ScreenPercentage). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Rendering", meta=(ClampMin="50", ClampMax="200"))
    int32 RenderScale = 100;

    /** Enables Unity HDRP-style Dynamic Resolution scaling (DLSS when supported, TSR/TAAU/Spatial fallback otherwise). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Rendering")
    bool bDynamicResolution = false;

    /** 0=Auto (DLSS->TSR), 1=DLSS (falls back to TSR on unsupported GPUs), 2=TSR, 3=TAAU, 4=Spatial. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Rendering", meta=(ClampMin="0", ClampMax="4"))
    int32 DynamicResolutionUpscaler = 0;

    /** DLSS quality preset when DLSS is active: 0=Auto, 1=UltraPerformance, 2=Performance, 3=Balanced, 4=Quality, 5=DLAA. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Rendering", meta=(ClampMin="0", ClampMax="5"))
    int32 DLSSQualityMode = 0;

    /** Dynamic resolution minimum screen percentage (20..100%). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Rendering", meta=(ClampMin="20", ClampMax="100"))
    int32 DynamicResolutionMinScale = 65;

    /** Dynamic resolution maximum screen percentage (20..100%). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Rendering", meta=(ClampMin="20", ClampMax="100"))
    int32 DynamicResolutionMaxScale = 100;

    /** Target frame rate budget for Dynamic Resolution (30, 60, 90, 120, 144). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Rendering", meta=(ClampMin="30", ClampMax="240"))
    int32 DynamicResolutionTargetFPS = 60;

    UFUNCTION(BlueprintPure, Category="Settings|Rendering")
    static bool IsDLSSSupported();

    UFUNCTION(BlueprintPure, Category="Settings|Rendering")
    static bool IsDynamicResolutionSupported();

    /** Cinematic Mode: locks all quality to Cinematic (4), renders real dynamic lights without decals, and forces LOD 0. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Quality")
    bool bCinematicMode = false;

    /** Dynamic actor spawn & simulation radius around each player (meters). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Streaming", meta=(ClampMin="50", ClampMax="1000"))
    float SimulationDistanceMeters = 150.0f;

    UFUNCTION(BlueprintPure, Category="Settings|Streaming")
    float GetClampedSimulationDistanceMeters() const;

    /** Clears the crash-recovery sentinel on normal application shutdown so Cinematic Mode persists across clean exits. */
    static void ClearCinematicCrashGuard();

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Quality", meta=(ClampMin="0", ClampMax="3"))
    int32 PostProcessingQuality = 2;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Quality", meta=(ClampMin="0", ClampMax="3"))
    int32 EffectsQuality = 2;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Quality", meta=(ClampMin="0", ClampMax="3"))
    int32 FoliageQuality = 2;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Quality", meta=(ClampMin="0", ClampMax="3"))
    int32 ShadingQuality = 2;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Quality", meta=(ClampMin="0", ClampMax="3"))
    int32 GlobalIlluminationQuality = 2;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Quality", meta=(ClampMin="0", ClampMax="3"))
    int32 ReflectionQuality = 2;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Rendering", meta=(ClampMin="0", ClampMax="3"))
    int32 DynamicGlobalIlluminationMethod = 1;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Rendering", meta=(ClampMin="0", ClampMax="2"))
    int32 ReflectionMethod = 1;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Audio", meta=(ClampMin="0.0", ClampMax="1.0"))
    float MasterVolume = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Audio", meta=(ClampMin="0.0", ClampMax="1.0"))
    float EnvironmentVolume = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Audio", meta=(ClampMin="0.0", ClampMax="1.0"))
    float SfxVolume = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Audio", meta=(ClampMin="0.0", ClampMax="1.0"))
    float WaterVolume = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Audio", meta=(ClampMin="0.0", ClampMax="1.0"))
    float VehicleVolume = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="SettingData|Audio", meta=(ClampMin="0.0", ClampMax="1.0"))
    float ScriptVolume = 1.0f;

    /** Sets all quality fields and the texture/distance budget. UpdateSettings applies and saves them. */
    UFUNCTION(BlueprintCallable, Category="Settings|Quality")
    void ApplyQualityProfile(EQualitySettings Profile);

    /** Returns 0..3 for a matching preset, or INDEX_NONE for customized settings. */
    UFUNCTION(BlueprintPure, Category="Settings|Quality")
    int32 GetQualityProfileIndex() const;

    static UGameSettings* CreateSettingsData(UObject* Owner = nullptr);
    static int32 GetDefaultMaxTextureResolution() { return 768; }
    int32 GetClampedMaxTextureResolution() const;

    /** Quality scale shared by engine view distance and custom archive streaming. */
    UFUNCTION(BlueprintPure, Category="Settings|Streaming")
    float GetViewDistanceScale() const;

    UFUNCTION(BlueprintPure, Category="Settings|Streaming")
    float GetEffectiveStreamingDistanceMultiplier() const;

    UFUNCTION(BlueprintPure, Category="Settings|Streaming")
    float GetEffectiveObjectStreamingRadiusMeters() const;

    UFUNCTION(BlueprintPure, Category="Settings|Streaming")
    float GetStreamingUnloadDistanceMultiplier() const;

    UFUNCTION(BlueprintPure, Category="Settings|Streaming")
    int32 GetStreamingSceneSpawnBudget() const;

    UFUNCTION(BlueprintPure, Category="Settings|Streaming")
    int32 GetStreamingNodeBudgetPerFrame() const;

    /** Internal automatic profile values derived only from ViewDistanceQuality. */
    float GetStreamingUpdateIntervalSeconds() const;
    float GetStreamingFrameTimeBudgetMs() const;
    int32 GetStreamingMeshGroupConcurrency() const;

    static int32 ResolveMaxTextureResolution(const UObject* WorldContextObject);

    UFUNCTION(BlueprintPure, Category="Settings|Audio")
    float GetCategoryVolume(EAudioVolumeCategory Category) const;

    UFUNCTION(BlueprintPure, Category="Settings|Audio")
    float GetEffectiveVolume(EAudioVolumeCategory Category) const;

    static float ResolveEffectiveVolume(const UObject* WorldContextObject, EAudioVolumeCategory Category);
    UFUNCTION()
    void LoadSettingsData();
    UFUNCTION()
    void SaveSettingsData();
    UFUNCTION()
    void UpdateSettings(UPostProcessComponent *PostProcess);

private:
    FString LastRequestedSaveSnapshot;
    uint64 SaveRequestRevision = 0;
    TMap<FName, FName> LastAppliedKeyMappings;
    bool bHasAppliedKeyMappings = false;
    static FString MakeSaveSnapshot(const TSharedRef<FJsonObject>& Json);
    EDynamicGlobalIlluminationMethod::Type GetDynamicGlobalIlluminationMethod(const int &Value);
    EReflectionMethod::Type GetReflectionMethod(const int &Value);
};
