// Copyright © 2025 BxKangKi. Licensed under the MIT License.
// Copyright © 2025 Epic Games, Inc. All rights reserved.

/**
 * @file GameSettings.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Setting/GameSettings.h"
#include "RHI.h"
#include "Setting/ShadowDistancePolicy.h"
#include "Character/MouseLookPolicy.h"
#include "Character/PlayerCharacterController.h"
#include "EngineUtils.h"
#include "System/SafeFileIO.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "System/V3DStreamingPolicy.h"
#include "System/SimulatorPaths.h"
#include "System/JsonMetadata.h"
#include "System/GameManagerSubSystem.h"
#include "System/GameSystemViewportClient.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWindow.h"
#include "System/MacroLibrary.h"
#include "Components/PostProcessComponent.h"
#include "GameFramework/GameUserSettings.h"
#include "Components/ActorComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "UnrealClient.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Engine/Scene.h"
#include "HAL/IConsoleManager.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"
#include "RHIGlobals.h"
#include "RenderUtils.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/Class.h"

namespace
{
    FSafeJsonLoadResult LoadSettingsFile()
    {
        FSafeJsonLimits Limits;
        Limits.bAllowBackupRecovery = true;
        return FSafeFileIO::LoadJsonBlocking(V3DSimulatorPaths::SettingsPath(), Limits);
    }

    int32 ClampTextureResolution(int32 Resolution)
    {
#if PLATFORM_ANDROID || PLATFORM_IOS
        return FMath::Clamp(Resolution, 64, 1024);
#else
        return FMath::Clamp(Resolution, 64, 8192);
#endif
    }

    // Caches IConsoleVariable lookups (including misses) on the game thread so unavailable
    // platform/plugin CVars never trigger repeated FindConsoleObject() performance warnings.
    IConsoleVariable* FindCachedCVar(const TCHAR* Name)
    {
        static TMap<FName, IConsoleVariable*> CVarCache;
        const FName Key(Name);
        if (IConsoleVariable** Found = CVarCache.Find(Key))
        {
            return *Found;
        }
        IConsoleVariable* Resolved = IConsoleManager::Get().FindConsoleVariable(Name);
        CVarCache.Add(Key, Resolved);
        return Resolved;
    }
}

TSharedRef<FJsonObject> UGameSettings::Serialization()
{
    TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
    Json->SetNumberField(V3DSimulatorJsonMetadata::Version, V3DSimulatorJsonMetadata::SchemaVersion);
    Json->SetNumberField(TEXT("MouseSensitivity"), GetClampedMouseSensitivity());
    Json->SetBoolField(TEXT("bInvertLookX"), bInvertLookX);
    Json->SetBoolField(TEXT("bInvertLookY"), bInvertLookY);
    Json->SetNumberField(TEXT("BloomIntensity"), BloomIntensity);
    Json->SetNumberField(TEXT("BloomThreshold"), BloomThreshold);
    Json->SetNumberField(TEXT("AmbientOcclusionIntensity"), AmbientOcclusionIntensity);
    Json->SetNumberField(TEXT("Exposure"), Exposure);
    Json->SetNumberField(TEXT("AutoExposureMinEV"), AutoExposureMinEV);
    Json->SetNumberField(TEXT("AutoExposureMaxEV"), AutoExposureMaxEV);
    Json->SetNumberField(TEXT("AutoExposureSpeedUp"), FMath::Clamp(FMath::IsFinite(AutoExposureSpeedUp) ? AutoExposureSpeedUp : 3.0f, 0.1f, 20.0f));
    Json->SetNumberField(TEXT("AutoExposureSpeedDown"), FMath::Clamp(FMath::IsFinite(AutoExposureSpeedDown) ? AutoExposureSpeedDown : 1.5f, 0.1f, 20.0f));
    Json->SetNumberField(TEXT("AutoExposureBias"), FMath::Clamp(FMath::IsFinite(AutoExposureBias) ? AutoExposureBias : 0.5f, -4.0f, 4.0f));
    Json->SetNumberField(TEXT("ColorSaturation"), FMath::Clamp(FMath::IsFinite(ColorSaturation) ? ColorSaturation : 1.0f, 0.0f, 2.0f));
    Json->SetNumberField(TEXT("ColorContrast"), FMath::Clamp(FMath::IsFinite(ColorContrast) ? ColorContrast : 1.0f, 0.5f, 2.0f));
    Json->SetNumberField(TEXT("ColorGamma"), FMath::Clamp(FMath::IsFinite(ColorGamma) ? ColorGamma : 1.0f, 0.5f, 2.0f));
    Json->SetNumberField(TEXT("WhiteTemp"), FMath::Clamp(FMath::IsFinite(WhiteTemp) ? WhiteTemp : 6500.0f, 3000.0f, 10000.0f));
    Json->SetNumberField(TEXT("SharpenIntensity"), FMath::Clamp(FMath::IsFinite(SharpenIntensity) ? SharpenIntensity : 0.0f, 0.0f, 2.0f));
    Json->SetNumberField(TEXT("MotionBlurAmount"), FMath::Clamp(FMath::IsFinite(MotionBlurAmount) ? MotionBlurAmount : 0.5f, 0.0f, 1.0f));
    Json->SetNumberField(TEXT("LensFlareIntensity"), FMath::Clamp(FMath::IsFinite(LensFlareIntensity) ? LensFlareIntensity : 0.0f, 0.0f, 2.0f));
    Json->SetNumberField(TEXT("VignetteIntensity"), FMath::Clamp(FMath::IsFinite(VignetteIntensity) ? VignetteIntensity : 0.4f, 0.0f, 1.0f));
    Json->SetNumberField(TEXT("ChromaticAberrationIntensity"), FMath::Clamp(FMath::IsFinite(ChromaticAberrationIntensity) ? ChromaticAberrationIntensity : 0.0f, 0.0f, 5.0f));
    Json->SetNumberField(TEXT("FilmGrainIntensity"), FMath::Clamp(FMath::IsFinite(FilmGrainIntensity) ? FilmGrainIntensity : 0.0f, 0.0f, 1.0f));
    Json->SetBoolField(TEXT("bDepthOfField"), bDepthOfField);
    Json->SetBoolField(TEXT("bGPUOcclusionCulling"), bGPUOcclusionCulling);
    Json->SetNumberField(TEXT("ShadowQuality"), ShadowQuality);
    Json->SetNumberField(TEXT("ShadowDistanceMeters"), GetClampedShadowDistanceMeters());
    Json->SetNumberField(TEXT("TextureQuality"), TextureQuality);
    Json->SetNumberField(TEXT("MaxTextureResolution"), GetClampedMaxTextureResolution());
    Json->SetNumberField(TEXT("ViewDistanceQuality"), ViewDistanceQuality);
    Json->SetNumberField(TEXT("MaxRenderDistanceMeters"), GetClampedMaxRenderDistanceMeters());
    Json->SetNumberField(TEXT("AntiAliasingQuality"), AntiAliasingQuality);
    Json->SetNumberField(TEXT("AntiAliasingMethod"), FMath::Clamp(AntiAliasingMethod, 0, 4));
    Json->SetBoolField(TEXT("bTAAUpscaling"), bTAAUpscaling);
    Json->SetNumberField(TEXT("RenderScale"), FMath::Clamp(RenderScale, 50, 200));
    Json->SetBoolField(TEXT("bDynamicResolution"), bDynamicResolution);
    Json->SetNumberField(TEXT("DynamicResolutionUpscaler"), FMath::Clamp(DynamicResolutionUpscaler, 0, 4));
    Json->SetNumberField(TEXT("DLSSQualityMode"), FMath::Clamp(DLSSQualityMode, 0, 5));
    Json->SetNumberField(TEXT("DynamicResolutionMinScale"), FMath::Clamp(DynamicResolutionMinScale, 20, 100));
    Json->SetNumberField(TEXT("DynamicResolutionMaxScale"), FMath::Clamp(DynamicResolutionMaxScale, FMath::Clamp(DynamicResolutionMinScale, 20, 100), 100));
    Json->SetNumberField(TEXT("DynamicResolutionTargetFPS"), FMath::Clamp(DynamicResolutionTargetFPS, 30, 240));
    Json->SetBoolField(TEXT("bCinematicMode"), bCinematicMode);
    Json->SetNumberField(TEXT("SimulationDistanceMeters"), GetClampedSimulationDistanceMeters());
    Json->SetNumberField(TEXT("PostProcessingQuality"), PostProcessingQuality);
    Json->SetNumberField(TEXT("EffectsQuality"), EffectsQuality);
    Json->SetNumberField(TEXT("FoliageQuality"), FoliageQuality);
    Json->SetNumberField(TEXT("ShadingQuality"), ShadingQuality);
    Json->SetNumberField(TEXT("GlobalIlluminationQuality"), GlobalIlluminationQuality);
    Json->SetNumberField(TEXT("ReflectionQuality"), ReflectionQuality);
    Json->SetNumberField(TEXT("DynamicGlobalIlluminationMethod"), DynamicGlobalIlluminationMethod);
    Json->SetNumberField(TEXT("ReflectionMethod"), ReflectionMethod);
    Json->SetBoolField(TEXT("bRayTracing"), bRayTracing);
    Json->SetBoolField(TEXT("bAdaptiveRayTracingBudget"), bAdaptiveRayTracingBudget);
    Json->SetBoolField(TEXT("bHeightFog"), bHeightFog);
    Json->SetBoolField(TEXT("bSkyboxCloud"), bSkyboxCloud);
    Json->SetBoolField(TEXT("bCloud"), bCloud);
    const float SafeCloudMin = FMath::Clamp(FMath::IsFinite(CloudIntensityMin) ? CloudIntensityMin : 0.12f, 0.0f, 1.0f);
    const float SafeCloudMax = FMath::Clamp(FMath::IsFinite(CloudIntensityMax) ? CloudIntensityMax : 0.60f, SafeCloudMin, 1.0f);
    Json->SetNumberField(TEXT("CloudIntensityMin"), SafeCloudMin);
    Json->SetNumberField(TEXT("CloudIntensityMax"), SafeCloudMax);
    Json->SetBoolField(TEXT("bWeatherSurfaceEffect"), bWeatherSurfaceEffect);
    Json->SetBoolField(TEXT("bWeatherRipples"), bWeatherRipples);
    Json->SetBoolField(TEXT("bUnderwaterShafts"), bUnderwaterShafts);
    Json->SetBoolField(TEXT("bEditorDarkMode"), bEditorDarkMode);
    Json->SetBoolField(TEXT("bFullscreen"), bFullscreen);
    Json->SetNumberField(TEXT("FullscreenResolutionWidth"), FMath::Clamp(FullscreenResolutionWidth, 0, 7680));
    Json->SetNumberField(TEXT("FullscreenResolutionHeight"), FMath::Clamp(FullscreenResolutionHeight, 0, 4320));
    Json->SetNumberField(TEXT("WindowedResolutionWidth"), FMath::Clamp(WindowedResolutionWidth, 0, 7680));
    Json->SetNumberField(TEXT("WindowedResolutionHeight"), FMath::Clamp(WindowedResolutionHeight, 0, 4320));
    Json->SetBoolField(TEXT("bVSyncEnabled"), bVSyncEnabled);
    Json->SetBoolField(TEXT("bEnableShadows"), bEnableShadows);
    Json->SetBoolField(TEXT("bEnableTouchInterface"), bEnableTouchInterface);
    Json->SetNumberField(TEXT("TouchButtonScale"), GetClampedTouchButtonScale());
    Json->SetBoolField(TEXT("bAutoFollowPlayerFacingCamera"), bAutoFollowPlayerFacingCamera);
    Json->SetNumberField(TEXT("FrameRateLimit"), FrameRateLimit);
    Json->SetNumberField(TEXT("MasterVolume"), FMath::Clamp(FMath::IsFinite(MasterVolume) ? MasterVolume : 1.0f, 0.0f, 1.0f));
    Json->SetNumberField(TEXT("EnvironmentVolume"), FMath::Clamp(FMath::IsFinite(EnvironmentVolume) ? EnvironmentVolume : 1.0f, 0.0f, 1.0f));
    Json->SetNumberField(TEXT("SfxVolume"), FMath::Clamp(FMath::IsFinite(SfxVolume) ? SfxVolume : 1.0f, 0.0f, 1.0f));
    Json->SetNumberField(TEXT("WaterVolume"), FMath::Clamp(FMath::IsFinite(WaterVolume) ? WaterVolume : 1.0f, 0.0f, 1.0f));
    Json->SetNumberField(TEXT("VehicleVolume"), FMath::Clamp(FMath::IsFinite(VehicleVolume) ? VehicleVolume : 1.0f, 0.0f, 1.0f));
    Json->SetNumberField(TEXT("ScriptVolume"), FMath::Clamp(FMath::IsFinite(ScriptVolume) ? ScriptVolume : 1.0f, 0.0f, 1.0f));
    if (!KeyMappings.IsEmpty())
    {
        TSharedRef<FJsonObject> KeyMapJson = MakeShared<FJsonObject>();
        TArray<FName> ActionIds;
        KeyMappings.GetKeys(ActionIds);
        ActionIds.Sort([](const FName& A, const FName& B) { return A.LexicalLess(B); });
        for (const FName& ActionId : ActionIds)
        {
            const FName KeyName = KeyMappings.FindChecked(ActionId);
            if (!ActionId.IsNone() && !KeyName.IsNone() && FKey(KeyName).IsValid())
            {
                KeyMapJson->SetStringField(ActionId.ToString(), KeyName.ToString());
            }
        }
        Json->SetObjectField(TEXT("KeyMappings"), KeyMapJson);
    }
    return Json;
}

bool UGameSettings::Deserialization(TSharedPtr<FJsonObject> Json)
{
    // Validate the current input and distance fields before mutating a live settings object.
    if (V3DSimulatorJsonMetadata::IsSupportedVersion(Json)
        && Json->HasTypedField<EJson::Number>(TEXT("MouseSensitivity"))
        && Json->HasTypedField<EJson::Boolean>(TEXT("bInvertLookX"))
        && Json->HasTypedField<EJson::Boolean>(TEXT("bInvertLookY"))
        && Json->HasTypedField<EJson::Number>(TEXT("MaxRenderDistanceMeters"))
        && Json->HasTypedField<EJson::Number>(TEXT("ShadowDistanceMeters")))
    {
        Json->TryGetNumberField(TEXT("MouseSensitivity"), MouseSensitivity);
        Json->TryGetBoolField(TEXT("bInvertLookX"), bInvertLookX);
        Json->TryGetBoolField(TEXT("bInvertLookY"), bInvertLookY);
        MouseSensitivity = GetClampedMouseSensitivity();
        Json->TryGetNumberField(TEXT("BloomIntensity"), BloomIntensity);
        Json->TryGetNumberField(TEXT("BloomThreshold"), BloomThreshold);
        Json->TryGetNumberField(TEXT("AmbientOcclusionIntensity"), AmbientOcclusionIntensity);
        Json->TryGetNumberField(TEXT("Exposure"), Exposure);
        Exposure = Exposure <= -10.5f ? -11.0f : FMath::Clamp(Exposure, -10.0f, 20.0f);
        Json->TryGetNumberField(TEXT("AutoExposureMinEV"), AutoExposureMinEV);
        Json->TryGetNumberField(TEXT("AutoExposureMaxEV"), AutoExposureMaxEV);
        AutoExposureMinEV = FMath::IsFinite(AutoExposureMinEV) ? FMath::Clamp(AutoExposureMinEV, -10.0f, 10.0f) : -5.0f;
        AutoExposureMaxEV = FMath::IsFinite(AutoExposureMaxEV) ? FMath::Clamp(AutoExposureMaxEV, AutoExposureMinEV, 20.0f) : FMath::Max(AutoExposureMinEV, 13.0f);
        Json->TryGetNumberField(TEXT("AutoExposureSpeedUp"), AutoExposureSpeedUp);
        AutoExposureSpeedUp = FMath::IsFinite(AutoExposureSpeedUp) ? FMath::Clamp(AutoExposureSpeedUp, 0.1f, 20.0f) : 3.0f;
        Json->TryGetNumberField(TEXT("AutoExposureSpeedDown"), AutoExposureSpeedDown);
        AutoExposureSpeedDown = FMath::IsFinite(AutoExposureSpeedDown) ? FMath::Clamp(AutoExposureSpeedDown, 0.1f, 20.0f) : 1.5f;
        Json->TryGetNumberField(TEXT("AutoExposureBias"), AutoExposureBias);
        AutoExposureBias = FMath::IsFinite(AutoExposureBias) ? FMath::Clamp(AutoExposureBias, -4.0f, 4.0f) : 0.5f;
        Json->TryGetNumberField(TEXT("ColorSaturation"), ColorSaturation);
        ColorSaturation = FMath::IsFinite(ColorSaturation) ? FMath::Clamp(ColorSaturation, 0.0f, 2.0f) : 1.0f;
        Json->TryGetNumberField(TEXT("ColorContrast"), ColorContrast);
        ColorContrast = FMath::IsFinite(ColorContrast) ? FMath::Clamp(ColorContrast, 0.5f, 2.0f) : 1.0f;
        Json->TryGetNumberField(TEXT("ColorGamma"), ColorGamma);
        ColorGamma = FMath::IsFinite(ColorGamma) ? FMath::Clamp(ColorGamma, 0.5f, 2.0f) : 1.0f;
        Json->TryGetNumberField(TEXT("WhiteTemp"), WhiteTemp);
        WhiteTemp = FMath::IsFinite(WhiteTemp) ? FMath::Clamp(WhiteTemp, 3000.0f, 10000.0f) : 6500.0f;
        Json->TryGetNumberField(TEXT("SharpenIntensity"), SharpenIntensity);
        SharpenIntensity = FMath::IsFinite(SharpenIntensity) ? FMath::Clamp(SharpenIntensity, 0.0f, 2.0f) : 0.0f;
        Json->TryGetNumberField(TEXT("MotionBlurAmount"), MotionBlurAmount);
        MotionBlurAmount = FMath::IsFinite(MotionBlurAmount) ? FMath::Clamp(MotionBlurAmount, 0.0f, 1.0f) : 0.5f;
        Json->TryGetNumberField(TEXT("LensFlareIntensity"), LensFlareIntensity);
        LensFlareIntensity = FMath::IsFinite(LensFlareIntensity) ? FMath::Clamp(LensFlareIntensity, 0.0f, 2.0f) : 0.0f;
        Json->TryGetNumberField(TEXT("VignetteIntensity"), VignetteIntensity);
        VignetteIntensity = FMath::IsFinite(VignetteIntensity) ? FMath::Clamp(VignetteIntensity, 0.0f, 1.0f) : 0.4f;
        Json->TryGetNumberField(TEXT("ChromaticAberrationIntensity"), ChromaticAberrationIntensity);
        ChromaticAberrationIntensity = FMath::IsFinite(ChromaticAberrationIntensity) ? FMath::Clamp(ChromaticAberrationIntensity, 0.0f, 5.0f) : 0.0f;
        Json->TryGetNumberField(TEXT("FilmGrainIntensity"), FilmGrainIntensity);
        FilmGrainIntensity = FMath::IsFinite(FilmGrainIntensity) ? FMath::Clamp(FilmGrainIntensity, 0.0f, 1.0f) : 0.0f;
        Json->TryGetBoolField(TEXT("bDepthOfField"), bDepthOfField);
        Json->TryGetBoolField(TEXT("bGPUOcclusionCulling"), bGPUOcclusionCulling);
        Json->TryGetNumberField(TEXT("ShadowQuality"), ShadowQuality);
        Json->TryGetNumberField(TEXT("ShadowDistanceMeters"), ShadowDistanceMeters);
        ShadowDistanceMeters = GetClampedShadowDistanceMeters();
        Json->TryGetNumberField(TEXT("TextureQuality"), TextureQuality);
        Json->TryGetNumberField(TEXT("MaxTextureResolution"), MaxTextureResolution);
        MaxTextureResolution = GetClampedMaxTextureResolution();
        Json->TryGetNumberField(TEXT("MaxRenderDistanceMeters"), MaxRenderDistanceMeters);
        MaxRenderDistanceMeters = GetClampedMaxRenderDistanceMeters();
        Json->TryGetNumberField(TEXT("ViewDistanceQuality"), ViewDistanceQuality);
        ViewDistanceQuality = FMath::Clamp(ViewDistanceQuality, 0, 3);
        Json->TryGetNumberField(TEXT("AntiAliasingQuality"), AntiAliasingQuality);
        Json->TryGetNumberField(TEXT("AntiAliasingMethod"), AntiAliasingMethod);
        Json->TryGetBoolField(TEXT("bTAAUpscaling"), bTAAUpscaling);
        Json->TryGetNumberField(TEXT("RenderScale"), RenderScale);
        Json->TryGetBoolField(TEXT("bDynamicResolution"), bDynamicResolution);
        Json->TryGetNumberField(TEXT("DynamicResolutionUpscaler"), DynamicResolutionUpscaler);
        Json->TryGetNumberField(TEXT("DLSSQualityMode"), DLSSQualityMode);
        Json->TryGetNumberField(TEXT("DynamicResolutionMinScale"), DynamicResolutionMinScale);
        Json->TryGetNumberField(TEXT("DynamicResolutionMaxScale"), DynamicResolutionMaxScale);
        Json->TryGetNumberField(TEXT("DynamicResolutionTargetFPS"), DynamicResolutionTargetFPS);
        Json->TryGetBoolField(TEXT("bCinematicMode"), bCinematicMode);
        double SimDist = SimulationDistanceMeters;
        if (Json->TryGetNumberField(TEXT("SimulationDistanceMeters"), SimDist))
        {
            SimulationDistanceMeters = static_cast<float>(SimDist);
        }
        Json->TryGetNumberField(TEXT("PostProcessingQuality"), PostProcessingQuality);
        Json->TryGetNumberField(TEXT("EffectsQuality"), EffectsQuality);
        Json->TryGetNumberField(TEXT("FoliageQuality"), FoliageQuality);
        Json->TryGetNumberField(TEXT("ShadingQuality"), ShadingQuality);
        Json->TryGetNumberField(TEXT("GlobalIlluminationQuality"), GlobalIlluminationQuality);
        Json->TryGetNumberField(TEXT("ReflectionQuality"), ReflectionQuality);
        Json->TryGetNumberField(TEXT("DynamicGlobalIlluminationMethod"), DynamicGlobalIlluminationMethod);
        Json->TryGetNumberField(TEXT("ReflectionMethod"), ReflectionMethod);
        Json->TryGetBoolField(TEXT("bRayTracing"), bRayTracing);
        Json->TryGetBoolField(TEXT("bAdaptiveRayTracingBudget"), bAdaptiveRayTracingBudget);
        Json->TryGetBoolField(TEXT("bHeightFog"), bHeightFog);
        Json->TryGetBoolField(TEXT("bSkyboxCloud"), bSkyboxCloud);
        Json->TryGetBoolField(TEXT("bCloud"), bCloud);
        double LoadedCloudMin = CloudIntensityMin;
        if (Json->TryGetNumberField(TEXT("CloudIntensityMin"), LoadedCloudMin) && FMath::IsFinite(LoadedCloudMin))
        {
            CloudIntensityMin = FMath::Clamp(static_cast<float>(LoadedCloudMin), 0.0f, 1.0f);
        }
        double LoadedCloudMax = CloudIntensityMax;
        if (Json->TryGetNumberField(TEXT("CloudIntensityMax"), LoadedCloudMax) && FMath::IsFinite(LoadedCloudMax))
        {
            CloudIntensityMax = FMath::Clamp(static_cast<float>(LoadedCloudMax), 0.0f, 1.0f);
        }
        if (CloudIntensityMax < CloudIntensityMin)
        {
            Swap(CloudIntensityMin, CloudIntensityMax);
        }
        Json->TryGetBoolField(TEXT("bWeatherSurfaceEffect"), bWeatherSurfaceEffect);
        Json->TryGetBoolField(TEXT("bWeatherRipples"), bWeatherRipples);
        Json->TryGetBoolField(TEXT("bUnderwaterShafts"), bUnderwaterShafts);
        auto LoadVolume = [&Json](const TCHAR* Key, float& Target)
        {
            double Raw = static_cast<double>(Target);
            if (Json->TryGetNumberField(Key, Raw) && FMath::IsFinite(Raw))
            {
                Target = FMath::Clamp(static_cast<float>(Raw), 0.0f, 1.0f);
            }
            else
            {
                Target = 1.0f;
            }
        };
        LoadVolume(TEXT("MasterVolume"), MasterVolume);
        LoadVolume(TEXT("EnvironmentVolume"), EnvironmentVolume);
        LoadVolume(TEXT("SfxVolume"), SfxVolume);
        LoadVolume(TEXT("WaterVolume"), WaterVolume);
        LoadVolume(TEXT("VehicleVolume"), VehicleVolume);
        LoadVolume(TEXT("ScriptVolume"), ScriptVolume);
        Json->TryGetBoolField(TEXT("bEditorDarkMode"), bEditorDarkMode);
        Json->TryGetBoolField(TEXT("bFullscreen"), bFullscreen);
        Json->TryGetNumberField(TEXT("FullscreenResolutionWidth"), FullscreenResolutionWidth);
        Json->TryGetNumberField(TEXT("FullscreenResolutionHeight"), FullscreenResolutionHeight);
        if (FullscreenResolutionWidth < 640 || FullscreenResolutionHeight < 480)
        {
            FullscreenResolutionWidth = 0;
            FullscreenResolutionHeight = 0;
        }
        else
        {
            FullscreenResolutionWidth = FMath::Clamp(FullscreenResolutionWidth, 640, 7680);
            FullscreenResolutionHeight = FMath::Clamp(FullscreenResolutionHeight, 480, 4320);
        }
        Json->TryGetNumberField(TEXT("WindowedResolutionWidth"), WindowedResolutionWidth);
        Json->TryGetNumberField(TEXT("WindowedResolutionHeight"), WindowedResolutionHeight);
        if (WindowedResolutionWidth < 640 || WindowedResolutionHeight < 480)
        {
            WindowedResolutionWidth = 0;
            WindowedResolutionHeight = 0;
        }
        else
        {
            WindowedResolutionWidth = FMath::Clamp(WindowedResolutionWidth, 640, 7680);
            WindowedResolutionHeight = FMath::Clamp(WindowedResolutionHeight, 480, 4320);
        }
        Json->TryGetBoolField(TEXT("bVSyncEnabled"), bVSyncEnabled);
        Json->TryGetBoolField(TEXT("bEnableShadows"), bEnableShadows);
        Json->TryGetBoolField(TEXT("bEnableTouchInterface"), bEnableTouchInterface);
        Json->TryGetNumberField(TEXT("TouchButtonScale"), TouchButtonScale);
        TouchButtonScale = GetClampedTouchButtonScale();
        Json->TryGetBoolField(TEXT("bAutoFollowPlayerFacingCamera"), bAutoFollowPlayerFacingCamera);
        int32 LoadedFps = FrameRateLimit;
        if (Json->TryGetNumberField(TEXT("FrameRateLimit"), LoadedFps))
        {
            FrameRateLimit = FMath::Clamp(LoadedFps, 0, 1000);
        }
        KeyMappings.Reset();
        const TSharedPtr<FJsonObject>* KeyMapJson = nullptr;
        if (Json->TryGetObjectField(TEXT("KeyMappings"), KeyMapJson) && KeyMapJson && KeyMapJson->IsValid())
        {
            for (const auto& Pair : (*KeyMapJson)->Values)
            {
                FString KeyStr;
                if (Pair.Value.IsValid() && Pair.Value->TryGetString(KeyStr))
                {
                    const FName ActionId(*FString(Pair.Key));
                    const FKey ParsedKey(*KeyStr);
                    if (!ActionId.IsNone() && ParsedKey.IsValid())
                    {
                        KeyMappings.Add(ActionId, ParsedKey.GetFName());
                    }
                }
            }
        }
        ShadowQuality = FMath::Clamp(ShadowQuality, 0, 3);
        TextureQuality = FMath::Clamp(TextureQuality, 0, 3);
        ViewDistanceQuality = FMath::Clamp(ViewDistanceQuality, 0, 3);
        AntiAliasingQuality = FMath::Clamp(AntiAliasingQuality, 0, 3);
        AntiAliasingMethod = FMath::Clamp(AntiAliasingMethod, 0, 4);
        RenderScale = FMath::Clamp(RenderScale, 50, 200);
        DynamicResolutionUpscaler = FMath::Clamp(DynamicResolutionUpscaler, 0, 4);
        DLSSQualityMode = FMath::Clamp(DLSSQualityMode, 0, 5);
        DynamicResolutionMinScale = FMath::Clamp(DynamicResolutionMinScale, 20, 100);
        DynamicResolutionMaxScale = FMath::Clamp(DynamicResolutionMaxScale, DynamicResolutionMinScale, 100);
        DynamicResolutionTargetFPS = FMath::Clamp(DynamicResolutionTargetFPS, 30, 240);
        SimulationDistanceMeters = GetClampedSimulationDistanceMeters();
        PostProcessingQuality = FMath::Clamp(PostProcessingQuality, 0, 3);
        EffectsQuality = FMath::Clamp(EffectsQuality, 0, 3);
        FoliageQuality = FMath::Clamp(FoliageQuality, 0, 3);
        ShadingQuality = FMath::Clamp(ShadingQuality, 0, 3);
        GlobalIlluminationQuality = FMath::Clamp(GlobalIlluminationQuality, 0, 3);
        ReflectionQuality = FMath::Clamp(ReflectionQuality, 0, 3);
        BloomIntensity = FMath::IsFinite(BloomIntensity) ? FMath::Clamp(BloomIntensity, 0.0f, 8.0f) : 1.0f;
        BloomThreshold = FMath::IsFinite(BloomThreshold) ? FMath::Clamp(BloomThreshold, -1.0f, 20.0f) : -1.0f;
        AmbientOcclusionIntensity = FMath::IsFinite(AmbientOcclusionIntensity) ? FMath::Clamp(AmbientOcclusionIntensity, 0.0f, 1.0f) : 1.0f;
        Exposure = FMath::IsFinite(Exposure) ? Exposure : 0.0f;
        DynamicGlobalIlluminationMethod = FMath::Clamp(DynamicGlobalIlluminationMethod, 0, 2);
        ReflectionMethod = FMath::Clamp(ReflectionMethod, 0, 2);
        return true;
    }
    return false;
}


float UGameSettings::GetClampedMouseSensitivity() const
{
    return V3DMouseLook::NormalizeSensitivity(MouseSensitivity);
}

FKey UGameSettings::GetKeyMappingOverride(const FName ActionId) const
{
    if (ActionId.IsNone()) return EKeys::Invalid;
    if (const FName* Found = KeyMappings.Find(ActionId))
    {
        const FKey Key(*Found);
        return Key.IsValid() ? Key : EKeys::Invalid;
    }
    return EKeys::Invalid;
}

void UGameSettings::SetKeyMappingOverride(const FName ActionId, const FKey NewKey)
{
    if (ActionId.IsNone()) return;
    if (!NewKey.IsValid())
    {
        KeyMappings.Remove(ActionId);
        return;
    }
    KeyMappings.Add(ActionId, NewKey.GetFName());
}

void UGameSettings::ResetKeyMappingsToDefaults()
{
    KeyMappings.Reset();
}

int32 UGameSettings::GetClampedMaxTextureResolution() const
{
    // Runtime texture decode cost grows quadratically with resolution. Keep a
    // tighter ceiling on mobile devices to prevent OOM crashes.
    return ClampTextureResolution(MaxTextureResolution);
}

namespace
{
    template <typename T>
    T QualityValue(int32 Quality, T Low, T Medium, T High, T Epic)
    {
        const T Levels[] = {Low, Medium, High, Epic};
        return Levels[FMath::Clamp(Quality, 0, 3)];
    }

    constexpr int32 ProfileTextureLimits[] = {256, 512, 768, 1024};
    constexpr int32 ProfileRenderDistances[] = {1024, 2048, 4096, 8192};
}

void UGameSettings::ApplyQualityProfile(const EQualitySettings Profile)
{
    const int32 Quality = FMath::Clamp(static_cast<int32>(Profile), 0, 3);
    ShadowQuality = TextureQuality = ViewDistanceQuality = AntiAliasingQuality = Quality;
    PostProcessingQuality = EffectsQuality = FoliageQuality = ShadingQuality = Quality;
    GlobalIlluminationQuality = ReflectionQuality = Quality;
    MaxTextureResolution = ProfileTextureLimits[Quality];
    MaxRenderDistanceMeters = ProfileRenderDistances[Quality];
    ShadowDistanceMeters = V3DShadowDistance::Profile(Quality);
    bRayTracing = Quality >= 2;
    bCloud = Quality >= 1;
    bHeightFog = true;
    DynamicGlobalIlluminationMethod = Quality >= 2 ? 1 : 0;
    ReflectionMethod = Quality >= 2 ? 1 : (Quality == 1 ? 2 : 0);
}

int32 UGameSettings::GetQualityProfileIndex() const
{
    const int32 Q = FMath::Clamp(ViewDistanceQuality, 0, 3);
    const bool bMatches = ViewDistanceQuality == Q && ShadowQuality == Q && TextureQuality == Q && AntiAliasingQuality == Q
        && PostProcessingQuality == Q && EffectsQuality == Q && FoliageQuality == Q
        && ShadingQuality == Q && GlobalIlluminationQuality == Q && ReflectionQuality == Q
        && GetClampedMaxTextureResolution() == ProfileTextureLimits[Q]
        && GetClampedMaxRenderDistanceMeters() == ProfileRenderDistances[Q]
        && GetClampedShadowDistanceMeters() == V3DShadowDistance::Profile(Q)
        && bRayTracing == (Q >= 2) && bCloud == (Q >= 1) && bHeightFog
        && DynamicGlobalIlluminationMethod == (Q >= 2 ? 1 : 0)
        && ReflectionMethod == (Q >= 2 ? 1 : (Q == 1 ? 2 : 0));
    return bMatches ? Q : INDEX_NONE;
}

int32 UGameSettings::GetClampedShadowDistanceMeters() const
{
    return V3DShadowDistance::Normalize(ShadowDistanceMeters);
}

float UGameSettings::GetEffectiveShadowDistanceCentimeters() const
{
    return V3DShadowDistance::EffectiveCentimetres(
        ShadowDistanceMeters, GetClampedMaxRenderDistanceMeters());
}

int32 UGameSettings::GetClampedMaxRenderDistanceMeters() const
{
    return V3DStreamingPolicy::NormalizeMaxRenderDistanceMeters(MaxRenderDistanceMeters);
}

float UGameSettings::GetMaxRenderDistanceCentimeters() const
{
    return static_cast<float>(GetClampedMaxRenderDistanceMeters()) * 100.0f;
}

float UGameSettings::GetViewDistanceScale() const
{
    return QualityValue(ViewDistanceQuality, 0.50f, 0.75f, 1.00f, 1.50f);
}

float UGameSettings::GetEffectiveStreamingDistanceMultiplier() const
{
    return QualityValue(ViewDistanceQuality, 12.0f, 16.0f, 20.0f, 28.0f);
}

float UGameSettings::GetClampedSimulationDistanceMeters() const
{
    return FMath::Clamp(FMath::IsFinite(SimulationDistanceMeters) ? SimulationDistanceMeters : 150.0f, 50.0f, 1000.0f);
}

float UGameSettings::GetEffectiveObjectStreamingRadiusMeters() const
{
    return GetClampedSimulationDistanceMeters();
}

static FString GetCinematicCrashGuardPath()
{
    return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("cinematic_active.flag"));
}

void UGameSettings::ClearCinematicCrashGuard()
{
    const FString GuardPath = GetCinematicCrashGuardPath();
    if (IFileManager::Get().FileExists(*GuardPath))
    {
        IFileManager::Get().Delete(*GuardPath, false, true, true);
    }
}

float UGameSettings::GetStreamingUnloadDistanceMultiplier() const
{
    return QualityValue(ViewDistanceQuality, 1.10f, 1.10f, 1.08f, 1.08f);
}

int32 UGameSettings::GetStreamingSceneSpawnBudget() const
{
    return QualityValue(ViewDistanceQuality, 2, 4, 6, 8);
}

int32 UGameSettings::GetStreamingNodeBudgetPerFrame() const
{
    return QualityValue(ViewDistanceQuality, 48, 72, 96, 144);
}

float UGameSettings::GetStreamingUpdateIntervalSeconds() const
{
    return QualityValue(ViewDistanceQuality, 0.12f, 0.10f, 0.08f, 0.06f);
}

float UGameSettings::GetStreamingFrameTimeBudgetMs() const
{
    return QualityValue(ViewDistanceQuality, 0.75f, 1.00f, 1.50f, 2.00f);
}

int32 UGameSettings::GetStreamingMeshGroupConcurrency() const
{
    return QualityValue(ViewDistanceQuality, 4, 6, 8, 12);
}

float UGameSettings::GetCategoryVolume(const EAudioVolumeCategory Category) const
{
    auto ClampVol = [](const float V) -> float
    {
        return FMath::IsFinite(V) ? FMath::Clamp(V, 0.0f, 1.0f) : 1.0f;
    };
    switch (Category)
    {
    case EAudioVolumeCategory::Master:      return ClampVol(MasterVolume);
    case EAudioVolumeCategory::Environment: return ClampVol(EnvironmentVolume);
    case EAudioVolumeCategory::Sfx:         return ClampVol(SfxVolume);
    case EAudioVolumeCategory::Water:       return ClampVol(WaterVolume);
    case EAudioVolumeCategory::Vehicle:     return ClampVol(VehicleVolume);
    case EAudioVolumeCategory::Script:      return ClampVol(ScriptVolume);
    default:                                return 1.0f;
    }
}

float UGameSettings::GetEffectiveVolume(const EAudioVolumeCategory Category) const
{
    const float Master = GetCategoryVolume(EAudioVolumeCategory::Master);
    if (Category == EAudioVolumeCategory::Master)
    {
        return Master;
    }
    return Master * GetCategoryVolume(Category);
}

float UGameSettings::ResolveEffectiveVolume(const UObject* WorldContextObject, const EAudioVolumeCategory Category)
{
    if (const UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(WorldContextObject))
    {
        if (const UGameSettings* Settings = Manager->GetGameSettings(); IsValid(Settings))
        {
            return Settings->GetEffectiveVolume(Category);
        }
    }
    return 1.0f;
}

int32 UGameSettings::ResolveMaxTextureResolution(const UObject* WorldContextObject)
{
    if (GEngine && WorldContextObject)
    {
        if (UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull))
        {
            if (UGameInstance* GameInstance = World->GetGameInstance())
            {
                if (const UGameManagerSubSystem* Manager = GameInstance->GetSubsystem<UGameManagerSubSystem>())
                {
                    if (const UGameSettings* Settings = Manager->GetGameSettings())
                    {
                        return Settings->GetClampedMaxTextureResolution();
                    }
                }
            }
        }
    }

    const FSafeJsonLoadResult Loaded = LoadSettingsFile();
    if (Loaded.IsSuccess())
    {
        int32 SavedResolution = GetDefaultMaxTextureResolution();
        if (Loaded.JsonObject->TryGetNumberField(TEXT("MaxTextureResolution"), SavedResolution))
        {
            return ClampTextureResolution(SavedResolution);
        }
    }

    return GetDefaultMaxTextureResolution();
}

UGameSettings* UGameSettings::CreateSettingsData(UObject* Owner)
{
    UGameSettings* Data = NewObject<UGameSettings>(Owner ? Owner : GetTransientPackage());
    if (Data)
    {
        Data->LoadSettingsData();
    }
    return Data;
}

void UGameSettings::LoadSettingsData()
{
    const FSafeJsonLoadResult Loaded = LoadSettingsFile();
    if (!Loaded.IsSuccess() || !Deserialization(Loaded.JsonObject))
    {
#if PLATFORM_ANDROID || PLATFORM_IOS
        ApplyQualityProfile(EQualitySettings::Low);
        BloomIntensity = 0; AmbientOcclusionIntensity = 0;
        bEnableTouchInterface = true;
#endif
        if (Loaded.Status == ESafeFileIOStatus::Missing)
        {
            SaveSettingsData();
        }
        else
        {
            // Startup and shutdown can both request a save. Preserve the existing file
            // until a user change makes the in-memory settings differ from these defaults.
            LastRequestedSaveSnapshot = MakeSaveSnapshot(Serialization());
            UE_LOG(LogTemp, Warning, TEXT("Could not load settings from %s: %s"), *Loaded.Path,
                Loaded.IsSuccess() ? TEXT("Invalid settings schema. Expected Version 1.") : *Loaded.Error);
        }
    }
    else
    {
        const FString GuardPath = GetCinematicCrashGuardPath();
        if (bCinematicMode && IFileManager::Get().FileExists(*GuardPath))
        {
            UE_LOG(LogTemp, Warning, TEXT("Detected abnormal exit while Cinematic Mode was active; disabling Cinematic Mode automatically."));
            bCinematicMode = false;
            ClearCinematicCrashGuard();
            SaveSettingsData();
        }
        else
        {
            LastRequestedSaveSnapshot = MakeSaveSnapshot(Serialization());
        }
    }
}

FString UGameSettings::MakeSaveSnapshot(const TSharedRef<FJsonObject>& Json)
{
    FString Snapshot;
    const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
        TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Snapshot);
    FJsonSerializer::Serialize(Json, Writer);
    return Snapshot;
}

void UGameSettings::SaveSettingsData()
{
    check(IsInGameThread());
    const TSharedRef<FJsonObject> Json = Serialization();
    const FString Snapshot = MakeSaveSnapshot(Json);
    if (Snapshot == LastRequestedSaveSnapshot) return;
    LastRequestedSaveSnapshot = Snapshot;
    const uint64 Revision = ++SaveRequestRevision;
    const TWeakObjectPtr<UGameSettings> WeakThis(this);
    FSafeFileIO::SaveJsonAsync(Json, V3DSimulatorPaths::SettingsPath(),
        [WeakThis, Revision](FSafeFileWriteResult Result)
        {
            if (!Result.IsSuccess() && Result.Status != ESafeFileIOStatus::Superseded)
            {
                if (UGameSettings* Self = WeakThis.Get(); Self && Self->SaveRequestRevision == Revision)
                    Self->LastRequestedSaveSnapshot.Reset(); // A failed write can be retried.
                UE_LOG(LogTemp, Warning, TEXT("Settings save failed: %s"), *Result.Error);
            }
        });
}

void UGameSettings::UpdateSettings(UPostProcessComponent *PostProcess)
{
    MouseSensitivity = GetClampedMouseSensitivity();
    ShadowDistanceMeters = GetClampedShadowDistanceMeters();
    MaxRenderDistanceMeters = GetClampedMaxRenderDistanceMeters();
    if (!IsValid(GEngine))
        return;

    if (bCinematicMode)
    {
        const FString GuardPath = GetCinematicCrashGuardPath();
        // The marker stays valid throughout a cinematic session. Reapplying a slider
        // should not synchronously flush another copy of the same byte to disk.
        if (!IFileManager::Get().FileExists(*GuardPath))
        {
            const TArray<uint8> GuardByte = { static_cast<uint8>('1') };
            FSafeFileIO::SaveBinaryBlocking(GuardByte, GuardPath, 64);
        }
    }
    else
    {
        ClearCinematicCrashGuard();
    }

    const int32 EffShadow = bCinematicMode ? 4 : (bEnableShadows ? ShadowQuality : 0);
    const int32 EffTexture = bCinematicMode ? 4 : TextureQuality;
    const int32 EffViewDist = bCinematicMode ? 4 : ViewDistanceQuality;
    const int32 EffAA = bCinematicMode ? 4 : AntiAliasingQuality;
    const int32 EffPP = bCinematicMode ? 4 : PostProcessingQuality;
    const int32 EffFoliage = bCinematicMode ? 4 : FoliageQuality;
    const int32 EffShading = bCinematicMode ? 4 : ShadingQuality;
    const int32 EffGI = bCinematicMode ? 4 : GlobalIlluminationQuality;
    const int32 EffRefl = bCinematicMode ? 4 : ReflectionQuality;
    const int32 EffEffects = bCinematicMode ? 4 : EffectsQuality;

    UGameUserSettings *Settings = GEngine->GetGameUserSettings();
    if (Settings)
    {
        const float SafeFpsLimit = FrameRateLimit > 0 ? static_cast<float>(FMath::Clamp(FrameRateLimit, 15, 1000)) : 0.0f;
        const bool bEngineSettingsChanged =
            Settings->GetShadowQuality() != EffShadow
            || Settings->GetTextureQuality() != EffTexture
            || Settings->GetViewDistanceQuality() != EffViewDist
            || Settings->GetAntiAliasingQuality() != EffAA
            || Settings->GetPostProcessingQuality() != EffPP
            || Settings->GetFoliageQuality() != EffFoliage
            || Settings->GetShadingQuality() != EffShading
            || Settings->GetGlobalIlluminationQuality() != EffGI
            || Settings->GetReflectionQuality() != EffRefl
            || Settings->GetVisualEffectQuality() != EffEffects
            || Settings->IsVSyncEnabled() != bVSyncEnabled
            || !FMath::IsNearlyEqual(Settings->GetFrameRateLimit(), SafeFpsLimit, 0.01f);

        if (bEngineSettingsChanged)
        {
            Settings->SetShadowQuality(EffShadow);
            Settings->SetTextureQuality(EffTexture);
            Settings->SetViewDistanceQuality(EffViewDist);
            Settings->SetAntiAliasingQuality(EffAA);
            Settings->SetPostProcessingQuality(EffPP);
            Settings->SetFoliageQuality(EffFoliage);
            Settings->SetShadingQuality(EffShading);
            Settings->SetGlobalIlluminationQuality(EffGI);
            Settings->SetReflectionQuality(EffRefl);
            Settings->SetVisualEffectQuality(EffEffects);
            Settings->SetVSyncEnabled(bVSyncEnabled);
            Settings->SetFrameRateLimit(SafeFpsLimit);
            // Avoid ApplyResolutionSettings/swapchain flush hangs in Editor PIE & Metal when only non-resolution settings changed.
            Settings->ApplyNonResolutionSettings();
        }

        // Never alter window mode or resolution during passive gameplay/graphics UpdateSettings() calls;
        // display mode is applied only at initial launch, F11 toggle, or explicit Display settings changes.
        if (IConsoleVariable* ShadowCvar = FindCachedCVar(TEXT("r.ShadowQuality")))
        {
            if (!bEnableShadows && (ShadowCvar->GetFlags() & ECVF_SetByMask) <= ECVF_SetByGameOverride && ShadowCvar->GetInt() != 0)
            {
                ShadowCvar->Set(0, ECVF_SetByGameOverride);
            }
        }
    }
    if (GEngine)
    {
        GEngine->SetMaxFPS(FrameRateLimit > 0 ? static_cast<float>(FMath::Clamp(FrameRateLimit, 15, 1000)) : 0.0f);
    }

    // r.RayTracing is a startup/cook capability, not a runtime user toggle. Gate the
    // supported effects instead, keeping raster shadows available when RT is unavailable.
    if (!IsRunningCommandlet())
    {
#if PLATFORM_ANDROID || PLATFORM_IOS
        const bool bUseHardwareRayTracing = false;
#else
        const bool bUseHardwareRayTracing = bRayTracing && IsRayTracingEnabled();
#endif
        const auto SetRenderingOption = [](const TCHAR* Name, const int32 Value)
        {
            if (IConsoleVariable* Variable = FindCachedCVar(Name))
            {
                // GameSetting has lower priority than RendererSettings. GameOverride is the
                // intended UE 5.8 user override and still respects console/command-line locks.
                if ((Variable->GetFlags() & ECVF_SetByMask) <= ECVF_SetByGameOverride
                    && Variable->GetInt() != Value)
                {
                    Variable->Set(Value, ECVF_SetByGameOverride);
                }
            }
        };
        const auto SetRenderingFloatOption = [](const TCHAR* Name, const float Value)
        {
            if (IConsoleVariable* Variable = FindCachedCVar(Name))
            {
                if ((Variable->GetFlags() & ECVF_SetByMask) <= ECVF_SetByGameOverride
                    && !FMath::IsNearlyEqual(Variable->GetFloat(), Value, 1.e-4f))
                {
                    Variable->Set(Value, ECVF_SetByGameOverride);
                }
            }
        };
        const bool bLowQualityShading = !bCinematicMode && (ShadingQuality == 0 || !bEnableShadows || ShadowQuality == 0);
        // Cinematic Mode forces LOD 0 globally; turning it off restores normal distance-based LODs.
        SetRenderingOption(TEXT("r.ForceLOD"), bCinematicMode ? 0 : -1);
        SetRenderingOption(TEXT("r.SkeletalMeshLODBias"), bCinematicMode ? -10 : 0);
        SetRenderingFloatOption(TEXT("r.StaticMeshLODDistanceScale"), bCinematicMode ? 0.001f : 1.0f);
        SetRenderingFloatOption(TEXT("foliage.LODDistanceScale"), bCinematicMode ? 100.0f : 1.0f);
        // Always keep SingleLayerWater and caustics decals active at every quality preset.
        SetRenderingOption(TEXT("r.Water.SingleLayer"), 1);
        SetRenderingFloatOption(TEXT("r.Decal.FadeScreenSizeMult"), 0.0f);
        SetRenderingOption(TEXT("r.Water.SingleLayer.Reflection"), 1);
        SetRenderingOption(TEXT("r.Lumen.HardwareRayTracing"),
            bUseHardwareRayTracing && !bLowQualityShading ? 1 : 0);
        SetRenderingOption(TEXT("r.Lumen.Reflections.HardwareRayTracing"),
            bUseHardwareRayTracing && !bLowQualityShading ? 1 : 0);
        SetRenderingOption(TEXT("r.Lumen.Reflections.Temporal"), bLowQualityShading ? 0 : 1);
        SetRenderingOption(TEXT("r.Lumen.Reflections.BilateralFilter"), bLowQualityShading ? 0 : 1);
        SetRenderingOption(TEXT("r.Lumen.Reflections.RadianceCache"), bLowQualityShading ? 0 : 1);
        // Never artificially bias matte/drying decal or terrain roughness toward mirror gloss.
        SetRenderingFloatOption(TEXT("r.Lumen.Reflections.SmoothBias"), 0.0f);
        // Keep decals included in ray-traced reflections uniformly (WeatherSurface.ush lifts drying roughness
        // above the trace ceiling so wet puddles reflect in RT without white-glow artifacts on clear).
        SetRenderingOption(TEXT("r.RayTracing.ExcludeDecals"), 0);
        SetRenderingOption(TEXT("r.SSR.Temporal"), 1);
        // Keep SingleLayerWater reflections fast without paying for full-scene FrontLayer translucent RT pass.
        SetRenderingOption(TEXT("r.Lumen.TranslucencyReflections.FrontLayer.Allow"), 0);
        SetRenderingOption(TEXT("r.Lumen.TranslucencyReflections.FrontLayer.EnableForProject"), 0);
        // Disable multi-bounce RT translucency and keep translucent lighting volume compact
        // to eliminate severe frame drops in glass-heavy areas.
        SetRenderingOption(TEXT("r.RayTracing.Translucency"), 0);
        SetRenderingOption(TEXT("r.TranslucencyLightingVolume.Dim"), bLowQualityShading ? 32 : 48);
        SetRenderingOption(TEXT("r.RayTracing.Shadows"),
            bUseHardwareRayTracing && ShadowQuality > 0 ? 1 : 0);
        // Classic clean low-spec 3D game shading on Low quality: disable noisy SSAO, contact shadows,
        // Lumen GI/reflections, and SSR so characters and terrain have clean smooth diffuse lighting.
        SetRenderingOption(TEXT("r.AmbientOcclusionLevels"), bLowQualityShading ? 0 : 2);
        SetRenderingOption(TEXT("r.ContactShadows"), bLowQualityShading ? 0 : 1);
        SetRenderingOption(TEXT("r.Lumen.DiffuseIndirect.Allow"), bLowQualityShading ? 0 : 1);
        SetRenderingOption(TEXT("r.Lumen.Reflections.Allow"), bLowQualityShading ? 0 : 1);
        SetRenderingOption(TEXT("r.Lumen.Reflections.ScreenTraces"), bLowQualityShading ? 0 : 1);
        SetRenderingFloatOption(TEXT("r.Lumen.Reflections.MaxRoughnessToTrace"), 0.45f);
        SetRenderingFloatOption(TEXT("r.Lumen.ScreenProbeGather.MaxRoughnessToEvaluateRoughSpecular"), 0.45f);
        SetRenderingOption(TEXT("r.SSR.Quality"), bLowQualityShading ? 1 : 3);
        SetRenderingFloatOption(TEXT("r.SSR.MaxRoughness"), 0.45f);
        SetRenderingOption(TEXT("r.ReflectionEnvironment"), 1);
        // Keep movable real-time SkyLight capture, sky lighting, atmosphere transmittance precision,
        // water refraction, and distance-aligned culling active on Low quality so disabling Lumen GI
        // never leaves shadowed/distant static meshes or water reflections pitch-black.
        SetRenderingOption(TEXT("r.SkyLight.RealTimeReflectionCapture"), 1);
        SetRenderingOption(TEXT("r.SkyLight.RealTimeReflectionCapture.TimeSlice"), 1);
        SetRenderingOption(TEXT("r.SkyLightingQuality"), 1);
        SetRenderingOption(TEXT("r.SkyAtmosphere.TransmittanceLUT.UseSmallFormat"), 0);
        SetRenderingOption(TEXT("r.RefractionQuality"), 1);
        SetRenderingFloatOption(TEXT("r.ViewDistanceScale"), 1.0f);
        SetRenderingOption(TEXT("r.BloomQuality"), bLowQualityShading ? 1 : 4);

        // Anti-Aliasing, TAA Upscaling, Render Scale, and Unity HDRP-style Dynamic Resolution / DLSS.
        const int32 ClampedAAMethod = FMath::Clamp(AntiAliasingMethod, 0, 4);
        const int32 ClampedRenderScale = FMath::Clamp(RenderScale, 50, 200);
        const int32 ClampedDynMin = FMath::Clamp(DynamicResolutionMinScale, 20, 100);
        const int32 ClampedDynMax = FMath::Clamp(DynamicResolutionMaxScale, ClampedDynMin, 100);
        const int32 ClampedTargetFps = FMath::Clamp(DynamicResolutionTargetFPS, 30, 240);
        const bool bDlssAvailable = IsDLSSSupported();

        // Resolve effective upscaler (0=Auto, 1=DLSS, 2=TSR, 3=TAAU, 4=Spatial).
        int32 EffectiveUpscaler = FMath::Clamp(DynamicResolutionUpscaler, 0, 4);
        if (EffectiveUpscaler == 0)
        {
#if PLATFORM_MAC || PLATFORM_IOS || PLATFORM_ANDROID
            // Prefer TAAU by default on Metal/mobile to avoid synchronous TSR compute PSO compile freezes.
            EffectiveUpscaler = 3;
#else
            EffectiveUpscaler = bDlssAvailable ? 1 : 2;
#endif
        }
        else if (EffectiveUpscaler == 1 && !bDlssAvailable)
        {
#if PLATFORM_MAC || PLATFORM_IOS || PLATFORM_ANDROID
            EffectiveUpscaler = 3;
#else
            EffectiveUpscaler = 2;
#endif
        }

        const bool bDynResActive = bDynamicResolution && IsDynamicResolutionSupported();
        // Automatically engage DLSS whenever the NVIDIA DLSS plugin + compatible RTX GPU are present
        // and the upscaler is Auto or DLSS (works both standalone and paired with Dynamic Resolution).
        const bool bUseDLSS = bDlssAvailable && (EffectiveUpscaler == 1);
        const auto SyncDLSSPluginState = [](const bool bEnable)
        {
            if (UClass* DlssLibClass = FindFirstObject<UClass>(TEXT("DLSSLibrary"), EFindFirstObjectOptions::ExactClass))
            {
                if (UFunction* EnableFn = DlssLibClass->FindFunctionByName(TEXT("EnableDLSS")))
                {
                    if (EnableFn->ParmsSize >= sizeof(bool) && EnableFn->NumParms == 1)
                    {
                        struct FEnableDLSSParams { bool bEnabled; };
                        FEnableDLSSParams Params{ bEnable };
                        DlssLibClass->GetDefaultObject()->ProcessEvent(EnableFn, &Params);
                    }
                }
            }
        };
        if (bUseDLSS)
        {
            const int32 ClampedDlssQuality = FMath::Clamp(DLSSQualityMode, 0, 5);
            SetRenderingOption(TEXT("r.NGX.Enable"), 1);
            SetRenderingOption(TEXT("r.NGX.DLSS.Enable"), 1);
            SetRenderingOption(TEXT("r.NGX.DLSS.AutoExposure"), 1);
            // Map UI presets (0=Auto, 1=UltraPerformance, 2=Performance, 3=Balanced, 4=Quality, 5=DLAA)
            // to NVIDIA NGX DLSS quality indices (-1=Auto/Default, 0=UltraPerf..3=Quality, 4=DLAA).
            static constexpr int32 NgxQualityMap[6] = { -1, 0, 1, 2, 3, 4 };
            SetRenderingOption(TEXT("r.NGX.DLSS.Quality"), NgxQualityMap[ClampedDlssQuality]);
            SyncDLSSPluginState(true);
        }
        else if (bDlssAvailable)
        {
            SetRenderingOption(TEXT("r.NGX.DLSS.Enable"), 0);
            SyncDLSSPluginState(false);
        }

        if (bDynResActive)
        {
            // Supported packaged desktop/console RHI only: use OperationMode=1 (never force mode 2).
            SetRenderingOption(TEXT("r.DynamicRes.OperationMode"), 1);
            SetRenderingFloatOption(TEXT("r.DynamicRes.MinScreenPercentage"), static_cast<float>(ClampedDynMin));
            SetRenderingFloatOption(TEXT("r.DynamicRes.MaxScreenPercentage"), static_cast<float>(ClampedDynMax));
            SetRenderingFloatOption(TEXT("r.DynamicRes.FrameTimeBudget"), 1000.0f / static_cast<float>(ClampedTargetFps));
            SetRenderingFloatOption(TEXT("r.ScreenPercentage"), static_cast<float>(ClampedDynMax));

            if (!bUseDLSS)
            {
                if (EffectiveUpscaler == 2) // TSR
                {
                    SetRenderingOption(TEXT("r.AntiAliasingMethod"), 4);
                    SetRenderingOption(TEXT("r.TemporalAA.Upsampling"), 1);
                }
                else if (EffectiveUpscaler == 3) // TAAU
                {
                    SetRenderingOption(TEXT("r.AntiAliasingMethod"), 2);
                    SetRenderingOption(TEXT("r.TemporalAA.Upsampling"), 1);
                }
                else // Spatial / Catmull-Rom fallback
                {
                    SetRenderingOption(TEXT("r.AntiAliasingMethod"), ClampedAAMethod);
                    SetRenderingOption(TEXT("r.TemporalAA.Upsampling"), 0);
                    SetRenderingOption(TEXT("r.Upscale.Quality"), 3);
                }
            }
        }
        else
        {
            SetRenderingOption(TEXT("r.DynamicRes.OperationMode"), 0);
            if (bUseDLSS)
            {
                // DLSS Super Resolution replaces temporal upscaling cleanly without fighting TSR.
                SetRenderingOption(TEXT("r.AntiAliasingMethod"), 2);
                SetRenderingOption(TEXT("r.TemporalAA.Upsampling"), 0);
                if (DLSSQualityMode == 5) // DLAA runs at native 100% resolution
                {
                    SetRenderingFloatOption(TEXT("r.ScreenPercentage"), 100.0f);
                }
            }
            else
            {
                SetRenderingOption(TEXT("r.AntiAliasingMethod"), ClampedAAMethod);
                const bool bAllowTAAU = bTAAUpscaling && (ClampedAAMethod == 2 || ClampedAAMethod == 4);
                SetRenderingOption(TEXT("r.TemporalAA.Upsampling"), bAllowTAAU ? 1 : 0);
                SetRenderingFloatOption(TEXT("r.ScreenPercentage"), static_cast<float>(ClampedRenderScale));
            }
        }

        // Prevent sg.AntiAliasingQuality=0 from dropping r.PostProcessAAQuality to 0 while an AA
        // method is active, which otherwise exposes raw checkerboard dithering on LOD/water masks.
        const int32 TargetAAQuality = (ClampedAAMethod == 0 && !bDynResActive)
            ? 0
            : FMath::Clamp(EffAA * 2, 2, 6);
        SetRenderingOption(TEXT("r.PostProcessAAQuality"), TargetAAQuality);

        // Apply after scalability, which otherwise silently scales the user's distance down.
        const float ShadowRange = GetEffectiveShadowDistanceCentimeters();
        SetRenderingOption(TEXT("r.Shadow.DistanceScale"), 1);
        int32 LastLevel = FMath::Min(V3DShadowDistance::LastClipmapLevel(ShadowRange), 20);
        if (const IConsoleVariable* FirstLevel = FindCachedCVar(
            TEXT("r.Shadow.Virtual.Clipmap.FirstLevel")))
            LastLevel = FMath::Max(LastLevel, FirstLevel->GetInt());
        SetRenderingOption(TEXT("r.Shadow.Virtual.Clipmap.LastLevel"), LastLevel);
        // Prevent [VSM] GPU stutters on dense non-Nanite HISM worlds.
        SetRenderingOption(TEXT("r.Shadow.Virtual.NonNanite.IncludeInCoarsePages"), 0);
        SetRenderingOption(TEXT("r.Shadow.Virtual.MaxPhysicalPages"), 4096);
        SetRenderingOption(TEXT("r.Shadow.Virtual.AllowScreenOverflowMessages"), 0);
        // Amortize LOD transition cost: keep dithered fade short to avoid dual-LOD overdraw,
        // and avoid re-rendering LOD0 shadow geometry on Low/Medium visual LOD switches.
        SetRenderingFloatOption(TEXT("r.LODFadeTime"), 0.25f);
        SetRenderingOption(TEXT("r.ForceLODShadow"), (!bCinematicMode && ShadowQuality <= 1) ? 1 : -1);
        // Frame-pacing & anti-stutter budgets (keep PSO compile and async streaming smooth).
        SetRenderingOption(TEXT("r.ShaderPipelineCache.Enabled"), 1);
        SetRenderingFloatOption(TEXT("r.ShaderPipelineCache.BackgroundBatchTime"), 2.0f);
        SetRenderingFloatOption(TEXT("s.AsyncLoadingTimeLimit"), 3.0f);
        SetRenderingFloatOption(TEXT("s.LevelStreamingActorsUpdateTimeLimit"), 3.0f);
        // Frustum culling (always active & parallelized) + optional runtime GPU occlusion culling.
        // Disable r.Occlusion.SingleRHIThreadStall (0) and buffer occlusion queries so rapid camera
        // rotation never stalls the RHI thread or spikes frame times.
        SetRenderingOption(TEXT("r.GPUCulling"), 1);
        SetRenderingOption(TEXT("r.Occlusion.SingleRHIThreadStall"), 0);
        SetRenderingOption(TEXT("r.NumBufferedOcclusionQueries"), 2);
        const int32 GpuOcc = bGPUOcclusionCulling ? 1 : 0;
        SetRenderingOption(TEXT("r.AllowOcclusionQueries"), GpuOcc);
        SetRenderingOption(TEXT("r.HZBOcclusion"), GpuOcc);
        SetRenderingOption(TEXT("r.HZB.BuildUseCompute"), GpuOcc);
        SetRenderingOption(TEXT("r.InstanceCulling.OcclusionCull"), GpuOcc);
        SetRenderingOption(TEXT("r.Shadow.Virtual.UseHZB"), GpuOcc);
        SetRenderingOption(TEXT("r.Shadow.Virtual.SMRT.RayCountDirectional"), bLowQualityShading ? 1 : 2);
        // Post-processing runtime quality CVars driven by user Post-Processing controls.
        const float SafeMotionBlur = FMath::IsFinite(MotionBlurAmount) ? FMath::Clamp(MotionBlurAmount, 0.0f, 1.0f) : 0.5f;
        const float SafeLensFlare = FMath::IsFinite(LensFlareIntensity) ? FMath::Clamp(LensFlareIntensity, 0.0f, 2.0f) : 0.0f;
        const float SafeChromatic = FMath::IsFinite(ChromaticAberrationIntensity) ? FMath::Clamp(ChromaticAberrationIntensity, 0.0f, 5.0f) : 0.0f;
        SetRenderingOption(TEXT("r.MotionBlurQuality"), SafeMotionBlur > 0.001f ? FMath::Clamp(EffPP + 1, 1, 4) : 0);
        SetRenderingOption(TEXT("r.LensFlareQuality"), SafeLensFlare > 0.001f ? 2 : 0);
        SetRenderingOption(TEXT("r.SceneColorFringeQuality"), SafeChromatic > 0.001f ? 1 : 0);
        SetRenderingOption(TEXT("r.DepthOfFieldQuality"), bDepthOfField ? FMath::Clamp(EffPP, 1, 4) : 0);
        if (IConsoleVariable* SharpenCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Tonemapper.Sharpen")))
        {
            const float SafeSharpen = FMath::IsFinite(SharpenIntensity) ? FMath::Clamp(SharpenIntensity, 0.0f, 2.0f) : 0.0f;
            SharpenCVar->Set(SafeSharpen, ECVF_SetByGameSetting);
        }
        SetRenderingOption(TEXT("r.MeshDrawCommands.DynamicInstancing"), 1);
        SetRenderingOption(TEXT("r.MeshDrawCommands.UseCachedCommands"), 1);
        SetRenderingOption(TEXT("r.MeshDrawCommands.ParallelPassSetup"), 1);
        SetRenderingOption(TEXT("r.GPUScene.UploadEveryFrame"), 0);
        // Small-primitive shadow/prepass culling to reduce draw calls (respects bGPUOcclusionCulling set above).
        SetRenderingOption(TEXT("r.Shadow.PerObject"), 0);
        static constexpr float ShadowRadiusThresholds[4] = { 0.05f, 0.04f, 0.03f, 0.02f };
        static constexpr float DepthPrepassMinRadii[4] = { 0.04f, 0.03f, 0.025f, 0.02f };
        const int32 ShadowTierIdx = FMath::Clamp(ShadowQuality, 0, 3);
        SetRenderingFloatOption(TEXT("r.Shadow.RadiusThreshold"), ShadowRadiusThresholds[ShadowTierIdx]);
        SetRenderingFloatOption(TEXT("r.MinScreenRadiusForDepthPrepass"), DepthPrepassMinRadii[ShadowTierIdx]);
        // Memory & GPU/CPU pipeline stability (prevents VRAM oversubscription & GC hitches).
        SetRenderingOption(TEXT("r.Streaming.LimitPoolSizeToVRAM"), 1);
        SetRenderingOption(TEXT("r.Streaming.DefragDynamicBounds"), 1);
        SetRenderingOption(TEXT("r.OneFrameThreadLag"), 1);
        SetRenderingOption(TEXT("r.FinishCurrentFrame"), 0);
        // Time-slice & parallelize GC and Lumen surface cache updates to eliminate GC spikes under heavy load.
        SetRenderingFloatOption(TEXT("gc.TimeBetweenPurgingPendingKillObjects"), 90.0f);
        SetRenderingOption(TEXT("gc.IncrementalBeginDestroyEnabled"), 1);
        SetRenderingOption(TEXT("gc.AllowParallelGC"), 1);
        SetRenderingOption(TEXT("gc.FlushStreamingOnGC"), 0);
        SetRenderingOption(TEXT("gc.CreateGCClusters"), 1);
        SetRenderingOption(TEXT("gc.ActorClusteringEnabled"), 1);
        if (!bLowQualityShading)
        {
            SetRenderingFloatOption(TEXT("r.LumenScene.SurfaceCache.CardCaptureRefreshFraction"), 0.0625f);
            SetRenderingOption(TEXT("r.LumenScene.Radiosity.UpdateFactor"), 64);
            SetRenderingOption(TEXT("r.LumenScene.SurfaceCache.Feedback.MinPageHits"), 16);
        }
        // Keep Chaos async physics interpolation buffered when render FPS dips below physics tick rate.
        SetRenderingFloatOption(TEXT("p.AsyncInterpolationMultiplier"), 2.5f);

        if (bUseHardwareRayTracing)
        {
            // Keep Hardware Ray Tracing enabled while preventing RT Geometry memory budget overflows:
            // Mode 3 culls by BOTH radius and solid angle, capped BLAS build rate prevents single-frame spikes,
            // and AWorldEnvManager dynamically adapts radius/angle/iterations under runtime VRAM/geometry pressure.
            const float NearRayTracingRange = FMath::Clamp(ShadowRange, 15000.0f, 35000.0f);
            const float BaseCullAngle = (ShadingQuality >= 3) ? 1.0f : (ShadingQuality == 2 ? 1.25f : 1.5f);
            // Scale RT geometry memory budget dynamically from dedicated VRAM (minimum 1024 MiB)
            // so always-resident RT geometry stays well below UE's 20% budget warning threshold.
            int32 RTGeometryBudgetMB = 1024;
            if (bAdaptiveRayTracingBudget)
            {
                FTextureMemoryStats TexStats;
                RHIGetTextureMemoryStats(TexStats);
                if (TexStats.DedicatedVideoMemory > 0)
                {
                    const int64 DedicatedMB = TexStats.DedicatedVideoMemory / (1024LL * 1024LL);
                    RTGeometryBudgetMB = FMath::Clamp(static_cast<int32>(DedicatedMB / 6), 1024, 2048);
                }
            }
            SetRenderingOption(TEXT("r.RayTracing.Geometry.MemoryBudget"), RTGeometryBudgetMB);
            SetRenderingOption(TEXT("r.RayTracing.Streaming.MemoryBudget"), RTGeometryBudgetMB);
            SetRenderingOption(TEXT("r.RayTracing.Culling"), 3);
            SetRenderingOption(TEXT("r.RayTracing.Culling.Radius"), FMath::RoundToInt(NearRayTracingRange));
            SetRenderingFloatOption(TEXT("r.RayTracing.Culling.Angle"), BaseCullAngle);
            SetRenderingOption(TEXT("r.RayTracing.Geometry.InstancedStaticMeshes.CullClusterRadius"),
                FMath::RoundToInt(NearRayTracingRange));
            SetRenderingFloatOption(TEXT("r.RayTracing.Geometry.InstancedStaticMeshes.CullClusterMaxRadiusMultiplier"), 2.0f);
            SetRenderingOption(TEXT("r.RayTracing.Geometry.MaxBuiltPrimitivesPerFrame"),
                (ShadingQuality >= 3) ? 250000 : 150000);
            SetRenderingOption(TEXT("r.Lumen.HardwareRayTracing.MaxIterations"),
                (ShadingQuality >= 3) ? 8192 : 4096);
            const int32 EnableFarField = (ShadingQuality >= 3) ? 1 : 0;
            SetRenderingOption(TEXT("r.Lumen.Reflections.HardwareRayTracing.FarField"), EnableFarField);
            SetRenderingOption(TEXT("r.RayTracing.Shadows.EnableTwoSidedGeometry"), 1);
            SetRenderingOption(TEXT("r.RayTracing.Geometry.InstancedStaticMeshes.EvaluateWPO"), 0);
            SetRenderingOption(TEXT("r.RayTracing.Geometry.InstancedStaticMeshes.SimulationCount"), 0);
        }
    }

    if (IsValid(PostProcess))
    {
        FPostProcessSettings PPSettings = PostProcess->Settings;
        PPSettings.bOverride_BloomIntensity = true;
        PPSettings.BloomIntensity = BloomIntensity;
        PPSettings.bOverride_BloomThreshold = true;
        PPSettings.BloomThreshold = BloomThreshold;
        const bool bLowQualityPP = (ShadingQuality == 0 || !bEnableShadows || ShadowQuality == 0);
        PPSettings.bOverride_AmbientOcclusionIntensity = true;
        PPSettings.AmbientOcclusionIntensity = bLowQualityPP ? 0.0f : AmbientOcclusionIntensity;
        PPSettings.bOverride_MotionBlurAmount = true;
        PPSettings.MotionBlurAmount = FMath::IsFinite(MotionBlurAmount) ? FMath::Clamp(MotionBlurAmount, 0.0f, 1.0f) : 0.5f;
        PPSettings.bOverride_LensFlareIntensity = true;
        PPSettings.LensFlareIntensity = FMath::IsFinite(LensFlareIntensity) ? FMath::Clamp(LensFlareIntensity, 0.0f, 2.0f) : 0.0f;
        PPSettings.bOverride_VignetteIntensity = true;
        PPSettings.VignetteIntensity = FMath::IsFinite(VignetteIntensity) ? FMath::Clamp(VignetteIntensity, 0.0f, 1.0f) : 0.4f;
        PPSettings.bOverride_SceneFringeIntensity = true;
        PPSettings.SceneFringeIntensity = FMath::IsFinite(ChromaticAberrationIntensity) ? FMath::Clamp(ChromaticAberrationIntensity, 0.0f, 5.0f) : 0.0f;
        PPSettings.bOverride_FilmGrainIntensity = true;
        PPSettings.FilmGrainIntensity = FMath::IsFinite(FilmGrainIntensity) ? FMath::Clamp(FilmGrainIntensity, 0.0f, 1.0f) : 0.0f;

        const double SafeSat = FMath::IsFinite(ColorSaturation) ? FMath::Clamp(static_cast<double>(ColorSaturation), 0.0, 2.0) : 1.0;
        const double SafeCon = FMath::IsFinite(ColorContrast) ? FMath::Clamp(static_cast<double>(ColorContrast), 0.5, 2.0) : 1.0;
        const double SafeGam = FMath::IsFinite(ColorGamma) ? FMath::Clamp(static_cast<double>(ColorGamma), 0.5, 2.0) : 1.0;
        PPSettings.bOverride_ColorSaturation = true;
        PPSettings.ColorSaturation = FVector4(SafeSat, SafeSat, SafeSat, 1.0);
        PPSettings.bOverride_ColorContrast = true;
        PPSettings.ColorContrast = FVector4(SafeCon, SafeCon, SafeCon, 1.0);
        PPSettings.bOverride_ColorGamma = true;
        PPSettings.ColorGamma = FVector4(SafeGam, SafeGam, SafeGam, 1.0);
        PPSettings.bOverride_WhiteTemp = true;
        PPSettings.WhiteTemp = FMath::IsFinite(WhiteTemp) ? FMath::Clamp(WhiteTemp, 3000.0f, 10000.0f) : 6500.0f;

        // Exposure=-11 is the explicit Auto sentinel. Auto uses the cheaper Basic metering mode
        // (single downsampled luminance value) with an EV100 adaptation window wide enough for
        // interiors/daylight. Manual values lock Min/Max to the requested EV100 without changing
        // the rest of the post-process stack.
        const bool bAutoExposure = Exposure <= -10.5f;
        const float ManualExposureEV = FMath::Clamp(Exposure, -10.0f, 20.0f);
        PPSettings.bOverride_AutoExposureMethod = true;
        // Histogram metering prevents dark sky/night regions from over-pumping exposure and blowing
        // out Toon characters, Terrain surfaces, and Weather decals into clipped white bloom.
        PPSettings.AutoExposureMethod = EAutoExposureMethod::AEM_Histogram;
        PPSettings.bOverride_AutoExposureMinBrightness = true;
        PPSettings.bOverride_AutoExposureMaxBrightness = true;
        PPSettings.bOverride_AutoExposureSpeedUp = true;
        PPSettings.bOverride_AutoExposureSpeedDown = true;
        PPSettings.bOverride_HistogramLogMin = true;
        PPSettings.HistogramLogMin = -8.0f;
        PPSettings.bOverride_HistogramLogMax = true;
        PPSettings.HistogramLogMax = 14.0f;
        PPSettings.bOverride_AutoExposureLowPercent = true;
        PPSettings.AutoExposureLowPercent = 55.0f;
        PPSettings.bOverride_AutoExposureHighPercent = true;
        PPSettings.AutoExposureHighPercent = 92.0f;
        const float SafeSpeedUp = FMath::IsFinite(AutoExposureSpeedUp) ? FMath::Clamp(AutoExposureSpeedUp, 0.1f, 20.0f) : 3.0f;
        const float SafeSpeedDown = FMath::IsFinite(AutoExposureSpeedDown) ? FMath::Clamp(AutoExposureSpeedDown, 0.1f, 20.0f) : 1.5f;
        const float SafeExposureBias = FMath::IsFinite(AutoExposureBias) ? FMath::Clamp(AutoExposureBias, -4.0f, 4.0f) : 0.5f;
        PPSettings.bOverride_AutoExposureBias = true;
        PPSettings.AutoExposureBias = SafeExposureBias;
        PPSettings.bOverride_AutoExposureBiasCurve = true;
        PPSettings.AutoExposureBiasCurve = nullptr;

        if (bAutoExposure)
        {
            const float SafeMinEV = FMath::IsFinite(AutoExposureMinEV) ? FMath::Clamp(AutoExposureMinEV, -10.0f, 10.0f) : -5.0f;
            const float SafeMaxEV = FMath::IsFinite(AutoExposureMaxEV) ? FMath::Clamp(AutoExposureMaxEV, SafeMinEV, 20.0f) : FMath::Max(SafeMinEV, 13.0f);
            PPSettings.AutoExposureMinBrightness = SafeMinEV;
            PPSettings.AutoExposureMaxBrightness = SafeMaxEV;
            PPSettings.AutoExposureSpeedUp = SafeSpeedUp;
            PPSettings.AutoExposureSpeedDown = SafeSpeedDown;
        }
        else
        {
            PPSettings.AutoExposureMinBrightness = ManualExposureEV;
            PPSettings.AutoExposureMaxBrightness = ManualExposureEV;
            PPSettings.AutoExposureSpeedUp = SafeSpeedUp;
            PPSettings.AutoExposureSpeedDown = SafeSpeedDown;
        }

        PPSettings.bOverride_DynamicGlobalIlluminationMethod = true;
        PPSettings.bOverride_ReflectionMethod = true;
        PPSettings.DynamicGlobalIlluminationMethod = GetDynamicGlobalIlluminationMethod(DynamicGlobalIlluminationMethod);
        PPSettings.ReflectionMethod = GetReflectionMethod(ReflectionMethod);
        // Enable specular-based reflections (SSR / Lumen) across glossy & wet surfaces without
        // tracing rough/matte terrain or drying weather decals.
        PPSettings.bOverride_ScreenSpaceReflectionIntensity = true;
        PPSettings.ScreenSpaceReflectionIntensity = 100.0f;
        PPSettings.bOverride_ScreenSpaceReflectionQuality = true;
        PPSettings.ScreenSpaceReflectionQuality = bLowQualityPP ? 35.0f : 75.0f;
        PPSettings.bOverride_ScreenSpaceReflectionMaxRoughness = true;
        PPSettings.ScreenSpaceReflectionMaxRoughness = 0.45f;
        PPSettings.bOverride_LumenReflectionQuality = true;
        PPSettings.LumenReflectionQuality = bLowQualityPP ? 0.5f : 1.0f;
        PostProcess->Settings = PPSettings;
    }

    bool bKeysChanged = !bHasAppliedKeyMappings || LastAppliedKeyMappings.Num() != KeyMappings.Num();
    if (!bKeysChanged)
    {
        for (const TPair<FName, FName>& Pair : KeyMappings)
        {
            const FName* Prev = LastAppliedKeyMappings.Find(Pair.Key);
            if (!Prev || *Prev != Pair.Value) { bKeysChanged = true; break; }
        }
    }
    if (bKeysChanged && GEngine)
    {
        LastAppliedKeyMappings = KeyMappings;
        bHasAppliedKeyMappings = true;
        for (const FWorldContext& Context : GEngine->GetWorldContexts())
        {
            UWorld* World = Context.World();
            if (!IsValid(World) || !World->IsGameWorld()) continue;
            for (TActorIterator<APlayerCharacterController> It(World); It; ++It)
            {
                if (APlayerCharacterController* PC = *It; IsValid(PC) && PC->IsLocalController())
                {
                    PC->ApplyConfiguredInputMappingContexts();
                }
            }
        }
    }
}

EDynamicGlobalIlluminationMethod::Type UGameSettings::GetDynamicGlobalIlluminationMethod(const int &Value)
{
    switch(Value)
    {
        case 0:
            return EDynamicGlobalIlluminationMethod::Type::None;
        case 1:
            return EDynamicGlobalIlluminationMethod::Type::Lumen;
        case 2:
            return EDynamicGlobalIlluminationMethod::Type::ScreenSpace;
        case 3:
            return EDynamicGlobalIlluminationMethod::Type::Plugin;
        default:
            return EDynamicGlobalIlluminationMethod::Type::None;
    }
}

EReflectionMethod::Type UGameSettings::GetReflectionMethod(const int &Value)
{
    switch (Value)
    {
        case 0:
            return EReflectionMethod::Type::None;
        case 1:
            return EReflectionMethod::Type::Lumen;
        case 2:
            return EReflectionMethod::Type::ScreenSpace;
        default:
            return EReflectionMethod::Type::None;
    }
}

bool UGameSettings::IsDLSSSupported()
{
#if PLATFORM_ANDROID || PLATFORM_IOS || PLATFORM_MAC
    return false;
#else
    // 1. Prefer authoritative runtime reflection into NVIDIA's DLSSBlueprint plugin (zero hard dependency).
    if (UClass* DlssLibClass = FindFirstObject<UClass>(TEXT("DLSSLibrary"), EFindFirstObjectOptions::ExactClass))
    {
        if (UFunction* IsSupportedFn = DlssLibClass->FindFunctionByName(TEXT("IsDLSSSupported")))
        {
            if (IsSupportedFn->ParmsSize >= sizeof(bool) && IsSupportedFn->NumParms == 1)
            {
                struct FIsDLSSSupportedParams { bool ReturnValue = false; };
                FIsDLSSSupportedParams Params;
                DlssLibClass->GetDefaultObject()->ProcessEvent(IsSupportedFn, &Params);
                return Params.ReturnValue;
            }
        }
    }

    // 2. Fallback for headless/runtime DLSS plugin builds without DLSSBlueprint: require both
    //    NVIDIA RHI hardware and the DLSS plugin's registered NGX CVar.
    if (!IsRHIDeviceNVIDIA())
    {
        return false;
    }
    return FindCachedCVar(TEXT("r.NGX.DLSS.Enable")) != nullptr;
#endif
}

bool UGameSettings::IsDynamicResolutionSupported()
{
#if WITH_EDITOR || PLATFORM_MAC || PLATFORM_IOS || PLATFORM_ANDROID
    // Hardware GPU-timestamp Dynamic Resolution is unsupported in Editor PIE and macOS/mobile Metal RHIs.
    return false;
#else
    if (!GSupportsTimestampRenderQueries)
    {
        return false;
    }
    return FindCachedCVar(TEXT("r.DynamicRes.OperationMode")) != nullptr;
#endif
}


void UGameSettings::GetAvailableFullscreenResolutions(TArray<FIntPoint>& OutResolutions)
{
    OutResolutions.Reset();
    TSet<FIntPoint> Seen;

    FScreenResolutionArray Supported;
    if (RHIGetAvailableResolutions(Supported, true))
    {
        for (const FScreenResolutionRHI& Res : Supported)
        {
            if (Res.Width >= 640 && Res.Height >= 480)
            {
                const FIntPoint Pt(static_cast<int32>(Res.Width), static_cast<int32>(Res.Height));
                if (!Seen.Contains(Pt))
                {
                    Seen.Add(Pt);
                    OutResolutions.Add(Pt);
                }
            }
        }
    }

    if (OutResolutions.IsEmpty())
    {
        static const FIntPoint FallbackResolutions[] = {
            FIntPoint(3840, 2160),
            FIntPoint(2560, 1440),
            FIntPoint(1920, 1080),
            FIntPoint(1600, 900),
            FIntPoint(1280, 720)
        };
        for (const FIntPoint& Pt : FallbackResolutions)
        {
            OutResolutions.Add(Pt);
        }
    }

    OutResolutions.Sort([](const FIntPoint& A, const FIntPoint& B)
    {
        const int64 AreaA = static_cast<int64>(A.X) * static_cast<int64>(A.Y);
        const int64 AreaB = static_cast<int64>(B.X) * static_cast<int64>(B.Y);
        if (AreaA != AreaB) return AreaA > AreaB;
        return A.X > B.X;
    });
}

bool UGameSettings::SyncFullscreenFlagFromLiveWindow()
{
#if WITH_EDITOR
    if (GIsEditor) return false;
#endif
    if (IsRunningCommandlet() || !GEngine || !GEngine->GameViewport)
    {
        return false;
    }

    if (const TSharedPtr<SWindow> Window = GEngine->GameViewport->GetWindow(); Window.IsValid())
    {
        const bool bLiveFullscreen = Window->GetWindowMode() != EWindowMode::Windowed;
        if (bFullscreen != bLiveFullscreen)
        {
            bFullscreen = bLiveFullscreen;
            return true;
        }
    }
    return false;
}

bool UGameSettings::CaptureLiveWindowedSize()
{
#if WITH_EDITOR
    if (GIsEditor) return false;
#endif
    if (IsRunningCommandlet() || !GEngine || !GEngine->GameViewport)
    {
        return false;
    }

    const TSharedPtr<SWindow> Window = GEngine->GameViewport->GetWindow();
    if (!Window.IsValid() || Window->GetWindowMode() != EWindowMode::Windowed || Window->IsWindowMinimized())
    {
        return false;
    }

    const FVector2D ClientSize = Window->GetClientSizeInScreen();
    if (!FMath::IsFinite(ClientSize.X) || !FMath::IsFinite(ClientSize.Y))
    {
        return false;
    }

    const int32 LiveW = FMath::RoundToInt(ClientSize.X);
    const int32 LiveH = FMath::RoundToInt(ClientSize.Y);
    if (LiveW < 640 || LiveH < 480)
    {
        return false;
    }

    const int32 ClampedW = FMath::Clamp(LiveW, 640, 7680);
    const int32 ClampedH = FMath::Clamp(LiveH, 480, 4320);
    if (WindowedResolutionWidth != ClampedW || WindowedResolutionHeight != ClampedH)
    {
        WindowedResolutionWidth = ClampedW;
        WindowedResolutionHeight = ClampedH;
        return true;
    }
    return false;
}

void UGameSettings::ApplyDisplayModeSettings(const bool bForceApply)
{
#if WITH_EDITOR
    if (GIsEditor) return;
#endif
    if (IsRunningCommandlet() || !GEngine)
    {
        return;
    }

    // Never resize the swapchain before the initial RHI viewport has rendered a frame (prevents D3D12RHI null deref on Frame 0).
    if (GFrameCounter == 0
        || !IsValid(GEngine->GameViewport)
        || !GEngine->GameViewport->Viewport
        || GEngine->GameViewport->Viewport->GetSizeXY().X <= 0
        || GEngine->GameViewport->Viewport->GetSizeXY().Y <= 0)
    {
        return;
    }

    UGameUserSettings* Settings = GEngine->GetGameUserSettings();
    if (!IsValid(Settings))
    {
        return;
    }

    TSharedPtr<SWindow> LiveWindow;
    EWindowMode::Type LiveWindowMode = Settings->GetFullscreenMode();
    if (GEngine->GameViewport)
    {
        LiveWindow = GEngine->GameViewport->GetWindow();
        if (LiveWindow.IsValid())
        {
            LiveWindowMode = LiveWindow->GetWindowMode();
        }
    }

    // Preserve the user's current windowed size before transitioning to fullscreen.
    if (bFullscreen && LiveWindowMode == EWindowMode::Windowed)
    {
        CaptureLiveWindowedSize();
    }

    const bool bHasCustomFullscreenRes = (FullscreenResolutionWidth >= 640 && FullscreenResolutionHeight >= 480);
    const FIntPoint DesktopRes = Settings->GetDesktopResolution();
    const FIntPoint DesiredFullscreenRes = bHasCustomFullscreenRes
        ? FIntPoint(FullscreenResolutionWidth, FullscreenResolutionHeight)
        : DesktopRes;

    const bool bHasSavedWindowedRes = (WindowedResolutionWidth >= 640 && WindowedResolutionHeight >= 480);
    FIntPoint DesiredWindowedRes(WindowedResolutionWidth, WindowedResolutionHeight);
    if (bHasSavedWindowedRes && DesktopRes.X >= 640 && DesktopRes.Y >= 480)
    {
        DesiredWindowedRes.X = FMath::Clamp(DesiredWindowedRes.X, 640, DesktopRes.X);
        DesiredWindowedRes.Y = FMath::Clamp(DesiredWindowedRes.Y, 480, DesktopRes.Y);
    }

    const EWindowMode::Type DesiredWindowMode = !bFullscreen
        ? EWindowMode::Windowed
        : ((bHasCustomFullscreenRes && DesiredFullscreenRes != DesktopRes)
            ? EWindowMode::Fullscreen
            : EWindowMode::WindowedFullscreen);

    const FIntPoint CurrentRes = Settings->GetScreenResolution();
    const bool bModeDiffers = (LiveWindowMode != DesiredWindowMode) || (Settings->GetFullscreenMode() != DesiredWindowMode);
    const bool bFullscreenResDiffers = bFullscreen && DesiredFullscreenRes.X > 0 && DesiredFullscreenRes.Y > 0
        && CurrentRes != DesiredFullscreenRes;

    bool bWindowedResDiffers = false;
    if (!bFullscreen && bHasSavedWindowedRes)
    {
        if (LiveWindow.IsValid() && LiveWindowMode == EWindowMode::Windowed)
        {
            const FVector2D LiveClient = LiveWindow->GetClientSizeInScreen();
            bWindowedResDiffers = FMath::Abs(FMath::RoundToInt(LiveClient.X) - DesiredWindowedRes.X) > 2
                || FMath::Abs(FMath::RoundToInt(LiveClient.Y) - DesiredWindowedRes.Y) > 2;
        }
        else
        {
            bWindowedResDiffers = (CurrentRes != DesiredWindowedRes);
        }
    }

    if (!bForceApply && !bModeDiffers && !bFullscreenResDiffers && !bWindowedResDiffers)
    {
        return;
    }

    if (bFullscreen && DesiredFullscreenRes.X >= 640 && DesiredFullscreenRes.Y >= 480)
    {
        Settings->SetScreenResolution(DesiredFullscreenRes);
    }
    else if (!bFullscreen && bHasSavedWindowedRes)
    {
        Settings->SetScreenResolution(DesiredWindowedRes);
    }
    Settings->SetFullscreenMode(DesiredWindowMode);
    Settings->ApplyResolutionSettings(false);
    Settings->ConfirmVideoMode();
    Settings->SaveSettings();

    if (!bFullscreen && bHasSavedWindowedRes && GEngine->GameViewport)
    {
        if (const TSharedPtr<SWindow> WindowAfterApply = GEngine->GameViewport->GetWindow();
            WindowAfterApply.IsValid() && WindowAfterApply->GetWindowMode() == EWindowMode::Windowed)
        {
            const FVector2D AfterClient = WindowAfterApply->GetClientSizeInScreen();
            if (FMath::Abs(FMath::RoundToInt(AfterClient.X) - DesiredWindowedRes.X) > 2
                || FMath::Abs(FMath::RoundToInt(AfterClient.Y) - DesiredWindowedRes.Y) > 2)
            {
                WindowAfterApply->Resize(FVector2D(DesiredWindowedRes.X, DesiredWindowedRes.Y));
            }
        }
    }

    if (GEngine->GameViewport)
    {
        if (FSlateApplication::IsInitialized())
        {
            if (const TSharedPtr<SViewport> ViewportWidget = GEngine->GameViewport->GetGameViewportWidget();
                ViewportWidget.IsValid())
            {
                if (const TSharedPtr<SWindow> GameWindow = FSlateApplication::Get().FindWidgetWindow(ViewportWidget.ToSharedRef());
                    GameWindow.IsValid())
                {
                    GameWindow->BringToFront(false);
                }
            }
            FSlateApplication::Get().ReleaseAllPointerCapture();
            FSlateApplication::Get().QueryCursor();
        }
        if (UGameSystemViewportClient* SystemViewport = Cast<UGameSystemViewportClient>(GEngine->GameViewport))
        {
            SystemViewport->ReassertVisibleCursorIfNeeded();
        }
    }
}
