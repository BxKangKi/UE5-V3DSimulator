// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file SettingsFieldTypes.h
 * Shared reflected enums used by settings menus and generated settings-row widgets.
 */

#pragma once

#include "CoreMinimal.h"
#include "SettingsFieldTypes.generated.h"

UENUM(BlueprintType)
enum class ESettingsField : uint8
{
    BloomIntensity UMETA(DisplayName="Bloom Intensity"),
    BloomThreshold UMETA(DisplayName="Bloom Threshold"),
    AmbientOcclusionIntensity UMETA(DisplayName="Ambient Occlusion"),
    RayTracing UMETA(DisplayName="Ray Tracing"),
    HeightFog UMETA(DisplayName="Height Fog"),
    SkyboxCloud UMETA(DisplayName="Cloud"),
    Cloud UMETA(DisplayName="Volumetric Cloud"),
    ShadowQuality UMETA(DisplayName="Shadow Quality"),
    TextureQuality UMETA(DisplayName="Texture Quality"),
    MaxTextureResolution UMETA(DisplayName="Max Texture Resolution"),
    ViewDistanceQuality UMETA(DisplayName="View Distance Quality"),
    StreamingDistanceMultiplier UMETA(DisplayName="Streaming Distance Multiplier"),
    StreamingUnloadDistanceMultiplier UMETA(DisplayName="Streaming Unload Multiplier"),
    ObjectStreamingRadiusMeters UMETA(DisplayName="Object Streaming Radius"),
    StreamingSceneSpawnBudget UMETA(DisplayName="Scene Spawn Budget"),
    StreamingNodeBudgetPerFrame UMETA(DisplayName="Node Budget Per Frame"),
    AntiAliasingQuality UMETA(DisplayName="Anti Aliasing Quality"),
    PostProcessingQuality UMETA(DisplayName="Post Processing Quality"),
    EffectsQuality UMETA(DisplayName="Effects Quality"),
    FoliageQuality UMETA(DisplayName="Foliage Quality"),
    ShadingQuality UMETA(DisplayName="Shading Quality"),
    GlobalIlluminationQuality UMETA(DisplayName="GI Quality"),
    ReflectionQuality UMETA(DisplayName="Reflection Quality"),
    DynamicGlobalIlluminationMethod UMETA(DisplayName="GI Method"),
    ReflectionMethod UMETA(DisplayName="Reflection Method"),
    Exposure UMETA(DisplayName="Exposure"),
    // Append fields to preserve serialized Blueprint enum values.
    MaxRenderDistanceMeters UMETA(DisplayName="Max Render Distance"),
    QualityProfile UMETA(DisplayName="Quality Profile"),
    MouseSensitivity UMETA(DisplayName="Mouse Sensitivity"),
    ShadowDistanceMeters UMETA(DisplayName="Shadow Distance"),
    AutoExposureMinEV UMETA(DisplayName="Auto Exposure Min EV"),
    AutoExposureMaxEV UMETA(DisplayName="Auto Exposure Max EV"),
    DarkMode UMETA(DisplayName="Dark Mode"),
    VSync UMETA(DisplayName="V-Sync"),
    FrameRateLimit UMETA(DisplayName="Max Frame Rate"),
    Shadows UMETA(DisplayName="Shadows"),
    TouchInterface UMETA(DisplayName="Touch Interface"),
    TouchButtonScale UMETA(DisplayName="Touch Button Size"),
    AutoCameraFollow UMETA(DisplayName="Auto Follow Camera"),
    InvertLookX UMETA(DisplayName="Invert Look X"),
    InvertLookY UMETA(DisplayName="Invert Look Y"),
    CinematicMode UMETA(DisplayName="Cinematic Mode"),
    SimulationDistanceMeters UMETA(DisplayName="Simulation Distance"),
    WeatherRipples UMETA(DisplayName="Rain Ripples"),
    UnderwaterShafts UMETA(DisplayName="Underwater Shafts"),
    WeatherSurfaceEffect UMETA(DisplayName="Weather Surface Effect"),
    AntiAliasingMethod UMETA(DisplayName="Anti-Aliasing Method"),
    TAAUpscaling UMETA(DisplayName="TAA Upscaling"),
    RenderScale UMETA(DisplayName="Render Scale"),
    DynamicResolution UMETA(DisplayName="Dynamic Resolution"),
    DynamicResolutionUpscaler UMETA(DisplayName="Dynamic Res Upscaler"),
    DLSSQualityMode UMETA(DisplayName="DLSS Quality"),
    DynamicResolutionMinScale UMETA(DisplayName="Dynamic Res Min Scale"),
    DynamicResolutionMaxScale UMETA(DisplayName="Dynamic Res Max Scale"),
    DynamicResolutionTargetFPS UMETA(DisplayName="Dynamic Res Target FPS"),
    Fullscreen UMETA(DisplayName="Fullscreen"),
    FullscreenResolution UMETA(DisplayName="Fullscreen Resolution"),
    MotionBlurAmount UMETA(DisplayName="Motion Blur"),
    LensFlareIntensity UMETA(DisplayName="Lens Flare"),
    VignetteIntensity UMETA(DisplayName="Vignette"),
    ChromaticAberrationIntensity UMETA(DisplayName="Chromatic Aberration"),
    FilmGrainIntensity UMETA(DisplayName="Film Grain"),
    DepthOfField UMETA(DisplayName="Depth of Field"),
    GPUOcclusionCulling UMETA(DisplayName="GPU Occlusion Culling"),
    MasterVolume UMETA(DisplayName="Master Volume"),
    EnvironmentVolume UMETA(DisplayName="Environment Volume"),
    SfxVolume UMETA(DisplayName="SFX Volume"),
    WaterVolume UMETA(DisplayName="Water Volume"),
    VehicleVolume UMETA(DisplayName="Vehicle Volume"),
    ScriptVolume UMETA(DisplayName="Script & UI Volume"),
    AdaptiveRayTracingBudget UMETA(DisplayName="Adaptive RT Budget"),
    AutoExposureSpeedUp UMETA(DisplayName="Auto Exposure Speed Up"),
    AutoExposureSpeedDown UMETA(DisplayName="Auto Exposure Speed Down"),
    AutoExposureBias UMETA(DisplayName="Exposure Compensation"),
    ColorSaturation UMETA(DisplayName="Color Saturation"),
    ColorContrast UMETA(DisplayName="Color Contrast"),
    ColorGamma UMETA(DisplayName="Color Gamma"),
    WhiteTemp UMETA(DisplayName="Color Temperature"),
    SharpenIntensity UMETA(DisplayName="Sharpen")
};

UENUM(BlueprintType)
enum class ESettingsControlType : uint8
{
    Slider UMETA(DisplayName="Slider"),
    Dropdown UMETA(DisplayName="Dropdown"),
    Toggle UMETA(DisplayName="Toggle Button")
};
