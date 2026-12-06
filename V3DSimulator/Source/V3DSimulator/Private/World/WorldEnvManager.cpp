// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file WorldEnvManager.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "World/WorldEnvManager.h"
#include "World/PhysicalMaterialProfile.h"
#include <cmath>

namespace V3DUnderwaterRender
{
    inline bool SuppressScreenShafts(bool OceanActive, bool MaterialReady,
        double CameraZ, double WaterZ, bool PreviouslyUnderwater)
    {
        if (!OceanActive || !MaterialReady || !std::isfinite(CameraZ) || !std::isfinite(WaterZ)) return false;
        // Ten-centimetre hysteresis avoids toggling render state repeatedly along the waterline.
        return CameraZ - WaterZ < (PreviouslyUnderwater ? 5.0 : -5.0);
    }

    // Underwater volumetric light shafts and caustics follow the user's bUnderwaterShafts toggle
    // across all quality presets (Low/Medium/High/Epic).
    inline bool AllowUnderwaterShafts(int /*EffectsQuality*/, int /*PostProcessingQuality*/)
    {
        return true;
    }
}
#include "World/UnderwaterShaftOcclusionComponent.h"
#include "World/WaterActor.h"
#include "World/WaterQuerySubsystem.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Camera/PlayerCameraManager.h"
#include "Kismet/GameplayStatics.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/Character.h"
#include "Components/CapsuleComponent.h"
#include "Model/DynamicActor.h"
#include "Vehicle/VehiclePawn.h"

#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/DecalComponent.h"
#include "Engine/Texture2D.h"
#include "RHI.h"
#include "RHIStats.h"
#include "RenderUtils.h"
#include "UObject/ConstructorHelpers.h"
#include "Components/PostProcessComponent.h"
#include "Components/SceneComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "Engine/AssetManager.h"
#include "Engine/StreamableManager.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Engine/GameInstance.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "Setting/GameSettings.h"
#include "System/GameManagerSubSystem.h"
#include "System/V3DSimulatorGameInstance.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/GameUpdateSubSystem.h"
#include "HAL/IConsoleManager.h"
#include "TimerManager.h"
#include "World/WorldData.h"
#include "World/WorldEnvironmentSubsystem.h"
#include "Weather/WeatherSubsystem.h"

namespace WorldEnvParamNames
{
    FORCEINLINE const FName& Param_Albedo() { static const FName Name(TEXT("Albedo")); return Name; }
    FORCEINLINE const FName& Param_CloudColor() { static const FName Name(TEXT("CloudColor")); return Name; }
    FORCEINLINE const FName& Param_CloudCoverage() { static const FName Name(TEXT("CloudCoverage")); return Name; }
    FORCEINLINE const FName& Param_CloudDensity() { static const FName Name(TEXT("CloudDensity")); return Name; }
    FORCEINLINE const FName& Param_CloudOpacity() { static const FName Name(TEXT("CloudOpacity")); return Name; }
    FORCEINLINE const FName& Param_Cloud_GlobalCoverage() { static const FName Name(TEXT("Cloud_GlobalCoverage")); return Name; }
    FORCEINLINE const FName& Param_Coverage() { static const FName Name(TEXT("Coverage")); return Name; }
    FORCEINLINE const FName& Param_Density() { static const FName Name(TEXT("Density")); return Name; }
    FORCEINLINE const FName& Param_DistanceFogColor() { static const FName Name(TEXT("DistanceFogColor")); return Name; }
    FORCEINLINE const FName& Param_DistanceFogRange() { static const FName Name(TEXT("DistanceFogRange")); return Name; }
    FORCEINLINE const FName& Param_DistortionIntensity() { static const FName Name(TEXT("DistortionIntensity")); return Name; }
    FORCEINLINE const FName& Param_ExtinctionScale() { static const FName Name(TEXT("ExtinctionScale")); return Name; }
    FORCEINLINE const FName& Param_MaxRenderDistance() { static const FName Name(TEXT("MaxRenderDistance")); return Name; }
    FORCEINLINE const FName& Param_MoonIntensity() { static const FName Name(TEXT("MoonIntensity")); return Name; }
    FORCEINLINE const FName& Param_MoonSize() { static const FName Name(TEXT("MoonSize")); return Name; }
    FORCEINLINE const FName& Param_MoonVisibility() { static const FName Name(TEXT("MoonVisibility")); return Name; }
    FORCEINLINE const FName& Param_Opacity() { static const FName Name(TEXT("Opacity")); return Name; }
    FORCEINLINE const FName& Param_ShaftColor() { static const FName Name(TEXT("ShaftColor")); return Name; }
    FORCEINLINE const FName& Param_StarIntensity() { static const FName Name(TEXT("StarIntensity")); return Name; }
    FORCEINLINE const FName& Param_StormCloud() { static const FName Name(TEXT("StormCloud")); return Name; }
    FORCEINLINE const FName& Param_SunAngularRadius() { static const FName Name(TEXT("SunAngularRadius")); return Name; }
    FORCEINLINE const FName& Param_SunVisibility() { static const FName Name(TEXT("SunVisibility")); return Name; }
    FORCEINLINE const FName& Param_Tint() { static const FName Name(TEXT("Tint")); return Name; }
    FORCEINLINE const FName& Param_UWShadowFar() { static const FName Name(TEXT("UWShadowFar")); return Name; }
    FORCEINLINE const FName& Param_UWShadowNear() { static const FName Name(TEXT("UWShadowNear")); return Name; }
    FORCEINLINE const FName& Param_UWShadowNearOrigin() { static const FName Name(TEXT("UWShadowNearOrigin")); return Name; }
    FORCEINLINE const FName& Param_WaterLevel() { static const FName Name(TEXT("WaterLevel")); return Name; }
    FORCEINLINE const FName& Param_WaterParams() { static const FName Name(TEXT("WaterParams")); return Name; }
    FORCEINLINE const FName& Param_WeatherCoverage() { static const FName Name(TEXT("WeatherCoverage")); return Name; }
    FORCEINLINE const FName& Param_WeatherFeatureFlags() { static const FName Name(TEXT("WeatherFeatureFlags")); return Name; }
    FORCEINLINE const FName& Param_WindSpeed() { static const FName Name(TEXT("WindSpeed")); return Name; }
}


namespace WorldEnvManagerPrivate
{
    void ConfigureLightShadows(UDirectionalLightComponent* Light)
    {
        if (!IsValid(Light)) return;
        Light->SetCastShadows(true);
        if (!Light->CastDynamicShadows)
        {
            Light->CastDynamicShadows = true;
            Light->MarkRenderStateDirty();
        }
        Light->SetCastRaytracedShadows(ECastRayTracedShadow::UseProjectSetting);
    }

    struct FSkyLightRotations
    {
        FRotator Sun = FRotator::ZeroRotator;
        FRotator Moon = FRotator::ZeroRotator;
    };

    /**
     * Calculates a guarded solar direction directly from immutable values already read on the
     * game thread. Returns the DirectionalLight propagation rotation (Forward = -ToSun),
     * so positive solar altitude yields a downward-shining light (negative Pitch) and
     * SkyAtmosphere / underwater shafts (-Sun->GetForwardVector()) align with the actual sun.
     */
    FRotator CalculateSunRotation(const UWorldData* WorldData)
    {
        if (!IsValid(WorldData)
            || !FMath::IsFinite(WorldData->WorldTime)
            || !FMath::IsFinite(WorldData->OneDayTime)
            || !FMath::IsFinite(WorldData->OneYearDays)
            || !FMath::IsFinite(WorldData->AxialTilt)
            || !FMath::IsFinite(WorldData->Latitude)
            || !FMath::IsFinite(WorldData->Longitude)
            || WorldData->OneDayTime <= UE_SMALL_NUMBER
            || WorldData->OneYearDays <= UE_SMALL_NUMBER)
        {
            return FRotator(-35.0f, -30.0f, 0.0f);
        }

        float TotalSeconds = FMath::Fmod(
            WorldData->WorldTime, WorldData->OneDayTime);
        if (TotalSeconds < 0.0f)
        {
            TotalSeconds += WorldData->OneDayTime;
        }

        double DayOfYear = FMath::Fmod(
            static_cast<double>(WorldData->WorldTime)
                / static_cast<double>(WorldData->OneDayTime),
            static_cast<double>(WorldData->OneYearDays));
        if (DayOfYear < 0.0)
        {
            DayOfYear += WorldData->OneYearDays;
        }
        const float AxialTiltRadians = (UE_DOUBLE_PI / 180.0) * WorldData->AxialTilt;
        const float LatitudeRadians = (UE_DOUBLE_PI / 180.0) * WorldData->Latitude;
        const float SunDeclination = AxialTiltRadians * FMath::Sin(
            2.0 * UE_DOUBLE_PI * (DayOfYear / WorldData->OneYearDays));
        const float TimeInHours =
            (TotalSeconds / WorldData->OneDayTime) * 24.0f;
        // WorldTime is the world's local solar clock. Longitude rotates the compass orientation
        // below; multiplying longitude by 15 here previously pushed the default sun below the
        // horizon even at noon and made a healthy procedural atmosphere look unrendered.
        const float HourAngle = 15.0f * (TimeInHours - 12.0f);
        const float HourAngleRadians = (UE_DOUBLE_PI / 180.0) * HourAngle;

        const float Altitude = FMath::Asin(FMath::Clamp(
            FMath::Sin(LatitudeRadians) * FMath::Sin(SunDeclination)
                + FMath::Cos(LatitudeRadians) * FMath::Cos(SunDeclination)
                    * FMath::Cos(HourAngleRadians),
            -1.0f,
            1.0f));
        const float Azimuth = FMath::Atan2(
            -FMath::Cos(SunDeclination) * FMath::Sin(HourAngleRadians),
            FMath::Cos(LatitudeRadians) * FMath::Sin(SunDeclination)
                - FMath::Sin(LatitudeRadians) * FMath::Cos(SunDeclination)
                    * FMath::Cos(HourAngleRadians));
        const float OrientedAzimuth = Azimuth + (UE_DOUBLE_PI / 180.0) * WorldData->Longitude;

        // Vector from observer TOWARD the sun in the sky (+Z when Altitude > 0).
        const FVector ToSunDirection(
            FMath::Cos(Altitude) * FMath::Cos(OrientedAzimuth),
            FMath::Cos(Altitude) * FMath::Sin(OrientedAzimuth),
            FMath::Sin(Altitude));
        if (ToSunDirection.IsNearlyZero())
        {
            return FRotator(-35.0f, -30.0f, 0.0f);
        }

        // Unreal DirectionalLight Forward (+X) is the direction light rays TRAVEL (from sun to ground).
        const FVector LightPropagationDir = (-ToSunDirection).GetSafeNormal();
        FRotator Rotation =
            FRotationMatrix::MakeFromX(LightPropagationDir).Rotator();
        Rotation.Normalize();
        return Rotation;
    }

    FSkyLightRotations CalculateLightRotations(const UWorldData* WorldData)
    {
        FSkyLightRotations Result;
        Result.Sun = CalculateSunRotation(WorldData);
        Result.Moon = FRotator(
            -Result.Sun.Pitch,
            Result.Sun.Yaw + 180.0f,
            -Result.Sun.Roll);
        Result.Moon.Normalize();
        return Result;
    }
}

AWorldEnvManager::AWorldEnvManager()
{
    Tags.AddUnique(TEXT("WeatherIgnoreRoof"));
    RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
    RootComponent->SetMobility(EComponentMobility::Movable);

    Sun = CreateDefaultSubobject<UDirectionalLightComponent>(TEXT("Sun"));
    Sun->SetupAttachment(RootComponent);
    Sun->SetMobility(EComponentMobility::Movable);
    WorldEnvManagerPrivate::ConfigureLightShadows(Sun);
    // SkyAtmosphere ignores an ordinary directional light when generating the sun disk and
    // aerial perspective. Explicitly reserve atmosphere-light slot zero for the sun.
    Sun->SetAtmosphereSunLight(true);
    Sun->SetAtmosphereSunLightIndex(0);
    Sun->bUseTemperature = true;
    Sun->SetEnableLightShaftOcclusion(true);
    Sun->SetEnableLightShaftBloom(true);
    Sun->SetBloomScale(0.0001f);
    Sun->SetIntensity(20.0f);
    Sun->SetLightSourceAngle(V3DPhysicalMaterial::CelestialDiameterDegrees);
    Sun->SetTemperature(5700.0f);
    Sun->SetVolumetricScatteringIntensity(2.5f);
    Sun->bCastShadowsOnClouds = true;
    Sun->bCastShadowsOnAtmosphere = true;
    Sun->SetRelativeRotation(FRotator(-35.0f, -30.0f, 0.0f));

    Moon = CreateDefaultSubobject<UDirectionalLightComponent>(TEXT("Moon"));
    Moon->SetupAttachment(RootComponent);
    Moon->SetMobility(EComponentMobility::Movable);
    WorldEnvManagerPrivate::ConfigureLightShadows(Moon);
    // Slot one lights the atmosphere/scene. The textured sky disk receives the explicit
    // direction below, independently of shader light-index conventions.
    Moon->SetAtmosphereSunLight(true);
    Moon->SetAtmosphereSunLightIndex(1);
    Moon->SetAtmosphereSunDiskColorScale(FLinearColor::Black);
    Moon->SetIntensity(0.005f);
    Moon->SetLightSourceAngle(V3DPhysicalMaterial::MoonDiameterDegrees);
    Moon->SetUseTemperature(true);
    Moon->SetTemperature(6500.0f);
    Moon->SetEnableLightShaftOcclusion(false);
    Moon->SetEnableLightShaftBloom(false);
    Moon->SetBloomScale(0.0f);
    Moon->SetVolumetricScatteringIntensity(0.10f);
    Moon->bCastShadowsOnClouds = true;
    Moon->bCastShadowsOnAtmosphere = false;
    Moon->SetForwardShadingPriority(1);
    Moon->SetRelativeRotation(FRotator(35.0f, 150.0f, 0.0f));

    UnderwaterShaftOcclusion = CreateDefaultSubobject<UUnderwaterShaftOcclusionComponent>(TEXT("UnderwaterShaftOcclusion"));

    PostProcess = CreateDefaultSubobject<UPostProcessComponent>(TEXT("PostProcess"));
    PostProcess->SetupAttachment(RootComponent);
    PostProcess->bUnbound = true;

    // Camera-following deferred decal projecting shaft-matched caustics onto submerged ocean surfaces.
    OceanCausticsDecal = CreateDefaultSubobject<UDecalComponent>(TEXT("OceanCausticsDecal"));
    OceanCausticsDecal->SetupAttachment(RootComponent);
    OceanCausticsDecal->SetRelativeRotation(FRotator(-90.0f, 0.0f, 0.0f));
    OceanCausticsDecal->DecalSize = FVector(4000.0f, 10000.0f, 10000.0f);
    OceanCausticsDecal->SortOrder = 1;
    OceanCausticsDecal->FadeScreenSize = 0.0f;
    OceanCausticsDecal->DetailMode = DM_Low;
    OceanCausticsDecal->SetVisibility(false, true);
    OceanCausticsDecal->SetHiddenInGame(true, true);

    SkyAtmosphere = CreateDefaultSubobject<USkyAtmosphereComponent>(TEXT("SkyAtmosphere"));
    SkyAtmosphere->SetupAttachment(RootComponent);
    SkyAtmosphere->SetMobility(EComponentMobility::Movable);
    SkyAtmosphere->SetGroundAlbedo(FColor::White);
    SkyAtmosphere->SetAtmosphereHeight(200.0f);
    SkyAtmosphere->SetMultiScatteringFactor(1.0f);
    SkyAtmosphere->SetRayleighScattering(FLinearColor(0.0058f, 0.0180f, 0.0331f));
    SkyAtmosphere->SetRayleighScatteringScale(0.35f);
    SkyAtmosphere->SetRayleighExponentialDistribution (8.0f);
    SkyAtmosphere->SetMieScatteringScale(0.012f);
    SkyAtmosphere->SetMieAbsorption(FLinearColor(0.00044f, 0.00044f, 0.00044f));
    SkyAtmosphere->SetMieAbsorptionScale(0.0004f);
    SkyAtmosphere->SetMieAnisotropy(0.85f);
    SkyAtmosphere->SetSkyLuminanceFactor(FLinearColor(1.0f, 1.0f, 1.0f));

    // Keep the original named component so existing Blueprint defaults retain their SM_Skybox
    // assignment after recompilation. No hard-coded content path is used by native code.
    Skybox = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("Skybox"));
    Skybox->SetupAttachment(RootComponent);
    Skybox->SetWorldScale3D(FVector(8192.0f, 8192.0f, 8192.0f));
    Skybox->SetEnableGravity(false);
    Skybox->SetCastShadow(false);
    Skybox->SetVisibleInRayTracing(false);
    Skybox->SetCollisionEnabled(ECollisionEnabled::NoCollision);

    SkyLight = CreateDefaultSubobject<USkyLightComponent>(TEXT("SkyLight"));
    SkyLight->SetupAttachment(RootComponent);
    SkyLight->SetMobility(EComponentMobility::Movable);
    SkyLight->SetRealTimeCapture(true);
    SkyLight->bLowerHemisphereIsBlack = false;
    SkyLight->SetLowerHemisphereColor(FLinearColor(0.08f, 0.09f, 0.11f, 1.0f));
    SkyLight->SetIntensity(0.5f);
    SkyLight->SetCastDeepShadow(true);
    SkyLight->bTransmission = true;
    SkyLight->bAffectTranslucentLighting = true;
}

void AWorldEnvManager::BeginPlay()
{
    Super::BeginPlay();
    SyncRainRippleMPC();
    // Reapply after Blueprint defaults/construction scripts have been loaded.
    WorldEnvManagerPrivate::ConfigureLightShadows(Sun);
    WorldEnvManagerPrivate::ConfigureLightShadows(Moon);
    if (IsValid(Skybox))
    {
        Skybox->SetCastShadow(false);
        Skybox->SetVisibleInRayTracing(false);
        Skybox->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    }

    SubSystem = UGameManagerSubSystem::GetSubSystem(this);
    if (UGameManagerSubSystem* GameManager = SubSystem.Get())
    {
        // This is the one project-wide post-process component. GameSettings and the unified
        // cel/ocean material both target this component rather than maintaining parallel PP actors.
        GameManager->SetPostProcess(PostProcess);
    }

    PrepareForWorldLoading();

    // Start package I/O before settings/world initialization so shader/sky asset loading overlaps
    // the remaining startup work instead of sitting behind it on the critical path.
    QueueEnvironmentAssetLoad();
    ConfigureRenderingSettings();

    // Placed WorldEnvManager actors can begin rendering once GameManagerSubSystem has already loaded world data.
    if (UGameManagerSubSystem* GameManager = SubSystem.Get(); IsValid(GameManager) && IsValid(GameManager->GetWorldData()))
    {
        InitializeRendering(GameManager->GetWorldData());
    }
}

void AWorldEnvManager::PrepareForWorldLoading()
{
    if (!ensureMsgf(IsInGameThread(),
            TEXT("AWorldEnvManager::PrepareForWorldLoading must run on the game thread")))
    {
        return;
    }

    // The procedural atmosphere is the loading-state sky as well as the normal runtime sky. It
    // must not wait for project.json or the dynamic .dat state to become available.
    SetActorHiddenInGame(false);
    EnsureCoreSkyVisible();
    EnsureSkyMaterialInstances();
}

void AWorldEnvManager::EnsureCoreSkyVisible()
{
    const auto EnableSceneComponent = [](USceneComponent* Component)
    {
        if (!IsValid(Component))
        {
            return;
        }

        // Blueprint subclasses may have serialized a disabled/hidden component. Restore the
        // native rendering contract every time this actor is adopted for a new world session.
        Component->SetActive(true, true);
        Component->SetVisibility(true, true);
        Component->SetHiddenInGame(false, true);
        Component->MarkRenderStateDirty();
    };

    EnableSceneComponent(SkyAtmosphere);
    EnableSceneComponent(Skybox);
    EnableSceneComponent(Sun);
    EnableSceneComponent(Moon);
    EnableSceneComponent(SkyLight);
    EnableSceneComponent(PostProcess);

    if (IsValid(Sun))
    {
        Sun->SetAtmosphereSunLight(true);
        Sun->SetAtmosphereSunLightIndex(0);
        Sun->SetLightSourceAngle(GetEffectiveSunAngularRadius() * (360.f / PI));
        if (!bRenderingActive)
        {
            Sun->SetIntensity(20.0f);
            Sun->SetRelativeRotation(FRotator(-35.0f, -30.0f, 0.0f));
        }
    }
    if (IsValid(Moon))
    {
        Moon->SetAtmosphereSunLight(true);
        Moon->SetAtmosphereSunLightIndex(1);
        Moon->SetLightSourceAngle(GetEffectiveMoonAngularRadius() * (360.f / PI));
        Moon->SetAtmosphereSunDiskColorScale(FLinearColor::Black);
        Moon->SetEnableLightShaftOcclusion(false);
        Moon->SetEnableLightShaftBloom(false);
        Moon->SetBloomScale(0.0f);
        Moon->SetVolumetricScatteringIntensity(0.10f);
        if (!bRenderingActive)
        {
            Moon->SetIntensity(0.005f);
            Moon->SetRelativeRotation(FRotator(35.0f, 150.0f, 0.0f));
        }
    }
    if (IsValid(SkyLight))
    {
        // A movable real-time skylight captures both the procedural fallback atmosphere and the
        // optional authored SM_Skybox dome without requiring a separate cooked cube map.
        SkyLight->SetRealTimeCapture(true);
        SkyLight->bLowerHemisphereIsBlack = false;
        SkyLight->SetLowerHemisphereColor(FLinearColor(0.08f, 0.09f, 0.11f, 1.0f));
        if (!bRenderingActive)
        {
            SkyLight->SetIntensity(0.5f);
        }
        SkyLight->RecaptureSky();
    }
}

void AWorldEnvManager::QueueEnvironmentAssetLoad()
{
    check(IsInGameThread());

    UV3DSimulatorAssetRegistry* Registry =
        UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    if (!IsValid(Registry))
    {
        return;
    }

    TArray<FSoftObjectPath> AssetsToLoad;
    AssetsToLoad.Reserve(6);
    const auto AddSoftPath = [&AssetsToLoad](const FSoftObjectPath& Path)
    {
        if (Path.IsValid())
        {
            AssetsToLoad.AddUnique(Path);
        }
    };

    AddSoftPath(Registry->CloudMaterial.ToSoftObjectPath());
    AddSoftPath(Registry->SkyboxMesh.ToSoftObjectPath());
    AddSoftPath(Registry->OceanPostProcessMaterial.ToSoftObjectPath());
    AddSoftPath(Registry->DistanceFogPostProcessMaterial.ToSoftObjectPath());
    AddSoftPath(Registry->WaterDecalMaterial.ToSoftObjectPath());
    AddSoftPath(Registry->ShaderLibraryMPC.ToSoftObjectPath());

    if (AssetsToLoad.IsEmpty())
    {
        HandleEnvironmentAssetsReady();
        return;
    }

    EnvironmentAssetLoadHandle = UAssetManager::GetStreamableManager().RequestAsyncLoad(
        AssetsToLoad,
        FStreamableDelegate::CreateUObject(this, &AWorldEnvManager::HandleEnvironmentAssetsReady));

    if (!EnvironmentAssetLoadHandle.IsValid())
    {
        // RequestAsyncLoad can fail during teardown. Do not fall back to blocking loads here:
        // the procedural atmosphere remains a valid dependency-free fallback.
        UE_LOG(LogTemp, Warning,
            TEXT("WorldEnvManager could not queue environment shader assets for async loading."));
    }
}

void AWorldEnvManager::HandleEnvironmentAssetsReady()
{
    check(IsInGameThread());

    UV3DSimulatorAssetRegistry* Registry =
        UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    if (!IsValid(Registry))
    {
        EnvironmentAssetLoadHandle.Reset();
        return;
    }

    if (!Registry->CloudMaterial.IsNull())
    {
        CloudMaterial = Registry->CloudMaterial.Get();
    }

    if (IsValid(Skybox) && !Registry->SkyboxMesh.IsNull())
    {
        if (UStaticMesh* LoadedSkybox = Registry->SkyboxMesh.Get())
        {
            Skybox->SetStaticMesh(LoadedSkybox);
            EnsureSkyMaterialInstances();
        }
    }

    if (IsValid(PostProcess))
    {
        PostProcess->Settings.WeightedBlendables.Array.Reset();
    }
    if (IsValid(Registry->OceanPostProcessMaterial.Get()))
    {
        OceanPostProcessMaterial = UMaterialInstanceDynamic::Create(Registry->OceanPostProcessMaterial.Get(), this);
        LastAppliedWaterSunElevation = -999.0f;
        if (IsValid(PostProcess) && IsValid(OceanPostProcessMaterial))
        {
            // The underwater-only material has no cel shading or stencil dependency.
            PostProcess->AddOrUpdateBlendable(OceanPostProcessMaterial, 1.0f);
        }
    }
    EnsureDistanceFogPostProcessMaterial();

    if (!Registry->ShaderLibraryMPC.IsNull())
    {
        ShaderLibraryMPC = Registry->ShaderLibraryMPC.Get();
        LastAppliedSkyboxCloudEnabled = -1.f;
        LastAppliedSkyboxCloudDensity = -1.f;
        LastAppliedSkyboxCloudSpeed = -1.f;
    }

    // Components/UProperties above now own strong references to every asset we need. Releasing the
    // streamable handle here cannot make the just-loaded shader assets disappear at the next GC.
    EnvironmentAssetLoadHandle.Reset();

    ApplyCloudSettings();
    RefreshShaderLibraryParameters();
    if (IsValid(Sun))
    {
        const float SunElevationSin = FMath::Clamp(static_cast<float>(-Sun->GetForwardVector().Z), -1.0f, 1.0f);
        UpdatePhysicalUnderwaterColors(SunElevationSin, true);
    }
}

void AWorldEnvManager::EnsureDistanceFogPostProcessMaterial()
{
    check(IsInGameThread());
    if (!IsValid(PostProcess))
    {
        return;
    }

    UV3DSimulatorAssetRegistry* Registry =
        UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    if (!IsValid(Registry) || Registry->DistanceFogPostProcessMaterial.IsNull())
    {
        return;
    }

    UMaterialInterface* BaseFogPP = Registry->DistanceFogPostProcessMaterial.Get();
    if (!IsValid(BaseFogPP) && !EnvironmentAssetLoadHandle.IsValid())
    {
        BaseFogPP = Registry->ResolveDistanceFogPostProcessMaterial();
    }
    if (!IsValid(BaseFogPP))
    {
        return;
    }

    if (!IsValid(DistanceFogPostProcessMaterial) || DistanceFogPostProcessMaterial->Parent != BaseFogPP)
    {
        DistanceFogPostProcessMaterial = UMaterialInstanceDynamic::Create(BaseFogPP, this);
    }
    if (IsValid(DistanceFogPostProcessMaterial))
    {
        PostProcess->AddOrUpdateBlendable(DistanceFogPostProcessMaterial, 1.0f);
    }
}

void AWorldEnvManager::UpdateDistanceFogPostProcessParameters(const float MaxDistanceCm)
{
    const float SafeMaxDist = FMath::IsFinite(MaxDistanceCm) && MaxDistanceCm > 1000.0f
        ? MaxDistanceCm : 51200.0f;

    float StartFraction = 0.72f;
    float FogExponent = 1.6f;
    if (const UV3DSimulatorAssetRegistry* Registry =
        UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
    {
        StartFraction = FMath::Clamp(Registry->DistanceFogStartFraction, 0.1f, 0.95f);
        FogExponent = FMath::Clamp(Registry->DistanceFogExponent, 0.25f, 6.0f);
    }

    const float FogStartCm = SafeMaxDist * StartFraction;
    const float FogEndCm = FMath::Max(SafeMaxDist * 0.96f, FogStartCm + 1.0f);
    const FLinearColor FogRangeParam(SafeMaxDist, FogStartCm, FogEndCm, FogExponent);

    // Ensure the skybox dome encloses the extended ocean (diagonal 1.91 * SafeMaxDist) and stays strictly
    // beyond PostProcess.ush's SkyDepthThreshold (max(1900000, SafeMaxDist * 2.25)) so distant water is never
    // misclassified as sky and skybox pixels are always classified cleanly.
    if (IsValid(Skybox))
    {
        if (const UStaticMesh* SkyMesh = Skybox->GetStaticMesh(); IsValid(SkyMesh))
        {
            const float BaseRadius = SkyMesh->GetBounds().SphereRadius;
            if (FMath::IsFinite(BaseRadius) && BaseRadius > 1.0f)
            {
                const float TargetSkyRadiusCm = FMath::Max(SafeMaxDist * 2.6f, 2200000.0f);
                const float RequiredScale = FMath::Clamp(TargetSkyRadiusCm / BaseRadius, 1.0f, 1000000.0f);
                const FVector CurrentScale = Skybox->GetComponentScale();
                if (!FMath::IsNearlyEqual(static_cast<float>(CurrentScale.X), RequiredScale, 1.0f))
                {
                    Skybox->SetWorldScale3D(FVector(RequiredScale));
                }
            }
        }
    }

    // Push DistanceFogRange (R=MaxDistCm, G=StartCm, B=EndCm, A=Exponent) and DistanceFogColor to MPC_ShaderLibrary.
    if (UMaterialParameterCollectionInstance* MPCInst = ResolveShaderLibraryMPCInstance())
    {
        MPCInst->SetVectorParameterValue(WorldEnvParamNames::Param_DistanceFogRange(), FogRangeParam);
        MPCInst->SetVectorParameterValue(WorldEnvParamNames::Param_DistanceFogColor(), LastDistanceFogColor);
    }

    if (IsValid(DistanceFogPostProcessMaterial))
    {
        DistanceFogPostProcessMaterial->SetVectorParameterValue(WorldEnvParamNames::Param_DistanceFogRange(), FogRangeParam);
        DistanceFogPostProcessMaterial->SetVectorParameterValue(WorldEnvParamNames::Param_DistanceFogColor(), LastDistanceFogColor);

        if (IsValid(PostProcess))
        {
            PostProcess->AddOrUpdateBlendable(DistanceFogPostProcessMaterial, bRenderingActive ? 1.0f : 0.0f);
        }
    }
}

void AWorldEnvManager::RefreshShaderLibraryParameters()
{
    check(IsInGameThread());

    UpdateUnderwaterLightShafts();
    const bool bOceanEnabled = IsValid(Data) && Data->bOcean && bRenderingActive;
    const float OceanHeight = bOceanEnabled && FMath::IsFinite(Data->OceanHeightCm)
        ? static_cast<float>(Data->OceanHeightCm) : 0.0f;
    if (IsValid(OceanPostProcessMaterial) && IsValid(PostProcess))
    {
        OceanPostProcessMaterial->SetScalarParameterValue(WorldEnvParamNames::Param_WaterLevel(), OceanHeight);
        const APlayerCameraManager* RefreshCam = bOceanEnabled ? UGameplayStatics::GetPlayerCameraManager(this, 0) : nullptr;
        const bool bEnableUnderwaterPP = bOceanEnabled
            && IsValid(RefreshCam)
            && (RefreshCam->GetCameraLocation().Z <= static_cast<double>(OceanHeight) + 150.0);
        PostProcess->AddOrUpdateBlendable(OceanPostProcessMaterial, bEnableUnderwaterPP ? 1.0f : 0.0f);
    }
    if (IsValid(OceanCausticsDecal))
    {
        const UV3DSimulatorAssetRegistry* CausticsRegistry =
            UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
        if (bOceanEnabled)
        {
            UMaterialInterface* BaseCaustics = CausticsRegistry
                ? CausticsRegistry->ResolveWaterDecalMaterial() : nullptr;
            if (IsValid(BaseCaustics)
                && (!IsValid(OceanCausticsDecalMaterial) || OceanCausticsDecalMaterial->Parent != BaseCaustics))
            {
                if (IsValid(OceanCausticsDecalMaterial) && IsValid(UnderwaterShaftOcclusion))
                {
                    UnderwaterShaftOcclusion->UnregisterExtraTargetMaterial(OceanCausticsDecalMaterial);
                }
                OceanCausticsDecalMaterial = UMaterialInstanceDynamic::Create(BaseCaustics, this);
                if (IsValid(OceanCausticsDecalMaterial))
                {
                    OceanCausticsDecalMaterial->SetVectorParameterValue(WorldEnvParamNames::Param_UWShadowNearOrigin(), FLinearColor::Transparent);
                    if (UTexture2D* FallbackTex = CausticsRegistry ? CausticsRegistry->ResolveFallbackWhiteTexture() : nullptr)
                    {
                        OceanCausticsDecalMaterial->SetTextureParameterValue(WorldEnvParamNames::Param_UWShadowNear(), FallbackTex);
                        OceanCausticsDecalMaterial->SetTextureParameterValue(WorldEnvParamNames::Param_UWShadowFar(), FallbackTex);
                    }
                    OceanCausticsDecal->SetDecalMaterial(OceanCausticsDecalMaterial);
                    if (IsValid(UnderwaterShaftOcclusion))
                    {
                        UnderwaterShaftOcclusion->RegisterExtraTargetMaterial(OceanCausticsDecalMaterial);
                    }
                }
            }
        }
        bool bAllowCausticsByShafts = true;
        if (UGameManagerSubSystem* GameManager = SubSystem.Get())
        {
            if (const UGameSettings* Settings = GameManager->GetGameSettings())
            {
                bAllowCausticsByShafts = Settings->bUnderwaterShafts
                    && V3DUnderwaterRender::AllowUnderwaterShafts(Settings->EffectsQuality, Settings->PostProcessingQuality);
            }
        }
        // Caustics stay visible regardless of underwater shaft visibility/toggle; shaft occlusion
        // shadows are applied when available and gracefully degrade to unoccluded caustics otherwise.
        (void)bAllowCausticsByShafts;
        const bool bShowOceanCaustics = bOceanEnabled && IsValid(OceanCausticsDecalMaterial);
        OceanCausticsDecal->FadeScreenSize = 0.0f;
        OceanCausticsDecal->SetVisibility(bShowOceanCaustics, true);
        OceanCausticsDecal->SetHiddenInGame(!bShowOceanCaustics, true);
        if (bShowOceanCaustics)
        {
            OceanCausticsDecalMaterial->SetScalarParameterValue(WorldEnvParamNames::Param_WaterLevel(), OceanHeight);
            if (const APlayerCameraManager* Camera = UGameplayStatics::GetPlayerCameraManager(this, 0))
            {
                const FVector CamLoc = Camera->GetCameraLocation();
                if (!CamLoc.ContainsNaN())
                {
                    const FVector DesiredLoc(
                        FMath::GridSnap(CamLoc.X, 500.0),
                        FMath::GridSnap(CamLoc.Y, 500.0),
                        OceanHeight - 3950.0);
                    if (!OceanCausticsDecal->GetComponentLocation().Equals(DesiredLoc, 1.0))
                    {
                        OceanCausticsDecal->SetWorldLocation(DesiredLoc);
                        OceanCausticsDecal->UpdateBounds();
                        OceanCausticsDecal->MarkRenderStateDirty();
                    }
                }
            }
        }
    }
    if (IsValid(UnderwaterShaftOcclusion))
    {
        if (UWaterQuerySubsystem* WaterQuery = UWaterQuerySubsystem::Get(this); IsValid(WaterQuery))
        {
            TArray<AWaterActor*> RegisteredWaters;
            WaterQuery->GetRegisteredWaterActors(RegisteredWaters);
            bool bShaftsAllowWaterCaustics = true;
            if (UGameManagerSubSystem* GameManager = SubSystem.Get())
            {
                if (const UGameSettings* Settings = GameManager->GetGameSettings())
                {
                    bShaftsAllowWaterCaustics = Settings->bUnderwaterShafts
                        && V3DUnderwaterRender::AllowUnderwaterShafts(Settings->EffectsQuality, Settings->PostProcessingQuality);
                }
            }
            for (AWaterActor* WaterActor : RegisteredWaters)
            {
                if (IsValid(WaterActor))
                {
                    WaterActor->SetCausticsEnabled(bShaftsAllowWaterCaustics);
                    if (UMaterialInstanceDynamic* WaterCausticsMID = WaterActor->GetCausticsDecalMaterial())
                    {
                        UnderwaterShaftOcclusion->RegisterExtraTargetMaterial(WaterCausticsMID);
                    }
                    if (UMaterialInstanceDynamic* WaterLocalPPMid = WaterActor->GetLocalPostProcessMaterial())
                    {
                        UnderwaterShaftOcclusion->RegisterExtraTargetMaterial(WaterLocalPPMid);
                    }
                }
            }
        }
    }

    float MaxDistanceCm = GetDefault<UGameSettings>()->GetMaxRenderDistanceCentimeters();
    bool bSurfaceEffectEnabled = true;
    bool bRipplesEnabled = true;
    bool bShaftsSettingEnabled = true;
    if (UGameManagerSubSystem* GameManager = SubSystem.Get())
    {
        if (const UGameSettings* Settings = GameManager->GetGameSettings())
        {
            MaxDistanceCm = Settings->GetMaxRenderDistanceCentimeters();
            bSurfaceEffectEnabled = Settings->bWeatherSurfaceEffect;
            bRipplesEnabled = Settings->bWeatherRipples;
            bShaftsSettingEnabled = Settings->bUnderwaterShafts;
        }
    }

    EnsureDistanceFogPostProcessMaterial();
    UpdateDistanceFogPostProcessParameters(MaxDistanceCm);

    if (!IsValid(ShaderLibraryMPC))
    {
        return;
    }

    UWorld* World = GetWorld();
    if (!World)
    {
        return;
    }

    UMaterialParameterCollectionInstance* Parameters =
        World->GetParameterCollectionInstance(ShaderLibraryMPC);
    if (!IsValid(Parameters))
    {
        return;
    }

    // Never mutate Settings->bWeatherRipples on disk; gate WeatherRainRipplesEnabled in-game
    // so ripples are active only while WeatherSurfaceEffectEnabled is enabled.
    const bool bEffectiveRainRipples = bSurfaceEffectEnabled && bRipplesEnabled;

    // Keep M_Water MF_CullDistance strictly beyond the sealed ocean plane corners
    // so DitherOpacityMask never clips or dithers distant water surfaces inside horizon fog.
    const float WaterCullDistanceCm = FMath::Max(MaxDistanceCm * 6.0f, 6000000.0f);
    Parameters->SetScalarParameterValue(WorldEnvParamNames::Param_MaxRenderDistance(), WaterCullDistanceCm);

    const float ActiveRainRipple = ComputeActiveRainRipple(bEffectiveRainRipples);

    // Packed MPC vectors (WaterParams: R=WaterEnabled, G=WaterHeight, B=UnderwaterShaftsEnabled, A=Reserved).
    Parameters->SetVectorParameterValue(
        WorldEnvParamNames::Param_WaterParams(),
        FLinearColor(
            bOceanEnabled ? 1.0f : 0.0f,
            OceanHeight,
            bShaftsSettingEnabled ? 1.0f : 0.0f,
            0.0f));

    FLinearColor FeatureFlags(1.f, 0.f, 0.f, 0.f);
    Parameters->GetVectorParameterValue(WorldEnvParamNames::Param_WeatherFeatureFlags(), FeatureFlags);
    FeatureFlags.R = bSurfaceEffectEnabled ? 1.0f : 0.0f;
    FeatureFlags.G = ActiveRainRipple;
    Parameters->SetVectorParameterValue(WorldEnvParamNames::Param_WeatherFeatureFlags(), FeatureFlags);

    static const FName WeatherSurfaceParamsName(TEXT("WeatherSurfaceParams"));
    FLinearColor SurfaceParams(0.f, 0.f, 0.f, 0.f);
    Parameters->GetVectorParameterValue(WeatherSurfaceParamsName, SurfaceParams);
    SurfaceParams.A = ActiveRainRipple;
    Parameters->SetVectorParameterValue(WeatherSurfaceParamsName, SurfaceParams);
    LastAppliedRainRippleMPC = ActiveRainRipple;
}

UMaterialParameterCollectionInstance* AWorldEnvManager::ResolveShaderLibraryMPCInstance()
{
    UWorld* World = GetWorld();
    if (!IsValid(World)) return nullptr;

    if (!IsValid(ShaderLibraryMPC))
    {
        if (const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
        {
            ShaderLibraryMPC = Registry->ResolveShaderLibraryMPC();
        }
    }
    return IsValid(ShaderLibraryMPC) ? World->GetParameterCollectionInstance(ShaderLibraryMPC) : nullptr;
}

float AWorldEnvManager::ComputeActiveRainRipple(const bool bSettingAllowsRipples) const
{
    if (!bSettingAllowsRipples) return 0.0f;
    const UGameInstance* Instance = GetGameInstance();
    const UWeatherSubsystem* WeatherSystem = Instance ? Instance->GetSubsystem<UWeatherSubsystem>() : nullptr;
    if (WeatherSystem && WeatherSystem->IsWeatherActive()
        && WeatherSystem->GetCurrentWeatherPreset().Equals(TEXT("rain"), ESearchCase::IgnoreCase)
        && WeatherSystem->GetCurrentWeatherIntensity() > 0.001f)
    {
        return FMath::Clamp(WeatherSystem->GetCurrentWeatherIntensity(), 0.0f, 1.0f);
    }
    return 0.0f;
}

void AWorldEnvManager::SyncRainRippleMPC()
{
    UMaterialParameterCollectionInstance* MPCInst = ResolveShaderLibraryMPCInstance();
    if (!IsValid(MPCInst)) return;

    bool bSettingAllowsRipples = true;
    if (UGameManagerSubSystem* GameManager = SubSystem.Get())
    {
        if (const UGameSettings* Settings = GameManager->GetGameSettings())
        {
            bSettingAllowsRipples = Settings->bWeatherSurfaceEffect && Settings->bWeatherRipples;
        }
    }

    const float ActiveRainRipple = ComputeActiveRainRipple(bSettingAllowsRipples);
    if (!FMath::IsNearlyEqual(ActiveRainRipple, LastAppliedRainRippleMPC, 1.e-4f))
    {
        static const FName FeatureFlagsName(TEXT("WeatherFeatureFlags"));
        static const FName SurfaceParamsName(TEXT("WeatherSurfaceParams"));
        static const FName RipplesEnabledName(TEXT("WeatherRainRipplesEnabled"));
        static const FName RainIntensityName(TEXT("WeatherRainIntensity"));

        FLinearColor FeatureFlags(1.f, 0.f, 0.f, 0.f);
        MPCInst->GetVectorParameterValue(FeatureFlagsName, FeatureFlags);
        FeatureFlags.G = ActiveRainRipple;
        MPCInst->SetVectorParameterValue(FeatureFlagsName, FeatureFlags);

        FLinearColor SurfaceParams(0.f, 0.f, 0.f, 0.f);
        MPCInst->GetVectorParameterValue(SurfaceParamsName, SurfaceParams);
        SurfaceParams.A = ActiveRainRipple;
        MPCInst->SetVectorParameterValue(SurfaceParamsName, SurfaceParams);

        MPCInst->SetScalarParameterValue(RipplesEnabledName, ActiveRainRipple);
        MPCInst->SetScalarParameterValue(RainIntensityName, ActiveRainRipple);
        LastAppliedRainRippleMPC = ActiveRainRipple;
    }
}

void AWorldEnvManager::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    if (EnvironmentAssetLoadHandle.IsValid())
    {
        EnvironmentAssetLoadHandle->CancelHandle();
        EnvironmentAssetLoadHandle.Reset();
    }
    StopRendering();
    if (IsValid(PostProcess))
    {
        PostProcess->Settings.WeightedBlendables.Array.Reset();
    }
    if (IsValid(OceanCausticsDecalMaterial) && IsValid(UnderwaterShaftOcclusion))
    {
        UnderwaterShaftOcclusion->UnregisterExtraTargetMaterial(OceanCausticsDecalMaterial);
    }
    OceanCausticsDecalMaterial = nullptr;
    DistanceFogPostProcessMaterial = nullptr;
    OceanPostProcessMaterial = nullptr;
    CloudMaterial = nullptr;
    SkyMaterialInstances.Empty();
    LastMoonDiskVisibility = LastSunDiskVisibility = LastStarIntensity = -1.0f;
    LastMoonDiskDirection = LastSunDiskDirection = FVector::ZeroVector;
    ShaderLibraryMPC = nullptr;
    LastConfiguredShaftMaterial.Reset();
    SubSystem.Reset();
    Super::EndPlay(EndPlayReason);
}

void AWorldEnvManager::InitializeRendering(UWorldData* InWorldData)
{
    if (!IsValid(InWorldData))
    {
        StopRendering();
        return;
    }

    Data = InWorldData;
    FogTransition.Reset();
    bFogProfileApplied = false;
    FogProfilePollSeconds = 0.f;
    LastFogSunElevationSin = -999.0f;
    LastFogMoonElevationSin = -999.0f;
    LastFogOvercastAlpha = -1.0f;
    bLastFogSnowWeather = false;
    LastFogSkyBrightness = -1.0f;
    CurrentCloudWeatherAlpha = 0.f;
    LastAppliedCloudCoverage = -1.f;
    LastAppliedCloudGlobalCoverage = -1.f;
    LastAppliedStormCloud = -1.f;
    LastAppliedCloudDensity = -1.f;
    LastAppliedCloudOpacity = -1.f;
    LastAppliedCloudTint = FLinearColor(-1.f, -1.f, -1.f, -1.f);
    bCloudWeatherSnow = false;
    LastAppliedSkyboxCloudEnabled = -1.f;
    LastAppliedSkyboxCloudDensity = -1.f;
    LastAppliedSkyboxCloudSpeed = -1.f;
    LastAppliedCelestialCloudAtten = -1.f;
    LastAppliedSunRadius = -1.0f;
    LastAppliedMoonRadius = -1.0f;
    bRenderingActive = true;
    LastAppliedWaterSunElevation = -999.0f;
    PrepareForWorldLoading();
    ConfigureRenderingSettings();
    ApplyCloudSettings();
    RefreshShaderLibraryParameters();
    RegisterGameUpdate();
    ApplyCelestialSizes();
    UpdateSkyLighting();
    UpdateFogProfile(0.f);
    UpdateFoliageInteractors();
    UpdateUnderwaterLightShafts();
}

void AWorldEnvManager::StopRendering()
{
    bRenderingActive = false;
    UnregisterGameUpdate();
    ReleaseDynamicRenderingResources();
    Data = nullptr;
    // Clear world-dependent MPC state as soon as rendering stops so a persistent/placed
    // environment manager cannot leave underwater shading enabled between world loads.
    RefreshShaderLibraryParameters();
}

void AWorldEnvManager::ConfigureRenderingSettings()
{
    UGameManagerSubSystem* GameManager = SubSystem.Get();
    if (!IsValid(GameManager))
    {
        GameManager = UGameManagerSubSystem::GetSubSystem(this);
        SubSystem = GameManager;
    }

    if (!IsValid(GameManager) || !IsValid(PostProcess))
    {
        return;
    }

    RefreshRuntimeSettings();
    // Apply quality/post-process/streaming settings through the shared manager. The manager's
    // environment refresh calls back into RefreshRuntimeSettings(), which is intentionally a
    // leaf operation and therefore cannot recurse into UpdateSettings().
    GameManager->UpdateSettings();
}

FVector AWorldEnvManager::GetSunDirection() const
{
    if (IsValid(Sun))
    {
        const FVector Dir = -Sun->GetForwardVector();
        if (!Dir.IsNearlyZero())
        {
            return Dir.GetSafeNormal();
        }
    }
    return FVector(0.0, 0.0, 1.0);
}

float AWorldEnvManager::GetSunElevationDegrees() const
{
    const FVector Dir = GetSunDirection();
    return static_cast<float>(FMath::RadiansToDegrees(FMath::Asin(FMath::Clamp(Dir.Z, -1.0, 1.0))));
}

void AWorldEnvManager::RefreshRuntimeSettings()
{
    check(IsInGameThread());
    UGameManagerSubSystem* GameManager = SubSystem.Get();
    if (!IsValid(GameManager))
    {
        GameManager = UGameManagerSubSystem::GetSubSystem(this);
        SubSystem = GameManager;
    }
    if (!IsValid(GameManager))
    {
        return;
    }

    UGameSettings* Setting = GameManager->GetGameSettings();
    if (!IsValid(Setting))
    {
        return;
    }

    // Apply to both lights on creation and every settings change; Blueprint defaults must
    // not restore the engine's short 200 m shadow range after the user has set a longer one.
    for (UDirectionalLightComponent* Light : {Sun.Get(), Moon.Get()})
    {
        if (!IsValid(Light)) continue;
        WorldEnvManagerPrivate::ConfigureLightShadows(Light);
        Light->SetCastShadows(Setting->bEnableShadows && Setting->ShadowQuality > 0);
        const float ShadowRange = Setting->GetEffectiveShadowDistanceCentimeters();
        Light->SetDynamicShadowDistanceMovableLight(ShadowRange);
        Light->SetDynamicShadowDistanceStationaryLight(ShadowRange);
#if PLATFORM_ANDROID || PLATFORM_IOS
        Light->SetDynamicShadowCascades(2);
#else
        Light->SetDynamicShadowCascades(Setting->ShadowQuality >= 2 ? 4 : 3);
#endif
        Light->SetCascadeDistributionExponent(3.0f);
        Light->SetCascadeTransitionFraction(0.15f);
        Light->SetShadowDistanceFadeoutFraction(0.15f);
    }

    if (IsValid(SkyLight))
    {
        SkyLight->SetRealTimeCapture(true);
        SkyLight->bLowerHemisphereIsBlack = false;
        SkyLight->SetLowerHemisphereColor(FLinearColor(0.08f, 0.09f, 0.11f, 1.0f));
        SkyLight->RecaptureSky();
    }

    if (Setting->bHeightFog && IsValid(Data) && Data->Fog.bEnabled)
    {
        if (!IsValid(Fog))
        {
            Fog = NewObject<UExponentialHeightFogComponent>(this, TEXT("RuntimeHeightFog"));
            if (IsValid(Fog))
            {
                AddInstanceComponent(Fog);
                Fog->SetVolumetricFog(Data->Fog.bVolumetric);
                Fog->SetupAttachment(GetRootComponent());
                Fog->SetSecondFogDensity(0.0f);
                UpdateFogProfile(0.f);
                Fog->RegisterComponent();
            }
        }
        else
        {
            Fog->SetVolumetricFog(Data->Fog.bVolumetric);
            UpdateFogProfile(0.f);
        }
    }
    else
    {
        DestroyFogComponent();
    }

    const bool bLevelAllowsCloud = IsValid(Data) && Data->Cloud.bEnabled;
    if (Setting->bCloud && bLevelAllowsCloud)
    {
        if (!IsValid(Cloud))
        {
            Cloud = NewObject<UVolumetricCloudComponent>(this, TEXT("RuntimeVolumetricCloud"));
            if (IsValid(Cloud))
            {
                AddInstanceComponent(Cloud);
                Cloud->SetupAttachment(GetRootComponent());
                Cloud->RegisterComponent();
            }
        }
    }
    else
    {
        DestroyCloudComponent();
    }

    ApplyCloudSettings();
    RefreshShaderLibraryParameters();
}

void AWorldEnvManager::ApplyCloudSettings()
{
    if (!IsValid(Data))
    {
        return;
    }

    UGameSettings* Setting = nullptr;
    if (UGameManagerSubSystem* GameManager = SubSystem.Get())
    {
        Setting = GameManager->GetGameSettings();
    }

    const bool bCloudEnabled = Data->Cloud.bEnabled && (!IsValid(Setting) || Setting->bCloud);
    if (!bCloudEnabled)
    {
        DestroyCloudComponent();
        UpdateCloudWeather(0.f);
        return;
    }

    if (!IsValid(Cloud))
    {
        Cloud = NewObject<UVolumetricCloudComponent>(this, TEXT("RuntimeVolumetricCloud"));
        if (!IsValid(Cloud))
        {
            return;
        }

        AddInstanceComponent(Cloud);
        Cloud->SetupAttachment(GetRootComponent());
        Cloud->RegisterComponent();
        Cloud->SetLayerBottomAltitude(1.5f);
        Cloud->SetLayerHeight(4.0f);
        Cloud->SetTracingMaxDistance(80.0f);
    }

    if (!IsValid(CloudMaterial))
    {
        if (UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
        {
            if (!Registry->CloudMaterial.IsNull())
            {
                // Prefer already-resident asset or let the in-flight async load finish cleanly
                // without stalling the game thread.
                CloudMaterial = Registry->CloudMaterial.Get();
                if (!IsValid(CloudMaterial) && !EnvironmentAssetLoadHandle.IsValid())
                {
                    QueueEnvironmentAssetLoad();
                }
            }
        }
    }

    UMaterialInterface* DesiredMaterial = CloudMaterial.Get();
    if (!IsValid(DesiredMaterial))
    {
        UMaterialInterface* CurrentCloudMat = Cloud->GetMaterial();
        if (IsValid(CloudMID) && CurrentCloudMat == CloudMID)
        {
            DesiredMaterial = CloudMID->Parent.Get();
        }
        else
        {
            DesiredMaterial = CurrentCloudMat;
        }
    }
    // Never pass a UMaterialInstanceDynamic as the parent of another UMaterialInstanceDynamic.
    while (const UMaterialInstanceDynamic* AsMID = Cast<UMaterialInstanceDynamic>(DesiredMaterial))
    {
        DesiredMaterial = AsMID->Parent.Get();
    }
    if (IsValid(DesiredMaterial) && (!IsValid(CloudMID) || CloudMID->Parent != DesiredMaterial))
    {
        CloudMID = UMaterialInstanceDynamic::Create(DesiredMaterial, this);
        if (IsValid(CloudMID))
        {
            Cloud->SetMaterial(CloudMID);
        }
    }

    if (IsValid(CloudMID))
    {
        CloudMID->SetScalarParameterValue(WorldEnvParamNames::Param_WindSpeed(), Data->Cloud.WindSpeed);
        LastAppliedCloudCoverage = -1.f;
        LastAppliedCloudGlobalCoverage = -1.f;
        LastAppliedStormCloud = -1.f;
        LastAppliedCloudDensity = -1.f;
        LastAppliedCloudOpacity = -1.f;
        LastAppliedCloudTint = FLinearColor(-1.f, -1.f, -1.f, -1.f);
        UpdateCloudWeather(0.f);
    }
}

void AWorldEnvManager::DestroyCloudComponent()
{
    // Runtime-created components are stored in the actor's InstanceComponents array. Remove the
    // ownership entry before destruction so a stopped/placed manager cannot retain a dead component
    // or its material graph until the actor itself is collected.
    if (IsValid(Cloud))
    {
        Cloud->SetMaterial(nullptr);
        RemoveInstanceComponent(Cloud);
        Cloud->UnregisterComponent();
        Cloud->DestroyComponent();
    }

    Cloud = nullptr;
    CloudMID = nullptr;
}

void AWorldEnvManager::DestroyFogComponent()
{
    FogTransition.Reset();
    bFogProfileApplied = false;
    FogProfilePollSeconds = 0.f;
    if (IsValid(Fog))
    {
        RemoveInstanceComponent(Fog);
        Fog->UnregisterComponent();
        Fog->DestroyComponent();
    }

    Fog = nullptr;
}

void AWorldEnvManager::ReleaseDynamicRenderingResources()
{
    DestroyCloudComponent();
    DestroyFogComponent();
    bHasPushedFoliageSlots = false;
    bHasPushedWaterSlots = false;
    TrackedDynamicInteractorCount = 0;
    FoliageInteractorScanAccumulator = 0.15f;
    for (int32 DynIdx = 0; DynIdx < 3; ++DynIdx)
    {
        TrackedDynamicInteractors[DynIdx] = {};
    }
    ActiveWaterWakeEmitters.Reset();
    ActiveWaterWakePulses.Reset();
    TrackedWaterDynamicActorCount = 0;
    for (int32 WIdx = 0; WIdx < MaxTrackedWaterDynamicActors; ++WIdx)
    {
        TrackedWaterDynamicActors[WIdx].Reset();
    }
    WaterInteractorDataTexture = nullptr;
    for (int32 RingIdx = 0; RingIdx < 3; ++RingIdx)
    {
        WaterTexelRing[RingIdx].Reset();
    }
    WaterTexelRingIndex = 0;
    ScratchWaterActors.Empty();
    bHasPushedClearWaterMPC = false;
    LastPushedWaterActorCount = -1;
    bHasPushedDistanceFogColor = false;
    LastUnderwaterPPWeight = -1.0f;
}

void AWorldEnvManager::RegisterGameUpdate()
{
    if (GameUpdateTickHandle != INDEX_NONE)
    {
        return;
    }

    if (UGameUpdateSubSystem* GameUpdate = UGameUpdateSubSystem::Get(this))
    {
        TWeakObjectPtr<AWorldEnvManager> WeakThis(this);
        GameUpdateTickHandle = GameUpdate->RegisterUpdate(
            this,
            [WeakThis](const float DeltaSeconds)
            {
                if (AWorldEnvManager* StrongThis = WeakThis.Get())
                {
                    StrongThis->UpdateFromGameUpdate(DeltaSeconds);
                }
            },
            35);
    }
}

void AWorldEnvManager::UnregisterGameUpdate()
{
    if (GameUpdateTickHandle == INDEX_NONE)
    {
        return;
    }

    if (UGameUpdateSubSystem* GameUpdate = UGameUpdateSubSystem::Get(this))
    {
        GameUpdate->UnregisterUpdate(GameUpdateTickHandle);
    }
    GameUpdateTickHandle = INDEX_NONE;
}

void AWorldEnvManager::UpdateFromGameUpdate(float DeltaSeconds)
{
    // Keep the skybox dome centered horizontally near the camera so distant world geometry
    // and the camera-following ocean never approach or intersect the sky sphere perimeter.
    if (IsValid(Skybox))
    {
        if (const APlayerCameraManager* Camera = UGameplayStatics::GetPlayerCameraManager(this, 0))
        {
            const FVector CamLoc = Camera->GetCameraLocation();
            if (!CamLoc.ContainsNaN())
            {
                const double SkyBaseZ = (IsValid(Data) && Data->bOcean && FMath::IsFinite(Data->OceanHeightCm))
                    ? Data->OceanHeightCm : 0.0;
                const FVector DesiredSkyLoc(
                    FMath::GridSnap(CamLoc.X, 10000.0),
                    FMath::GridSnap(CamLoc.Y, 10000.0),
                    SkyBaseZ);
                if (FVector::DistSquared(Skybox->GetComponentLocation(), DesiredSkyLoc) > 1.0)
                {
                    Skybox->SetWorldLocation(DesiredSkyLoc);
                }
            }
        }
    }
    // Synchronize rain-ripple MPC unconditionally every frame so ripples are strictly 0 when not raining.
    SyncRainRippleMPC();
    // Update cloud weather state first so celestial occlusion in UpdateSkyLighting stays synchronized.
    UpdateCloudWeather(DeltaSeconds);
    UpdateSkyLighting();
    UpdateFogProfile(DeltaSeconds);
    UpdateFoliageInteractors(DeltaSeconds);
    UpdateAdaptiveRayTracingBudget(DeltaSeconds);
    UpdateUnderwaterLightShafts();
}

void AWorldEnvManager::UpdateFogProfile(float DeltaSeconds)
{
    if (!bRenderingActive || !IsValid(Data)) return;
    if (!IsValid(Fog) && !IsValid(DistanceFogPostProcessMaterial)) return;
    const float Delta = FMath::IsFinite(DeltaSeconds) ? FMath::Max(0.f, DeltaSeconds) : 0.f;
    FogProfilePollSeconds += Delta;
    V3DFog::FProfile Target = FogTransition.Target;
    if (!FogTransition.Initialized || FogProfilePollSeconds >= .2f)
    {
        FogProfilePollSeconds = 0.f;
        FName Weather(TEXT("clear"));
        float Intensity = 1.f;
        if (UGameInstance* Instance = GetGameInstance())
            if (const auto* WeatherSystem = Instance->GetSubsystem<UWeatherSubsystem>())
                if (WeatherSystem->IsWeatherActive())
                {
                    Weather = FName(WeatherSystem->GetCurrentWeatherPreset());
                    Intensity = WeatherSystem->GetCurrentWeatherIntensity();
                }
        Target = Data->Fog.Resolve(Weather, Intensity);
    }
    const float FogTransitionSeconds = FMath::Max(6.0f, Data->Fog.TransitionSeconds);
    const auto& Profile = FogTransition.Update(Target, Delta, FogTransitionSeconds);
    // Measure actual sky/sun light intensity directly from scene lights rather than relying solely on clock time.
    float ActualSkyBrightness = 0.0f;
    if (IsValid(Sun))
    {
        ActualSkyBrightness = FMath::Max(ActualSkyBrightness, FMath::Clamp(Sun->Intensity / 12.0f, 0.0f, 1.0f));
    }
    if (IsValid(SkyLight))
    {
        const float SkyTerm = FMath::Clamp((SkyLight->Intensity - 0.08f) / 0.42f, 0.0f, 1.0f);
        ActualSkyBrightness = FMath::Max(ActualSkyBrightness, SkyTerm * 0.65f);
    }

    const bool bLightingChanged = !FMath::IsNearlyEqual(CurrentSunElevationSin, LastFogSunElevationSin, 0.002f)
        || !FMath::IsNearlyEqual(CurrentMoonElevationSin, LastFogMoonElevationSin, 0.002f)
        || !FMath::IsNearlyEqual(CurrentCloudWeatherAlpha, LastFogOvercastAlpha, 0.005f)
        || !FMath::IsNearlyEqual(ActualSkyBrightness, LastFogSkyBrightness, 0.005f)
        || bCloudWeatherSnow != bLastFogSnowWeather;
    if (bFogProfileApplied && Profile == LastAppliedFogProfile && !bLightingChanged) return;
    using namespace V3DFog;
    const FDayNightLighting DayNight = EvaluateDayNightLighting(CurrentSunElevationSin, CurrentMoonElevationSin);
    const FLinearColor InscatteringColor(
        Profile[ColorR] * DayNight.InscatteringScale[0],
        Profile[ColorG] * DayNight.InscatteringScale[1],
        Profile[ColorB] * DayNight.InscatteringScale[2],
        1.0f);
    const std::array<float, 3> HorizonFogRGB = EvaluateDistanceHorizonFogColor(
        Profile, CurrentSunElevationSin, CurrentMoonElevationSin, CurrentCloudWeatherAlpha, bCloudWeatherSnow, ActualSkyBrightness);
    LastDistanceFogColor = FLinearColor(HorizonFogRGB[0], HorizonFogRGB[1], HorizonFogRGB[2], 1.0f);
    if (IsValid(Fog))
    {
        Fog->SetFogDensity(Profile[Density]);
        Fog->SetFogHeightFalloff(Profile[HeightFalloff]);
        Fog->SetStartDistance(Profile[StartDistanceCm]);
        Fog->SetFogMaxOpacity(Profile[MaxOpacity]);
        Fog->SetFogInscatteringColor(InscatteringColor);
        Fog->SetDirectionalInscatteringColor(FLinearColor(
            Profile[ColorR] * DayNight.DirectionalScale[0],
            Profile[ColorG] * DayNight.DirectionalScale[1],
            Profile[ColorB] * DayNight.DirectionalScale[2]));
        Fog->SetVolumetricFogScatteringDistribution(Profile[ScatteringDistribution]);
        Fog->SetVolumetricFogExtinctionScale(Profile[ExtinctionScale]);
        Fog->SetVolumetricFogDistance(Profile[ViewDistanceCm]);
        Fog->SetVolumetricFogAlbedo(FLinearColor(Profile[AlbedoR], Profile[AlbedoG], Profile[AlbedoB]).ToFColorSRGB());
    }
    if (!bHasPushedDistanceFogColor || !LastDistanceFogColor.Equals(LastPushedDistanceFogColor, 1e-4f))
    {
        if (UMaterialParameterCollectionInstance* MPCInst = ResolveShaderLibraryMPCInstance())
        {
            MPCInst->SetVectorParameterValue(WorldEnvParamNames::Param_DistanceFogColor(), LastDistanceFogColor);
        }
        if (IsValid(DistanceFogPostProcessMaterial))
        {
            DistanceFogPostProcessMaterial->SetVectorParameterValue(WorldEnvParamNames::Param_DistanceFogColor(), LastDistanceFogColor);
        }
        LastPushedDistanceFogColor = LastDistanceFogColor;
        bHasPushedDistanceFogColor = true;
    }
    LastAppliedFogProfile = Profile;
    LastFogSunElevationSin = CurrentSunElevationSin;
    LastFogMoonElevationSin = CurrentMoonElevationSin;
    LastFogOvercastAlpha = CurrentCloudWeatherAlpha;
    bLastFogSnowWeather = bCloudWeatherSnow;
    LastFogSkyBrightness = ActualSkyBrightness;
    bFogProfileApplied = true;
}

void AWorldEnvManager::UpdateCloudWeather(float DeltaSeconds)
{
    if (!bRenderingActive || !IsValid(Data)) return;
    const FLevelCloudSettings& Cfg = Data->Cloud;
    float TargetAlpha = 0.f;
    bool bSnowWeather = false;
    if (const UGameInstance* Instance = GetGameInstance())
    {
        if (const UWeatherSubsystem* WeatherSystem = Instance->GetSubsystem<UWeatherSubsystem>())
        {
            if (WeatherSystem->IsWeatherActive())
            {
                const FString Preset = WeatherSystem->GetCurrentWeatherPreset();
                const bool bIsPrecip = !Preset.Equals(TEXT("clear"), ESearchCase::IgnoreCase);
                if (bIsPrecip)
                {
                    bSnowWeather = Preset.Contains(TEXT("snow"), ESearchCase::IgnoreCase)
                        || Preset.Contains(TEXT("blizzard"), ESearchCase::IgnoreCase);
                    // Drive overcast cloud opacity to maximum (1.0) whenever precipitation is active.
                    const float PrecipIntensity = FMath::Clamp(WeatherSystem->GetCurrentWeatherIntensity(), 0.f, 1.f);
                    TargetAlpha = (PrecipIntensity > 0.001f) ? 1.0f : 0.0f;
                }
            }
        }
    }
    const float Delta = FMath::IsFinite(DeltaSeconds) ? FMath::Max(0.f, DeltaSeconds) : 0.f;
    const bool bNowPrecipitating = TargetAlpha > 0.001f;

    // Resolve cloud intensity range [Min, Max] from Settings and Level config.
    const UGameSettings* ActiveSettings = SubSystem.IsValid() ? SubSystem->GetGameSettings() : nullptr;
    float RangeMin = Cfg.CloudIntensityMin;
    float RangeMax = Cfg.CloudIntensityMax;
    if (IsValid(ActiveSettings))
    {
        RangeMin = FMath::Clamp(ActiveSettings->CloudIntensityMin, 0.0f, 1.0f);
        RangeMax = FMath::Clamp(ActiveSettings->CloudIntensityMax, RangeMin, 1.0f);
    }
    if (RangeMax < RangeMin) Swap(RangeMin, RangeMax);

    const float PostRainMin = FMath::Clamp(Cfg.PostRainClearCoverageMin, 0.0f, 1.0f);
    const float PostRainMax = FMath::Clamp(Cfg.PostRainClearCoverageMax, PostRainMin, 1.0f);

    auto RollCloudTargets = [&](const bool bPostRain)
    {
        if (Cfg.bRandomizeCloudIntensity && RangeMax > RangeMin + KINDA_SMALL_NUMBER)
        {
            TargetCloudIntensityFactor = FMath::FRandRange(RangeMin, RangeMax);
        }
        else
        {
            TargetCloudIntensityFactor = 0.5f * (RangeMin + RangeMax);
        }
        if (bPostRain)
        {
            // Sharply reduce clouds after rain/snow ends, picking from the crisp post-rain range.
            TargetPostRainClearCoverage = FMath::FRandRange(PostRainMin, PostRainMax);
            bPostRainClearActive = true;
        }
        CloudRandomizeCooldownSeconds = FMath::FRandRange(75.0f, 150.0f);
    };

    if (!bHasCloudRandomTargets)
    {
        bHasCloudRandomTargets = true;
        bPostRainClearActive = false;
        RollCloudTargets(false);
        CurrentCloudIntensityFactor = TargetCloudIntensityFactor;
        CurrentPostRainClearCoverage = TargetPostRainClearCoverage;
    }
    else if (bWasCloudPrecipitating && !bNowPrecipitating)
    {
        // Rain/snow just ended: clear clouds dramatically and roll a fresh post-rain sky.
        RollCloudTargets(true);
    }
    else if (!bWasCloudPrecipitating && bNowPrecipitating)
    {
        bPostRainClearActive = false;
        RollCloudTargets(false);
    }
    else if (Delta > 0.f)
    {
        CloudRandomizeCooldownSeconds -= Delta;
        if (CloudRandomizeCooldownSeconds <= 0.f)
        {
            bPostRainClearActive = false;
            RollCloudTargets(false);
        }
    }
    bWasCloudPrecipitating = bNowPrecipitating;

    // Transition volumetric & skybox clouds smoothly over 8 seconds when precipitation starts/stops.
    const float Transition = 8.0f;
    if (Delta <= 0.f)
    {
        CurrentCloudWeatherAlpha = TargetAlpha;
        CurrentCloudIntensityFactor = TargetCloudIntensityFactor;
        CurrentPostRainClearCoverage = TargetPostRainClearCoverage;
        bCloudWeatherSnow = bSnowWeather;
    }
    else
    {
        const float Step = Delta / Transition;
        CurrentCloudWeatherAlpha = FMath::FInterpConstantTo(CurrentCloudWeatherAlpha, TargetAlpha, 1.f, Step);
        CurrentCloudIntensityFactor = FMath::FInterpTo(CurrentCloudIntensityFactor, TargetCloudIntensityFactor, Delta, 0.35f);
        CurrentPostRainClearCoverage = FMath::FInterpTo(CurrentPostRainClearCoverage, TargetPostRainClearCoverage, Delta, 0.5f);
        if (TargetAlpha > 0.f) bCloudWeatherSnow = bSnowWeather;
    }

    // Resolve Clear / Rain / Snow volumetric cloud parameters (Cloud_GlobalCoverage & StormCloud)
    // from built-in weather defaults or explicit project.json overrides, modulated by randomized intensity.
    const float BaseClearGlobalCov = Cfg.bHasClearGlobalCoverageOverride
        ? Cfg.ClearCloudGlobalCoverage
        : (Cfg.bHasCoverageOverride ? Cfg.Coverage : Cfg.ClearCloudGlobalCoverage);
    const float ClearGlobalCov = bPostRainClearActive
        ? FMath::Clamp(CurrentPostRainClearCoverage * FMath::Lerp(0.5f, 1.0f, CurrentCloudIntensityFactor), 0.0f, 1.0f)
        : FMath::Clamp(BaseClearGlobalCov * CurrentCloudIntensityFactor, 0.0f, 1.0f);
    const float ClearStorm = Cfg.bHasClearStormCloudOverride ? Cfg.ClearStormCloud : 0.0f;

    const float RainGlobalCov = Cfg.bHasRainGlobalCoverageOverride
        ? Cfg.RainCloudGlobalCoverage
        : (Cfg.bHasRainCoverageOverride ? Cfg.RainCoverage : (Cfg.bUseWeatherDefaults ? 1.0f : ClearGlobalCov));
    const float RainStorm = Cfg.bHasRainStormCloudOverride
        ? Cfg.RainStormCloud
        : (Cfg.bUseWeatherDefaults ? 1.0f : ClearStorm);

    const float SnowGlobalCov = Cfg.bHasSnowGlobalCoverageOverride
        ? Cfg.SnowCloudGlobalCoverage
        : (Cfg.bUseWeatherDefaults ? 0.95f : ClearGlobalCov);
    const float SnowStorm = Cfg.bHasSnowStormCloudOverride
        ? Cfg.SnowStormCloud
        : (Cfg.bUseWeatherDefaults ? 0.75f : ClearStorm);

    const float PrecipGlobalCov = bCloudWeatherSnow ? SnowGlobalCov : RainGlobalCov;
    const float PrecipStorm = bCloudWeatherSnow ? SnowStorm : RainStorm;

    const float EffGlobalCoverage = FMath::Clamp(FMath::Lerp(ClearGlobalCov, PrecipGlobalCov, CurrentCloudWeatherAlpha), 0.0f, 1.0f);
    const float EffStormCloud = FMath::Clamp(FMath::Lerp(ClearStorm, PrecipStorm, CurrentCloudWeatherAlpha), 0.0f, 1.0f);

    const float ClearCoverage = bPostRainClearActive
        ? ClearGlobalCov
        : FMath::Clamp(Cfg.Coverage * CurrentCloudIntensityFactor, 0.0f, 1.0f);
    const float ClearDensity = bPostRainClearActive
        ? FMath::Clamp(Cfg.Density * 0.45f * FMath::Lerp(0.5f, 1.0f, CurrentCloudIntensityFactor), 0.05f, 10.0f)
        : FMath::Clamp(Cfg.Density * FMath::Lerp(0.55f, 1.15f, CurrentCloudIntensityFactor), 0.05f, 10.0f);
    const float ClearOpacity = bPostRainClearActive
        ? FMath::Clamp(Cfg.Opacity * 0.55f, 0.0f, 1.0f)
        : FMath::Clamp(Cfg.Opacity * FMath::Lerp(0.60f, 1.0f, CurrentCloudIntensityFactor), 0.0f, 1.0f);

    const float TargetCoverage = Cfg.bHasRainCoverageOverride ? Cfg.RainCoverage : PrecipGlobalCov;
    const float TargetDensity = Cfg.bHasRainDensityOverride ? Cfg.RainDensity : FMath::Max(Cfg.Density, 3.5f);
    const float TargetOpacity = Cfg.bHasRainOpacityOverride ? Cfg.RainOpacity : 1.0f;
    const FLinearColor DefaultStormTint = bCloudWeatherSnow
        ? FLinearColor(0.68f, 0.72f, 0.78f, 1.0f)
        : FLinearColor(0.34f, 0.37f, 0.42f, 1.0f);
    const FLinearColor TargetTint = Cfg.bHasRainTintOverride ? Cfg.RainTint : DefaultStormTint;

    const float EffCoverage = FMath::Lerp(ClearCoverage, TargetCoverage, CurrentCloudWeatherAlpha);
    const float EffDensity = FMath::Lerp(ClearDensity, TargetDensity, CurrentCloudWeatherAlpha);
    const float EffOpacity = FMath::Lerp(ClearOpacity, TargetOpacity, CurrentCloudWeatherAlpha);
    const FLinearColor EffTint = FMath::Lerp(Cfg.Tint, TargetTint, CurrentCloudWeatherAlpha);

    if (IsValid(CloudMID))
    {
        if (!FMath::IsNearlyEqual(EffGlobalCoverage, LastAppliedCloudGlobalCoverage, 0.001f))
        {
            CloudMID->SetScalarParameterValue(WorldEnvParamNames::Param_Cloud_GlobalCoverage(), EffGlobalCoverage);
            LastAppliedCloudGlobalCoverage = EffGlobalCoverage;
        }
        if (!FMath::IsNearlyEqual(EffStormCloud, LastAppliedStormCloud, 0.001f))
        {
            CloudMID->SetScalarParameterValue(WorldEnvParamNames::Param_StormCloud(), EffStormCloud);
            LastAppliedStormCloud = EffStormCloud;
        }
        if (!FMath::IsNearlyEqual(EffCoverage, LastAppliedCloudCoverage, 0.001f))
        {
            CloudMID->SetScalarParameterValue(WorldEnvParamNames::Param_Coverage(), EffCoverage);
            CloudMID->SetScalarParameterValue(WorldEnvParamNames::Param_CloudCoverage(), EffCoverage);
            CloudMID->SetScalarParameterValue(WorldEnvParamNames::Param_WeatherCoverage(), EffCoverage);
            LastAppliedCloudCoverage = EffCoverage;
        }
        if (!FMath::IsNearlyEqual(EffDensity, LastAppliedCloudDensity, 0.001f))
        {
            CloudMID->SetScalarParameterValue(WorldEnvParamNames::Param_Density(), EffDensity);
            CloudMID->SetScalarParameterValue(WorldEnvParamNames::Param_CloudDensity(), EffDensity);
            CloudMID->SetScalarParameterValue(WorldEnvParamNames::Param_ExtinctionScale(), EffDensity);
            LastAppliedCloudDensity = EffDensity;
        }
        if (!FMath::IsNearlyEqual(EffOpacity, LastAppliedCloudOpacity, 0.001f))
        {
            CloudMID->SetScalarParameterValue(WorldEnvParamNames::Param_Opacity(), EffOpacity);
            CloudMID->SetScalarParameterValue(WorldEnvParamNames::Param_CloudOpacity(), EffOpacity);
            LastAppliedCloudOpacity = EffOpacity;
        }
        if (!EffTint.Equals(LastAppliedCloudTint, 0.002f))
        {
            CloudMID->SetVectorParameterValue(WorldEnvParamNames::Param_Tint(), EffTint);
            CloudMID->SetVectorParameterValue(WorldEnvParamNames::Param_CloudColor(), EffTint);
            CloudMID->SetVectorParameterValue(WorldEnvParamNames::Param_Albedo(), EffTint);
            LastAppliedCloudTint = EffTint;
        }
    }

    // Drive quality-independent Skybox Cloud parameters via ShaderLibrary MPC (and SkyMaterialInstances).
    const UGameSettings* Setting = ActiveSettings;
    const float SkyboxEnabled = (!IsValid(Setting) || Setting->bSkyboxCloud) ? 1.0f : 0.0f;
    const float ClearSkyboxDensity = bPostRainClearActive
        ? FMath::Lerp(0.18f, 0.45f, CurrentCloudIntensityFactor)
        : FMath::Lerp(0.35f, 1.15f, CurrentCloudIntensityFactor);
    const float SkyboxDensity = FMath::Lerp(ClearSkyboxDensity, 3.0f, CurrentCloudWeatherAlpha);
    const float SkyboxSpeed = FMath::IsFinite(Cfg.WindSpeed) ? FMath::Max(0.f, Cfg.WindSpeed) * 0.25f : 0.25f;
    const bool bEnabledChanged = !FMath::IsNearlyEqual(SkyboxEnabled, LastAppliedSkyboxCloudEnabled, 0.001f);
    const bool bDensityChanged = !FMath::IsNearlyEqual(SkyboxDensity, LastAppliedSkyboxCloudDensity, 0.005f);
    const bool bSpeedChanged = !FMath::IsNearlyEqual(SkyboxSpeed, LastAppliedSkyboxCloudSpeed, 0.001f);
    if (bEnabledChanged || bDensityChanged || bSpeedChanged)
    {
        const float ClearSkyScale = bPostRainClearActive ? 0.32f : FMath::Lerp(0.45f, 1.0f, CurrentCloudIntensityFactor);
        const FLinearColor SkyStrength = FMath::Lerp(
            FLinearColor(0.60f * ClearSkyScale, 0.40f * ClearSkyScale, 0.25f * ClearSkyScale, 0.18f * ClearSkyScale),
            FLinearColor(1.0f, 1.0f, 0.95f, 0.90f),
            CurrentCloudWeatherAlpha);

        static const FName SkyCloudEnabledName(TEXT("SkyboxCloudEnabled"));
        static const FName SkyCloudDensityName(TEXT("SkyboxCloudDensity"));
        static const FName SkyCloudStrengthName(TEXT("SkyboxCloudStrength"));
        static const FName SkyCloudSpeedName(TEXT("SkyboxCloudSpeed"));
        auto ApplySkyboxParams = [&](auto* Target)
        {
            if (!IsValid(Target)) return;
            if (bEnabledChanged) Target->SetScalarParameterValue(SkyCloudEnabledName, SkyboxEnabled);
            if (bDensityChanged)
            {
                Target->SetScalarParameterValue(SkyCloudDensityName, SkyboxDensity);
                Target->SetVectorParameterValue(SkyCloudStrengthName, SkyStrength);
            }
            if (bSpeedChanged) Target->SetScalarParameterValue(SkyCloudSpeedName, SkyboxSpeed);
        };

        ApplySkyboxParams(ResolveShaderLibraryMPCInstance());
        for (UMaterialInstanceDynamic* SkyMID : SkyMaterialInstances)
        {
            ApplySkyboxParams(SkyMID);
        }
        LastAppliedSkyboxCloudEnabled = SkyboxEnabled;
        LastAppliedSkyboxCloudDensity = SkyboxDensity;
        LastAppliedSkyboxCloudSpeed = SkyboxSpeed;
    }

    // Keep MPC rain-ripple parameters strictly synchronized with active rain (never non-zero when clear/snow).
    SyncRainRippleMPC();
}

void AWorldEnvManager::UpdateSkyLighting()
{
    if (!bRenderingActive || !IsValid(Data))
    {
        return;
    }

    const WorldEnvManagerPrivate::FSkyLightRotations Result =
        WorldEnvManagerPrivate::CalculateLightRotations(Data);

    bool bLowQualityShading = false;
    if (const UGameManagerSubSystem* GameManager = SubSystem.Get())
    {
        if (const UGameSettings* Settings = GameManager->GetGameSettings())
        {
            bLowQualityShading = (Settings->ShadingQuality == 0 || !Settings->bEnableShadows || Settings->ShadowQuality == 0);
        }
    }

    float SunElevationSin = 0.5f;
    float SunDayFactor = 1.0f;
    if (IsValid(Sun))
    {
        Sun->SetWorldRotation(Result.Sun);
        SunElevationSin = FMath::Clamp(static_cast<float>(-Sun->GetForwardVector().Z), -1.0f, 1.0f);
        // Smooth physical sunrise/sunset attenuation and color temperature shift.
        SunDayFactor = FMath::SmoothStep(-0.04f, 0.18f, SunElevationSin);
        const float MaxSunIntensity = bLowQualityShading ? 12.0f : 20.0f;
        const float TargetSunIntensity = MaxSunIntensity * SunDayFactor;
        if (!FMath::IsNearlyEqual(TargetSunIntensity, LastAppliedSunIntensity, 0.01f))
        {
            Sun->SetIntensity(TargetSunIntensity);
            LastAppliedSunIntensity = TargetSunIntensity;
        }
        const float TempAlpha = FMath::SmoothStep(0.0f, 0.45f, SunElevationSin);
        const float TargetSunTemp = FMath::Lerp(2600.0f, 5800.0f, TempAlpha);
        if (!FMath::IsNearlyEqual(TargetSunTemp, LastAppliedSunTemp, 5.0f))
        {
            Sun->SetTemperature(TargetSunTemp);
            LastAppliedSunTemp = TargetSunTemp;
        }
    }

    float MoonElevationSin = -1.0f;
    if (IsValid(Moon))
    {
        Moon->SetWorldRotation(Result.Moon);
        MoonElevationSin = FMath::Clamp(static_cast<float>(-Moon->GetForwardVector().Z), -1.0f, 1.0f);
        const float NightFactor = 1.0f - FMath::SmoothStep(-0.04f, 0.12f, SunElevationSin);
        // Subtle realistic moonlight intensity, further attenuated under overcast rain/snow clouds
        // so rainy nights stay naturally dark and unoccluded atmospheric moonlight does not blow out exposure.
        const float MoonCloudAtten = FMath::Lerp(1.0f, 0.10f, FMath::SmoothStep(0.25f, 0.90f, CurrentCloudWeatherAlpha));
        const float TargetMoonIntensity = 0.06f * FMath::SmoothStep(0.0f, 0.20f, MoonElevationSin) * NightFactor * MoonCloudAtten;
        if (!FMath::IsNearlyEqual(TargetMoonIntensity, LastAppliedMoonIntensity, 1.0e-4f))
        {
            Moon->SetIntensity(TargetMoonIntensity);
            LastAppliedMoonIntensity = TargetMoonIntensity;
        }
    }

    if (IsValid(SkyLight))
    {
        // Scale ambient hemisphere fill by actual day/night cycle; slightly higher soft fill
        // on Low quality produces clean, readable classic low-spec 3D game shading without harsh darks.
        const float DaySkyIntensity = bLowQualityShading ? 0.85f : 0.50f;
        const float NightSkyIntensity = bLowQualityShading ? 0.18f : 0.14f;
        const float TargetSkyIntensity = FMath::Lerp(NightSkyIntensity, DaySkyIntensity, SunDayFactor);
        if (!FMath::IsNearlyEqual(TargetSkyIntensity, LastAppliedSkyLightIntensity, 0.005f))
        {
            SkyLight->SetIntensity(TargetSkyIntensity);
            SkyLight->SetLowerHemisphereColor(FMath::Lerp(
                FLinearColor(0.008f, 0.010f, 0.016f, 1.0f),
                FLinearColor(0.08f, 0.09f, 0.11f, 1.0f),
                SunDayFactor));
            LastAppliedSkyLightIntensity = TargetSkyIntensity;
        }
    }

    CurrentSunElevationSin = SunElevationSin;
    CurrentMoonElevationSin = MoonElevationSin;
    UpdateSkyMaterialParameters(SunElevationSin, MoonElevationSin);
    UpdatePhysicalUnderwaterColors(SunElevationSin, false);
}

void AWorldEnvManager::EnsureSkyMaterialInstances()
{
    if (!IsValid(Skybox)) return;
    SkyMaterialInstances.SetNum(Skybox->GetNumMaterials());
    for (int32 Index = 0; Index < SkyMaterialInstances.Num(); ++Index)
    {
        UMaterialInterface* Source = Skybox->GetMaterial(Index);
        if (SkyMaterialInstances[Index] == Source && IsValid(Source)) continue;
        auto* SourceMID = Cast<UMaterialInstanceDynamic>(Source);
        UMaterialInterface* Parent = SourceMID ? SourceMID->Parent.Get() : Source;
        while (const UMaterialInstanceDynamic* NestedMID = Cast<UMaterialInstanceDynamic>(Parent))
        {
            Parent = NestedMID->Parent.Get();
        }
        auto* MID = IsValid(Parent) ? UMaterialInstanceDynamic::Create(Parent, this) : nullptr;
        if (!MID) { SkyMaterialInstances[Index] = nullptr; continue; }
        if (SourceMID) MID->CopyParameterOverrides(SourceMID);
        MID->SetScalarParameterValue(WorldEnvParamNames::Param_MoonSize(), GetEffectiveMoonAngularRadius());
        MID->SetScalarParameterValue(WorldEnvParamNames::Param_SunAngularRadius(), GetEffectiveSunAngularRadius());
        MID->SetScalarParameterValue(WorldEnvParamNames::Param_MoonIntensity(), V3DPhysicalMaterial::MoonIntensity);
        MID->SetScalarParameterValue(WorldEnvParamNames::Param_MoonVisibility(), 0.0f);
        MID->SetScalarParameterValue(WorldEnvParamNames::Param_SunVisibility(), 0.0f);
        MID->SetScalarParameterValue(WorldEnvParamNames::Param_StarIntensity(), V3DPhysicalMaterial::StarIntensity);
        Skybox->SetMaterial(Index, MID);
        SkyMaterialInstances[Index] = MID;
        LastMoonDiskVisibility = LastSunDiskVisibility = LastStarIntensity = -1.0f;
        LastMoonDiskDirection = LastSunDiskDirection = FVector::ZeroVector;
    }
}

float AWorldEnvManager::GetEffectiveSunAngularRadius() const
{
    const float Base = (IsValid(Data) && FMath::IsFinite(Data->SunAngularRadius))
        ? Data->SunAngularRadius
        : (FMath::IsFinite(SunAngularRadius) ? SunAngularRadius : V3DPhysicalMaterial::DefaultSunAngularRadiusRadians);
    const float Scale = FMath::IsFinite(SunSizeScale) ? FMath::Clamp(SunSizeScale, 0.1f, 5.0f) : 1.0f;
    return FMath::Clamp(Base * Scale,
        V3DPhysicalMaterial::MinCelestialAngularRadiusRadians,
        V3DPhysicalMaterial::MaxCelestialAngularRadiusRadians);
}

float AWorldEnvManager::GetEffectiveMoonAngularRadius() const
{
    const float Base = (IsValid(Data) && FMath::IsFinite(Data->MoonAngularRadius))
        ? Data->MoonAngularRadius
        : (FMath::IsFinite(MoonAngularRadius) ? MoonAngularRadius : V3DPhysicalMaterial::DefaultMoonAngularRadiusRadians);
    const float Scale = FMath::IsFinite(MoonSizeScale) ? FMath::Clamp(MoonSizeScale, 0.1f, 5.0f) : 1.0f;
    return FMath::Clamp(Base * Scale,
        V3DPhysicalMaterial::MinCelestialAngularRadiusRadians,
        V3DPhysicalMaterial::MaxCelestialAngularRadiusRadians);
}

void AWorldEnvManager::ApplyCelestialSizes()
{
    const float SunRadius = GetEffectiveSunAngularRadius();
    const float MoonRadius = GetEffectiveMoonAngularRadius();
    const bool bSunRadiusChanged = !FMath::IsNearlyEqual(SunRadius, LastAppliedSunRadius, 1.e-5f);
    const bool bMoonRadiusChanged = !FMath::IsNearlyEqual(MoonRadius, LastAppliedMoonRadius, 1.e-5f);
    if (!bSunRadiusChanged && !bMoonRadiusChanged) return;

    if (bSunRadiusChanged && IsValid(Sun))
    {
        Sun->SetLightSourceAngle(SunRadius * (360.f / PI));
    }
    if (bMoonRadiusChanged && IsValid(Moon))
    {
        Moon->SetLightSourceAngle(MoonRadius * (360.f / PI));
    }
    for (UMaterialInstanceDynamic* MID : SkyMaterialInstances)
    {
        if (!IsValid(MID)) continue;
        if (bSunRadiusChanged) MID->SetScalarParameterValue(WorldEnvParamNames::Param_SunAngularRadius(), SunRadius);
        if (bMoonRadiusChanged) MID->SetScalarParameterValue(WorldEnvParamNames::Param_MoonSize(), MoonRadius);
    }
    LastAppliedSunRadius = SunRadius;
    LastAppliedMoonRadius = MoonRadius;
}

void AWorldEnvManager::UpdateSkyMaterialParameters(const float SunElevationSin, const float MoonElevationSin)
{
    ApplyCelestialSizes();
    const UGameSettings* Setting = SubSystem.IsValid() ? SubSystem->GetGameSettings() : nullptr;
    const bool bAnyCloudLayerEnabled = (!IsValid(Setting) || Setting->bSkyboxCloud) || IsValid(Cloud);
    // Fully occlude stars, moon, and sun behind overcast rain/snow cloud cover.
    const float CelestialCloudAtten = bAnyCloudLayerEnabled
        ? (1.0f - FMath::SmoothStep(0.30f, 0.90f, CurrentCloudWeatherAlpha))
        : 1.0f;
    const float Night = 1.0f - FMath::SmoothStep(-0.08f, 0.08f, SunElevationSin);
    const float MoonVisibility = Night * FMath::SmoothStep(-0.015f, 0.06f, MoonElevationSin) * CelestialCloudAtten;
    const float SunVisibility = FMath::SmoothStep(-0.02f, 0.06f, SunElevationSin) * CelestialCloudAtten;
    const FVector MoonDirection = IsValid(Moon) ? -Moon->GetForwardVector() : FVector::ZeroVector;
    const FVector SunDirection = IsValid(Sun) ? -Sun->GetForwardVector() : FVector::ZeroVector;
    const float Stars = V3DPhysicalMaterial::StarIntensity * Night * CelestialCloudAtten;
    const bool MoonChanged = !FMath::IsNearlyEqual(MoonVisibility, LastMoonDiskVisibility, 1.e-4f);
    const bool SunChanged = !FMath::IsNearlyEqual(SunVisibility, LastSunDiskVisibility, 1.e-4f);
    const bool MoonMoved = !MoonDirection.Equals(LastMoonDiskDirection, 1.e-6);
    const bool SunMoved = !SunDirection.Equals(LastSunDiskDirection, 1.e-6);
    const bool StarsChanged = !FMath::IsNearlyEqual(Stars, LastStarIntensity, 1.e-5f);
    LastAppliedCelestialCloudAtten = CelestialCloudAtten;
    if (!MoonChanged && !SunChanged && !MoonMoved && !SunMoved && !StarsChanged) return;
    static const FName MoonVisName(TEXT("MoonVisibility"));
    static const FName SunVisName(TEXT("SunVisibility"));
    static const FName MoonDirName(TEXT("MoonDirection"));
    static const FName SunDirName(TEXT("SunDirection"));
    static const FName StarIntName(TEXT("StarIntensity"));
    const FLinearColor MoonDirParam(MoonDirection.X, MoonDirection.Y, MoonDirection.Z, 0.0f);
    const FLinearColor SunDirParam(SunDirection.X, SunDirection.Y, SunDirection.Z, 0.0f);
    for (UMaterialInstanceDynamic* MID : SkyMaterialInstances)
    {
        if (!IsValid(MID)) continue;
        if (MoonChanged) MID->SetScalarParameterValue(MoonVisName, MoonVisibility);
        if (SunChanged) MID->SetScalarParameterValue(SunVisName, SunVisibility);
        if (MoonMoved) MID->SetVectorParameterValue(MoonDirName, MoonDirParam);
        if (SunMoved) MID->SetVectorParameterValue(SunDirName, SunDirParam);
        if (StarsChanged) MID->SetScalarParameterValue(StarIntName, Stars);
    }
    LastMoonDiskVisibility = MoonVisibility;
    LastSunDiskVisibility = SunVisibility;
    LastMoonDiskDirection = MoonDirection;
    LastSunDiskDirection = SunDirection;
    LastStarIntensity = Stars;
}

void AWorldEnvManager::UpdatePhysicalUnderwaterColors(const float SunElevationSin, const bool bForceUpdate)
{
    if (!IsValid(OceanPostProcessMaterial))
    {
        return;
    }
    if (!bForceUpdate && FMath::Abs(SunElevationSin - LastAppliedWaterSunElevation) < 0.005f)
    {
        return;
    }
    LastAppliedWaterSunElevation = SunElevationSin;

    // Physically-based clear ocean equilibrium colors derived from Jerlov Type I spectral
    // absorption/scattering modulated by solar elevation and air-water Fresnel transmission.
    const float Daylight = FMath::SmoothStep(-0.06f, 0.25f, SunElevationSin);
    const float CosAir = FMath::Clamp(SunElevationSin, 0.0f, 1.0f);
    const float OneMinusCos = 1.0f - CosAir;
    const float Fresnel = 0.0204f + (1.0f - 0.0204f) * FMath::Pow(OneMinusCos, 5.0f);
    const float SurfaceTrans = 1.0f - Fresnel;
    const float LightScale = Daylight * SurfaceTrans;

    // Average daytime marine ambient equilibrium (prevents sudden darkening upon entering water).
    const FLinearColor PhysicalFogAmbient(
        0.024f * LightScale,
        0.068f * LightScale,
        0.125f * LightScale,
        1.0f);
    // Match Fog Scatter Color closely to Fog Ambient Color so MF_UnderWater's legacy
    // DotProduct(Camera, Sun) clamp never introduces a hard diagonal crease at 90 deg from the sun.
    const FLinearColor PhysicalFogScatter = PhysicalFogAmbient;
    // Soft sunlit waterline meniscus band.
    const FLinearColor PhysicalBandColor(
        0.055f * LightScale,
        0.135f * LightScale,
        0.235f * LightScale,
        1.0f);
    // Warm sunlit-ivory to golden shaft base tint (Beer-Lambert extinction in Underwater.ush shifts with depth).
    const float WarmShift = FMath::SmoothStep(0.0f, 0.35f, SunElevationSin);
    const FLinearColor PhysicalShaftColor(
        FMath::Lerp(1.00f, 0.96f, WarmShift) * Daylight,
        FMath::Lerp(0.84f, 0.98f, WarmShift) * Daylight,
        FMath::Lerp(0.62f, 0.94f, WarmShift) * Daylight,
        1.0f);

    OceanPostProcessMaterial->SetVectorParameterValue(TEXT("Fog Ambient Color"), PhysicalFogAmbient);
    OceanPostProcessMaterial->SetVectorParameterValue(TEXT("Fog Scatter Color"), PhysicalFogScatter);
    OceanPostProcessMaterial->SetVectorParameterValue(TEXT("Band Color"), PhysicalBandColor);
    OceanPostProcessMaterial->SetVectorParameterValue(WorldEnvParamNames::Param_ShaftColor(), PhysicalShaftColor);
    OceanPostProcessMaterial->SetScalarParameterValue(TEXT("Scattering Aniso"), 0.0f);
    OceanPostProcessMaterial->SetScalarParameterValue(WorldEnvParamNames::Param_DistortionIntensity(), 0.05f);
}

void AWorldEnvManager::UpdateFoliageInteractors(const float DeltaTime)
{
    UWorld* World = GetWorld();
    if (!IsValid(World))
    {
        return;
    }

    static const FName InteractorNames[4] = {
        TEXT("FoliageInteractor0"),
        TEXT("FoliageInteractor1"),
        TEXT("FoliageInteractor2"),
        TEXT("FoliageInteractor3")
    };

    FLinearColor FoliageSlots[4] = {
        FLinearColor::Transparent, FLinearColor::Transparent,
        FLinearColor::Transparent, FLinearColor::Transparent
    };
    int32 SlotIndex = 0;

    // Evaluates whether an actor's actual collider intersects the water surface plane,
    // returning the waterline center, collider radius, vertical waterline immersion factor, and size factor.
    UWaterQuerySubsystem* WaterQuery = UWaterQuerySubsystem::Get(this);
    auto EvaluateWaterSurfaceIntersection = [WaterQuery](
        const AActor* Actor,
        FVector& OutSurfaceCenter,
        float& OutColliderRadius,
        float& OutWaterlineFactor,
        float& OutSizeFactor) -> bool
    {
        if (!IsValid(Actor) || !IsValid(WaterQuery))
        {
            return false;
        }

        FVector Center = Actor->GetActorLocation();
        double MinZ = Center.Z;
        double MaxZ = Center.Z;
        float Radius2D = 34.0f;

        if (const ACharacter* Character = Cast<ACharacter>(Actor))
        {
            if (const UCapsuleComponent* Capsule = Character->GetCapsuleComponent(); IsValid(Capsule))
            {
                Center = Capsule->GetComponentLocation();
                const float HalfHeight = Capsule->GetScaledCapsuleHalfHeight();
                const float CapRadius = Capsule->GetScaledCapsuleRadius();
                MinZ = Center.Z - HalfHeight;
                MaxZ = Center.Z + HalfHeight;
                Radius2D = CapRadius;
            }
        }
        else
        {
            FBox ColliderBounds = Actor->GetComponentsBoundingBox(false);
            if (!ColliderBounds.IsValid)
            {
                ColliderBounds = Actor->GetComponentsBoundingBox(true);
            }
            if (!ColliderBounds.IsValid)
            {
                return false;
            }
            Center = ColliderBounds.GetCenter();
            MinZ = ColliderBounds.Min.Z;
            MaxZ = ColliderBounds.Max.Z;
            const FVector Extent = ColliderBounds.GetExtent();
            Radius2D = static_cast<float>(Extent.Size2D());
        }

        if (Center.ContainsNaN() || !FMath::IsFinite(MinZ) || !FMath::IsFinite(MaxZ))
        {
            return false;
        }

        // Probe water at the bottom of the collider so wading/floating actors whose center is above
        // the waterline are detected accurately, while airborne actors above water return false.
        constexpr double SurfaceToleranceCm = 6.0;
        const FVector ProbeLocation(Center.X, Center.Y, MinZ + SurfaceToleranceCm);
        FWaterQueryResult WaterSample;
        if (!WaterQuery->QueryWaterAtLocation(
                ProbeLocation, EWaterQueryMode::Strict, EWaterQueryPurpose::Interaction, WaterSample)
            || !WaterSample.bInWater)
        {
            return false;
        }

        const double SurfaceZ = static_cast<double>(WaterSample.SurfaceZ);
        if (MinZ > SurfaceZ + SurfaceToleranceCm || MaxZ < SurfaceZ - SurfaceToleranceCm)
        {
            return false;
        }

        // Scale wake intensity smoothly by where the waterline cuts the collider vertically:
        // strongest when cleanly straddling the waterline, weaker when barely grazing bottom or nearly submerged.
        const double SpanZ = FMath::Max(MaxZ - MinZ, 12.0);
        const float NormalizedDepth = FMath::Clamp(static_cast<float>((SurfaceZ - MinZ) / SpanZ), 0.0f, 1.0f);
        const float EntryFade = FMath::SmoothStep(0.0f, 0.24f, NormalizedDepth);
        const float SubmergeFade = 1.0f - FMath::SmoothStep(0.76f, 1.02f, NormalizedDepth);
        OutWaterlineFactor = FMath::Clamp(EntryFade * SubmergeFade, 0.14f, 1.0f);

        OutSurfaceCenter = FVector(Center.X, Center.Y, SurfaceZ);
        OutColliderRadius = FMath::Clamp(Radius2D, 14.0f, 380.0f);
        // Scale wake intensity smoothly with collider horizontal size (small props subtler, vehicles/boats stronger).
        OutSizeFactor = FMath::Clamp(FMath::Sqrt(OutColliderRadius / 48.0f), 0.42f, 1.50f);
        return true;
    };

    // Slot 0: Player pawn drives foliage bending everywhere.
    FVector ReferenceLocation = FVector::ZeroVector;
    APawn* PlayerPawn = UGameplayStatics::GetPlayerPawn(this, 0);
    if (IsValid(PlayerPawn))
    {
        ReferenceLocation = PlayerPawn->GetActorLocation();
        float PlayerFoliageRadius = 115.0f;
        if (const AVehiclePawn* PlayerVehicle = Cast<AVehiclePawn>(PlayerPawn))
        {
            const FBox VehicleBounds = PlayerVehicle->GetComponentsBoundingBox(true);
            if (VehicleBounds.IsValid)
            {
                const float Extent2D = static_cast<float>(VehicleBounds.GetExtent().Size2D());
                PlayerFoliageRadius = FMath::Clamp(Extent2D + 45.0f, 115.0f, 340.0f);
            }
        }
        FoliageSlots[SlotIndex] = FLinearColor(ReferenceLocation.X, ReferenceLocation.Y, ReferenceLocation.Z, PlayerFoliageRadius);
        ++SlotIndex;
    }
    else if (const APlayerCameraManager* CameraManager = UGameplayStatics::GetPlayerCameraManager(this, 0); IsValid(CameraManager))
    {
        ReferenceLocation = CameraManager->GetCameraLocation();
    }

    // Throttled (~6.7 Hz) discovery of up to 16 nearest ADynamicActor / AVehiclePawn around the player.
    bool bNeedsDynamicRescan = false;
    for (int32 DynIdx = 0; DynIdx < TrackedDynamicInteractorCount; ++DynIdx)
    {
        if (!TrackedDynamicInteractors[DynIdx].Actor.IsValid())
        {
            bNeedsDynamicRescan = true;
            break;
        }
    }
    const float SafeDt = FMath::Clamp(DeltaTime, 0.0f, 0.1f);
    FoliageInteractorScanAccumulator += SafeDt;
    if (bNeedsDynamicRescan || FoliageInteractorScanAccumulator >= 0.15f)
    {
        FoliageInteractorScanAccumulator = 0.0f;
        TrackedDynamicInteractorCount = 0;
        for (int32 DynIdx = 0; DynIdx < 3; ++DynIdx)
        {
            TrackedDynamicInteractors[DynIdx] = {};
        }

        struct FDynamicCandidate
        {
            AActor* Actor = nullptr;
            double DistSq = 0.0;
        };
        TrackedWaterDynamicActorCount = 0;
        for (int32 WIdx = 0; WIdx < MaxTrackedWaterDynamicActors; ++WIdx)
        {
            TrackedWaterDynamicActors[WIdx].Reset();
        }

        FDynamicCandidate Nearest[MaxTrackedWaterDynamicActors];
        int32 DynCount = 0;
        constexpr double MaxTrackDistSq = 4500.0 * 4500.0;
        auto ConsiderActor = [&](AActor* Candidate)
        {
            if (!IsValid(Candidate) || Candidate == PlayerPawn || Candidate->IsHidden())
            {
                return;
            }
            const FVector Loc = Candidate->GetActorLocation();
            if (Loc.ContainsNaN())
            {
                return;
            }
            const double DistSq = FVector::DistSquared(Loc, ReferenceLocation);
            if (!(DistSq <= MaxTrackDistSq)
                || (DynCount == MaxTrackedWaterDynamicActors && DistSq >= Nearest[MaxTrackedWaterDynamicActors - 1].DistSq))
            {
                return;
            }
            int32 Insert = FMath::Min(DynCount, MaxTrackedWaterDynamicActors - 1);
            while (Insert > 0 && DistSq < Nearest[Insert - 1].DistSq)
            {
                Nearest[Insert] = Nearest[Insert - 1];
                --Insert;
            }
            Nearest[Insert] = {Candidate, DistSq};
            DynCount = FMath::Min(DynCount + 1, MaxTrackedWaterDynamicActors);
        };

        for (TActorIterator<ADynamicActor> It(World); It; ++It)
        {
            ConsiderActor(*It);
        }
        for (TActorIterator<AVehiclePawn> It(World); It; ++It)
        {
            ConsiderActor(*It);
        }

        for (int32 DynIdx = 0; DynIdx < DynCount; ++DynIdx)
        {
            AActor* Actor = Nearest[DynIdx].Actor;
            if (!IsValid(Actor)) continue;
            TrackedWaterDynamicActors[TrackedWaterDynamicActorCount++] = Actor;
            if (TrackedDynamicInteractorCount < 3)
            {
                const FBox Bounds = Actor->GetComponentsBoundingBox(true);
                const float Extent2D = Bounds.IsValid ? static_cast<float>(Bounds.GetExtent().Size2D()) : 40.0f;
                TrackedDynamicInteractors[TrackedDynamicInteractorCount].Actor = Actor;
                TrackedDynamicInteractors[TrackedDynamicInteractorCount].FoliageRadius = FMath::Clamp(Extent2D + 45.0f, 65.0f, 340.0f);
                ++TrackedDynamicInteractorCount;
            }
        }
    }

    for (int32 DynIdx = 0; DynIdx < TrackedDynamicInteractorCount && SlotIndex < 4; ++DynIdx)
    {
        const FTrackedDynamicInteractor& Tracked = TrackedDynamicInteractors[DynIdx];
        const AActor* Actor = Tracked.Actor.Get();
        if (!IsValid(Actor) || Actor->IsHidden()) continue;

        const FVector Loc = Actor->GetActorLocation();
        if (Loc.ContainsNaN()) continue;
        FoliageSlots[SlotIndex] = FLinearColor(Loc.X, Loc.Y, Loc.Z, Tracked.FoliageRadius);
        ++SlotIndex;
    }

    // Push foliage bending slots to ShaderLibrary MPC only when changed.
    if (UMaterialParameterCollectionInstance* Parameters = ResolveShaderLibraryMPCInstance())
    {
        for (int32 i = 0; i < 4; ++i)
        {
            if (!bHasPushedFoliageSlots || !FoliageSlots[i].Equals(LastPushedFoliageSlots[i], 1e-3f))
            {
                Parameters->SetVectorParameterValue(InteractorNames[i], FoliageSlots[i]);
                LastPushedFoliageSlots[i] = FoliageSlots[i];
            }
        }
        bHasPushedFoliageSlots = true;
    }

    // Emit immutable world-fixed isotropic expanding circular ripple packets (Huygens wavelets)
    // from Player + nearby ADynamicActor / AVehiclePawn. Because every packet is anchored at its
    // exact world birth point with zero velocity direction, rotating the player never rotates waves.
    auto EmitWaterWakePulse = [&](
        const FVector& SurfaceCenter,
        const float ColliderRadius,
        const float PeakStrength)
    {
        if (PeakStrength <= 0.01f || ColliderRadius <= 1.0f)
        {
            return;
        }

        FWaterWakePulse Pulse;
        Pulse.OriginX = static_cast<float>(SurfaceCenter.X);
        Pulse.OriginY = static_cast<float>(SurfaceCenter.Y);
        Pulse.WaterSurfaceZ = static_cast<float>(SurfaceCenter.Z);
        Pulse.InitialRadius = FMath::Clamp(ColliderRadius * 0.72f, 12.0f, 260.0f);
        Pulse.AgeSeconds = 0.0f;
        Pulse.WaveSpeed = FMath::Clamp(185.0f + ColliderRadius * 0.50f, 195.0f, 380.0f);
        Pulse.Wavelength = FMath::Clamp(ColliderRadius * 1.10f + 26.0f, 46.0f, 195.0f);
        Pulse.MaxLifetime = FMath::Clamp(2.6f + ColliderRadius * 0.008f, 2.6f, 4.6f);
        Pulse.PeakStrength = FMath::Clamp(PeakStrength, 0.05f, 1.35f);

        if (ActiveWaterWakePulses.Num() < MaxWaterWakePulses)
        {
            ActiveWaterWakePulses.Add(Pulse);
            return;
        }

        // Replace the most faded (oldest/weakest) pulse when the 32-pulse ring is full.
        int32 ReplaceIdx = 0;
        float LowestScore = TNumericLimits<float>::Max();
        for (int32 i = 0; i < ActiveWaterWakePulses.Num(); ++i)
        {
            const FWaterWakePulse& Existing = ActiveWaterWakePulses[i];
            const float LifeRemain = FMath::Max(0.0f, 1.0f - Existing.AgeSeconds / FMath::Max(Existing.MaxLifetime, 0.1f));
            const float Score = Existing.PeakStrength * LifeRemain;
            if (Score < LowestScore)
            {
                LowestScore = Score;
                ReplaceIdx = i;
            }
        }
        ActiveWaterWakePulses[ReplaceIdx] = Pulse;
    };

    for (FWaterWakeEmitterState& Emitter : ActiveWaterWakeEmitters)
    {
        Emitter.bSeenIntersecting = false;
    }

    auto UpdateWakeEmitter = [&](AActor* Actor)
    {
        if (!IsValid(Actor) || Actor->IsHidden()) return;

        FVector SurfaceCenter = FVector::ZeroVector;
        float ColliderRadius = 0.0f;
        float WaterlineFactor = 0.0f;
        float SizeFactor = 1.0f;
        if (!EvaluateWaterSurfaceIntersection(Actor, SurfaceCenter, ColliderRadius, WaterlineFactor, SizeFactor))
        {
            return;
        }

        int32 StateIdx = INDEX_NONE;
        for (int32 i = 0; i < ActiveWaterWakeEmitters.Num(); ++i)
        {
            if (ActiveWaterWakeEmitters[i].Actor.Get() == Actor)
            {
                StateIdx = i;
                break;
            }
        }
        if (StateIdx == INDEX_NONE)
        {
            if (ActiveWaterWakeEmitters.Num() < MaxWaterWakeEmitters)
            {
                StateIdx = ActiveWaterWakeEmitters.Emplace();
            }
            else
            {
                StateIdx = 0;
                for (int32 i = 1; i < ActiveWaterWakeEmitters.Num(); ++i)
                {
                    if (!ActiveWaterWakeEmitters[i].bSeenIntersecting)
                    {
                        StateIdx = i;
                        break;
                    }
                }
                ActiveWaterWakeEmitters[StateIdx] = FWaterWakeEmitterState();
            }
            ActiveWaterWakeEmitters[StateIdx].Actor = Actor;
        }

        FWaterWakeEmitterState& State = ActiveWaterWakeEmitters[StateIdx];
        State.bSeenIntersecting = true;
        State.TimeSinceLastEmit += SafeDt;

        const FVector ActorLoc = Actor->GetActorLocation();
        const FVector2D ActorLocXY = ActorLoc.ContainsNaN()
            ? FVector2D(SurfaceCenter.X, SurfaceCenter.Y)
            : FVector2D(ActorLoc.X, ActorLoc.Y);

        FVector RawVel = Actor->GetVelocity();
        if (RawVel.ContainsNaN()) RawVel = FVector::ZeroVector;
        if (State.bHasLastPos && SafeDt > 1.0e-4f)
        {
            const FVector2D DispXY = ActorLocXY - State.LastActorLocXY;
            if (!DispXY.ContainsNaN() && DispXY.SizeSquared() < 2500.0 * 2500.0)
            {
                const FVector2D DispVelXY = DispXY / static_cast<double>(SafeDt);
                if (DispVelXY.SizeSquared() > RawVel.SizeSquared2D())
                {
                    RawVel.X = DispVelXY.X;
                    RawVel.Y = DispVelXY.Y;
                }
            }
        }

        const float Speed2D = static_cast<float>(RawVel.Size2D());
        const float SpeedZ = FMath::Abs(static_cast<float>(RawVel.Z));
        const float EmitSpacingCm = FMath::Clamp(ColliderRadius * 0.62f, 22.0f, 110.0f);

        bool bShouldEmit = false;
        if (!State.bHasLastPos)
        {
            // Initial splash ring on water entry if moving or plunging into water.
            if (Speed2D >= 18.0f || SpeedZ >= 35.0f)
            {
                bShouldEmit = true;
            }
            State.LastEmitPosXY = ActorLocXY;
        }
        else
        {
            const float DistSinceEmit = static_cast<float>(FVector2D::Distance(ActorLocXY, State.LastEmitPosXY));
            const bool bMovedFarEnough = DistSinceEmit >= EmitSpacingCm && State.TimeSinceLastEmit >= 0.08f;
            const bool bVerticalSplash = SpeedZ >= 42.0f && State.TimeSinceLastEmit >= 0.24f;
            if (bMovedFarEnough || bVerticalSplash)
            {
                bShouldEmit = true;
            }
        }

        if (bShouldEmit)
        {
            const float SpeedFactor = FMath::Clamp(FMath::Max(Speed2D, SpeedZ * 0.78f) / 230.0f, 0.22f, 1.15f);
            const float PeakStrength = FMath::Clamp(SpeedFactor * WaterlineFactor * SizeFactor, 0.12f, 1.35f);
            EmitWaterWakePulse(SurfaceCenter, ColliderRadius, PeakStrength);
            State.LastEmitPosXY = ActorLocXY;
            State.TimeSinceLastEmit = 0.0f;
        }

        State.LastActorLocXY = ActorLocXY;
        State.LastSurfaceZ = SurfaceCenter.Z;
        State.bHasLastPos = true;
    };

    if (IsValid(PlayerPawn))
    {
        UpdateWakeEmitter(PlayerPawn);
    }
    for (int32 WIdx = 0; WIdx < TrackedWaterDynamicActorCount; ++WIdx)
    {
        if (AActor* DynActor = TrackedWaterDynamicActors[WIdx].Get(); IsValid(DynActor))
        {
            UpdateWakeEmitter(DynActor);
        }
    }

    // Prune emitters that left the water surface or were destroyed.
    for (int32 i = ActiveWaterWakeEmitters.Num() - 1; i >= 0; --i)
    {
        if (!ActiveWaterWakeEmitters[i].bSeenIntersecting || !ActiveWaterWakeEmitters[i].Actor.IsValid())
        {
            ActiveWaterWakeEmitters.RemoveAtSwap(i, 1, EAllowShrinking::No);
        }
    }

    // Advance age of all immutable world-fixed wave packets and remove expired packets.
    for (int32 i = ActiveWaterWakePulses.Num() - 1; i >= 0; --i)
    {
        FWaterWakePulse& Pulse = ActiveWaterWakePulses[i];
        Pulse.AgeSeconds += SafeDt;
        if (Pulse.AgeSeconds >= Pulse.MaxLifetime || Pulse.PeakStrength <= 0.005f)
        {
            ActiveWaterWakePulses.RemoveAtSwap(i, 1, EAllowShrinking::No);
        }
    }

    // Sort active pulses by current decayed energy (strongest-first) for both MID slots and 32-pulse data texture.
    TArray<const FWaterWakePulse*, TInlineAllocator<MaxWaterWakePulses>> RenderPulses;
    for (const FWaterWakePulse& Pulse : ActiveWaterWakePulses)
    {
        RenderPulses.Add(&Pulse);
    }
    RenderPulses.Sort([](const FWaterWakePulse& A, const FWaterWakePulse& B)
    {
        const float EnergyA = A.PeakStrength * FMath::Exp(-A.AgeSeconds * 0.72f);
        const float EnergyB = B.PeakStrength * FMath::Exp(-B.AgeSeconds * 0.72f);
        return EnergyA > EnergyB;
    });

    // Pack top 4 strongest world-fixed circular wave packets for AWaterActor MID parameters.
    FLinearColor PackedWaterPos[4];
    FLinearColor PackedWaterVel[4];
    for (int32 i = 0; i < 4; ++i)
    {
        if (i < RenderPulses.Num())
        {
            const FWaterWakePulse& P = *RenderPulses[i];
            const float LifeNorm = FMath::Clamp(P.AgeSeconds / FMath::Max(P.MaxLifetime, 0.1f), 0.0f, 1.0f);
            const float LiveStrength = P.PeakStrength * FMath::Exp(-P.AgeSeconds * 0.72f)
                * (1.0f - FMath::SmoothStep(0.68f, 1.0f, LifeNorm));
            PackedWaterPos[i] = FLinearColor(P.OriginX, P.OriginY, P.WaterSurfaceZ, P.InitialRadius);
            PackedWaterVel[i] = FLinearColor(P.AgeSeconds, P.WaveSpeed, LiveStrength, P.Wavelength);
        }
        else
        {
            PackedWaterPos[i] = FLinearColor::Transparent;
            PackedWaterVel[i] = FLinearColor::Transparent;
        }
    }

    // Broadcast top 4 bodies to AWaterActor MIDs only when dirty.
    ScratchWaterActors.Reset();
    TArray<AWaterActor*>& ActiveWaterActors = ScratchWaterActors;
    if (WaterQuery)
    {
        WaterQuery->GetRegisteredWaterActors(ActiveWaterActors);
        bool bWaterDirty = !bHasPushedWaterSlots || ActiveWaterActors.Num() != LastPushedWaterActorCount;
        if (!bWaterDirty)
        {
            for (int32 i = 0; i < 4; ++i)
            {
                if (!PackedWaterPos[i].Equals(LastPushedWaterPosSlots[i], 1e-3f)
                    || !PackedWaterVel[i].Equals(LastPushedWaterVelSlots[i], 1e-3f))
                {
                    bWaterDirty = true;
                    break;
                }
            }
        }
        if (bWaterDirty)
        {
            for (AWaterActor* Water : ActiveWaterActors)
            {
                if (IsValid(Water))
                {
                    Water->ApplyWaterInteractorParameters(PackedWaterPos, PackedWaterVel);
                }
            }
            for (int32 i = 0; i < 4; ++i)
            {
                LastPushedWaterPosSlots[i] = PackedWaterPos[i];
                LastPushedWaterVelSlots[i] = PackedWaterVel[i];
            }
            LastPushedWaterActorCount = ActiveWaterActors.Num();
            bHasPushedWaterSlots = true;
        }
    }

    // In clear weather, upload ALL up to 32 active world-fixed circular ripple pulses into the
    // 32x2 RGBA32F data texture bound to WeatherRoofDepth on M_Water, signaling Count via -10000 - Count.
    if (UMaterialParameterCollectionInstance* Parameters = ResolveShaderLibraryMPCInstance())
    {
        static const FName SurfaceParamsName(TEXT("WeatherSurfaceParams"));
        static const FName CaptureOriginName(TEXT("WeatherCaptureOrigin"));
        static const FName CaptureParamsName(TEXT("WeatherCaptureParams"));
        FLinearColor SurfaceParams = FLinearColor::Transparent;
        const bool bWeatherSurfaceActive =
            (LastAppliedRainRippleMPC > 0.005f)
            || (Parameters->GetVectorParameterValue(SurfaceParamsName, SurfaceParams)
                && (SurfaceParams.R > 0.001f || SurfaceParams.A > 0.005f));
        const int32 ActiveCount = FMath::Min(RenderPulses.Num(), MaxWaterWakePulses);
        if (ActiveCount > 0 || !bWeatherSurfaceActive)
        {
            FLinearColor LiveOrigin = FLinearColor::Transparent;
            FLinearColor LiveParams = FLinearColor::Transparent;

            if (ActiveCount > 0)
            {
                EnsureWaterInteractorDataTexture();
                if (IsValid(WaterInteractorDataTexture))
                {
                    constexpr int32 TexWidth = MaxWaterWakePulses;
                    constexpr int32 TexHeight = 2;
                    constexpr uint32 SrcBpp = sizeof(FLinearColor);
                    constexpr uint32 SrcPitch = TexWidth * SrcBpp;
                    const int32 RingSlot = WaterTexelRingIndex;
                    WaterTexelRingIndex = (WaterTexelRingIndex + 1) % 3;
                    TSharedPtr<TArray<FLinearColor>, ESPMode::ThreadSafe>& RingBuffer = WaterTexelRing[RingSlot];
                    if (!RingBuffer.IsValid() || RingBuffer->Num() != TexWidth * TexHeight)
                    {
                        RingBuffer = MakeShared<TArray<FLinearColor>, ESPMode::ThreadSafe>();
                        RingBuffer->SetNumZeroed(TexWidth * TexHeight);
                    }
                    else
                    {
                        FMemory::Memzero(RingBuffer->GetData(), static_cast<SIZE_T>(TexWidth * TexHeight) * sizeof(FLinearColor));
                    }

                    FLinearColor* UploadTexels = RingBuffer->GetData();
                    for (int32 i = 0; i < ActiveCount; ++i)
                    {
                        const FWaterWakePulse& P = *RenderPulses[i];
                        const float LifeNorm = FMath::Clamp(P.AgeSeconds / FMath::Max(P.MaxLifetime, 0.1f), 0.0f, 1.0f);
                        const float LiveStrength = P.PeakStrength * FMath::Exp(-P.AgeSeconds * 0.72f)
                            * (1.0f - FMath::SmoothStep(0.68f, 1.0f, LifeNorm));
                        UploadTexels[i] = FLinearColor(
                            P.OriginX,
                            P.OriginY,
                            P.WaterSurfaceZ,
                            P.InitialRadius);
                        UploadTexels[TexWidth + i] = FLinearColor(
                            P.AgeSeconds,
                            P.WaveSpeed,
                            LiveStrength,
                            P.Wavelength);
                    }

                    static const FUpdateTextureRegion2D FullRegion(0, 0, 0, 0, TexWidth, TexHeight);
                    TSharedPtr<TArray<FLinearColor>, ESPMode::ThreadSafe> KeepAlive = RingBuffer;
                    WaterInteractorDataTexture->UpdateTextureRegions(
                        0, 1, &FullRegion, SrcPitch, SrcBpp, reinterpret_cast<uint8*>(UploadTexels),
                        [KeepAlive](uint8*, const FUpdateTextureRegion2D*) mutable
                        {
                            KeepAlive.Reset();
                        });

                    for (AWaterActor* Water : ActiveWaterActors)
                    {
                        if (IsValid(Water))
                        {
                            Water->ApplyWeatherRoofDepthTexture(WaterInteractorDataTexture.Get());
                        }
                    }

                    // Signal -20000 - Count during rain so WaterSurface.ush evaluates BOTH
                    // water interaction wakes and rain ripples simultaneously.
                    const float ModeBase = bWeatherSurfaceActive ? -20000.0f : -10000.0f;
                    LiveOrigin = FLinearColor(
                        static_cast<float>(ReferenceLocation.X),
                        static_cast<float>(ReferenceLocation.Y),
                        static_cast<float>(ReferenceLocation.Z),
                        ModeBase - static_cast<float>(ActiveCount));
                }
            }

            if (!bHasPushedClearWaterMPC
                || !LiveOrigin.Equals(LastPushedClearWaterOriginMPC, 1e-3f)
                || !LiveParams.Equals(LastPushedClearWaterParamsMPC, 1e-3f))
            {
                Parameters->SetVectorParameterValue(CaptureOriginName, LiveOrigin);
                Parameters->SetVectorParameterValue(CaptureParamsName, LiveParams);
                LastPushedClearWaterOriginMPC = LiveOrigin;
                LastPushedClearWaterParamsMPC = LiveParams;
                bHasPushedClearWaterMPC = true;
            }
        }
        else
        {
            if (bHasPushedClearWaterMPC)
            {
                // Release WeatherCaptureOrigin back to WeatherSurfaceComponent and restore roof depth RT on water.
                Parameters->SetVectorParameterValue(CaptureOriginName, FLinearColor::Transparent);
                UTextureRenderTarget2D* WeatherRoofRT = nullptr;
                if (UGameInstance* GI = IsValid(World) ? World->GetGameInstance() : nullptr; IsValid(GI))
                {
                    if (const UWeatherSubsystem* WeatherSub = GI->GetSubsystem<UWeatherSubsystem>())
                    {
                        WeatherRoofRT = WeatherSub->GetRoofDepthRenderTarget();
                    }
                }
                for (AWaterActor* Water : ActiveWaterActors)
                {
                    if (IsValid(Water))
                    {
                        Water->ApplyWeatherRoofDepthTexture(WeatherRoofRT);
                    }
                }
                bHasPushedClearWaterMPC = false;
            }
        }
    }
}

void AWorldEnvManager::EnsureWaterInteractorDataTexture()
{
    if (IsValid(WaterInteractorDataTexture))
    {
        return;
    }

    UTexture2D* Tex = UTexture2D::CreateTransient(MaxWaterWakePulses, 2, PF_A32B32G32R32F);
    if (!IsValid(Tex) || !Tex->GetPlatformData() || Tex->GetPlatformData()->Mips.IsEmpty())
    {
        return;
    }

    FTexture2DMipMap& Mip = Tex->GetPlatformData()->Mips[0];
    if (void* Pixels = Mip.BulkData.Lock(LOCK_READ_WRITE))
    {
        FMemory::Memzero(Pixels, static_cast<SIZE_T>(MaxWaterWakePulses * 2) * sizeof(FLinearColor));
        Mip.BulkData.Unlock();
    }
    Tex->NeverStream = true;
    Tex->SRGB = false;
    Tex->Filter = TF_Nearest;
    Tex->AddressX = TA_Clamp;
    Tex->AddressY = TA_Clamp;
    Tex->UpdateResource();
    WaterInteractorDataTexture = Tex;
}

void AWorldEnvManager::UpdateAdaptiveRayTracingBudget(const float DeltaTime)
{
    const float SafeDt = FMath::IsFinite(DeltaTime) ? FMath::Clamp(DeltaTime, 0.0f, 0.25f) : 0.016f;
    SmoothedRTFrameMs = FMath::Lerp(SmoothedRTFrameMs, SafeDt * 1000.0f, 0.08f);
    RTBudgetPollAccumulator += SafeDt;
    if (RTBudgetPollAccumulator < 1.50f)
    {
        return;
    }
    RTBudgetPollAccumulator = 0.0f;

    const UGameSettings* Settings = SubSystem.IsValid() ? SubSystem->GetGameSettings() : nullptr;
    if (!IsValid(Settings) || !Settings->bRayTracing || !Settings->bAdaptiveRayTracingBudget || !IsRayTracingEnabled())
    {
        return;
    }

    // Estimate combined VRAM + scene draw-call + frame-time pressure without disabling Ray Tracing.
    float VramPressure = 0.0f;
    FTextureMemoryStats TexStats;
    RHIGetTextureMemoryStats(TexStats);
    if (TexStats.DedicatedVideoMemory > 0 && TexStats.StreamingMemorySize > 0)
    {
        const double UsageRatio = static_cast<double>(TexStats.StreamingMemorySize) / static_cast<double>(TexStats.DedicatedVideoMemory);
        // Ramp pressure smoothly from 55% to 88% dedicated VRAM streaming footprint so RT geometry budget never overflows.
        VramPressure = FMath::Clamp(static_cast<float>((UsageRatio - 0.55) / 0.33), 0.0f, 1.0f);
    }

    const float DrawCallPressure = FMath::Clamp((static_cast<float>(GNumDrawCallsRHI[0]) - 2500.0f) / 4500.0f, 0.0f, 1.0f);
    const float FrameTimePressure = FMath::Clamp((SmoothedRTFrameMs - 20.0f) / 20.0f, 0.0f, 1.0f);
    const float TargetPressure = FMath::Max3(VramPressure, DrawCallPressure * 0.85f, FrameTimePressure * 0.70f);

    // Asymmetric smoothing: react quickly to memory/geometry spikes, recover gradually to avoid flicker.
    const float Alpha = (TargetPressure > RTBudgetPressure) ? 0.35f : 0.12f;
    RTBudgetPressure = FMath::Clamp(FMath::Lerp(RTBudgetPressure, TargetPressure, Alpha), 0.0f, 1.0f);

    const int32 ShadingQ = FMath::Clamp(Settings->ShadingQuality, 0, 3);
    const float BaseRadius = FMath::Clamp(Settings->GetEffectiveShadowDistanceCentimeters(), 15000.0f, 35000.0f);
    const float BaseAngle = (ShadingQ >= 3) ? 1.0f : (ShadingQ == 2 ? 1.25f : 1.5f);
    const int32 BaseMaxBuiltPrims = (ShadingQ >= 3) ? 250000 : 150000;
    const int32 BaseMaxIterations = (ShadingQ >= 3) ? 8192 : 4096;

    const int32 DesiredRadius = FMath::RoundToInt(FMath::Lerp(BaseRadius, 8000.0f, RTBudgetPressure) / 500.0f) * 500;
    const float DesiredAngle = FMath::RoundToFloat(FMath::Lerp(BaseAngle, 4.0f, RTBudgetPressure) * 4.0f) * 0.25f;
    const int32 DesiredMaxBuiltPrims = FMath::RoundToInt(FMath::Lerp(static_cast<float>(BaseMaxBuiltPrims), 50000.0f, RTBudgetPressure) / 10000.0f) * 10000;
    const int32 DesiredMaxIterations = FMath::RoundToInt(FMath::Lerp(static_cast<float>(BaseMaxIterations), 2048.0f, RTBudgetPressure) / 512.0f) * 512;

    int32 DesiredFarField = LastAppliedRTFarField;
    if (ShadingQ < 3)
    {
        DesiredFarField = 0;
    }
    else if (DesiredFarField < 0)
    {
        DesiredFarField = (RTBudgetPressure < 0.55f) ? 1 : 0;
    }
    else if (DesiredFarField == 1 && RTBudgetPressure >= 0.55f)
    {
        DesiredFarField = 0;
    }
    else if (DesiredFarField == 0 && RTBudgetPressure <= 0.35f)
    {
        DesiredFarField = 1;
    }

    auto FindCachedRTBudgetCVar = [](const TCHAR* Name) -> IConsoleVariable*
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
    };
    // Match UGameSettings's ECVF_SetByGameOverride priority so adaptive RT budget updates apply cleanly
    // without SetByGameSetting priority-conflict warnings while still respecting console/CLI overrides.
    auto SetIntCVar = [&FindCachedRTBudgetCVar](const TCHAR* Name, int32 Value)
    {
        if (IConsoleVariable* CVar = FindCachedRTBudgetCVar(Name))
        {
            if ((CVar->GetFlags() & ECVF_SetByMask) <= ECVF_SetByGameOverride && CVar->GetInt() != Value)
            {
                CVar->Set(Value, ECVF_SetByGameOverride);
            }
        }
    };
    auto SetFloatCVar = [&FindCachedRTBudgetCVar](const TCHAR* Name, float Value)
    {
        if (IConsoleVariable* CVar = FindCachedRTBudgetCVar(Name))
        {
            if ((CVar->GetFlags() & ECVF_SetByMask) <= ECVF_SetByGameOverride
                && !FMath::IsNearlyEqual(CVar->GetFloat(), Value, 1.e-4f))
            {
                CVar->Set(Value, ECVF_SetByGameOverride);
            }
        }
    };

    // Dynamically scale RT geometry memory budget (minimum 1024 MiB) so always-resident
    // RT geometry stays well below UE's 20% budget warning threshold without stalling streaming.
    int32 BaseMemoryBudgetMB = 1024;
    if (TexStats.DedicatedVideoMemory > 0)
    {
        const int64 DedicatedMB = TexStats.DedicatedVideoMemory / (1024LL * 1024LL);
        BaseMemoryBudgetMB = FMath::Clamp(static_cast<int32>(DedicatedMB / 6), 1024, 2048);
    }
    const int32 DesiredMemoryBudgetMB = FMath::Clamp(
        FMath::RoundToInt(FMath::Lerp(static_cast<float>(BaseMemoryBudgetMB), 1024.0f, VramPressure) / 64.0f) * 64,
        1024, 2048);
    if (DesiredMemoryBudgetMB != LastAppliedRTMemoryBudgetMB)
    {
        SetIntCVar(TEXT("r.RayTracing.Geometry.MemoryBudget"), DesiredMemoryBudgetMB);
        SetIntCVar(TEXT("r.RayTracing.Streaming.MemoryBudget"), DesiredMemoryBudgetMB);
        LastAppliedRTMemoryBudgetMB = DesiredMemoryBudgetMB;
    }

    // Hold RT/Lumen visual transitions while weather surface decals are still active or fading out
    // so Lumen surface-cache / FarField switches never flash receding weather decals white.
    bool bWeatherDecalStillActive = false;
    if (UWorld* World = GetWorld())
    {
        if (UGameInstance* GI = World->GetGameInstance(); IsValid(GI))
        {
            if (const UWeatherSubsystem* WeatherSub = GI->GetSubsystem<UWeatherSubsystem>())
            {
                bWeatherDecalStillActive = WeatherSub->HasActiveSurfaceDeposits();
            }
        }
    }
    if (bWeatherDecalStillActive)
    {
        return;
    }

    if (DesiredRadius != LastAppliedRTRadius)
    {
        SetIntCVar(TEXT("r.RayTracing.Culling.Radius"), DesiredRadius);
        SetIntCVar(TEXT("r.RayTracing.Geometry.InstancedStaticMeshes.CullClusterRadius"), DesiredRadius);
        LastAppliedRTRadius = DesiredRadius;
    }
    if (!FMath::IsNearlyEqual(DesiredAngle, LastAppliedRTAngle, 0.05f))
    {
        SetFloatCVar(TEXT("r.RayTracing.Culling.Angle"), DesiredAngle);
        LastAppliedRTAngle = DesiredAngle;
    }
    if (DesiredMaxBuiltPrims != LastAppliedRTMaxBuiltPrims)
    {
        SetIntCVar(TEXT("r.RayTracing.Geometry.MaxBuiltPrimitivesPerFrame"), DesiredMaxBuiltPrims);
        LastAppliedRTMaxBuiltPrims = DesiredMaxBuiltPrims;
    }
    if (DesiredMaxIterations != LastAppliedRTMaxIterations)
    {
        SetIntCVar(TEXT("r.Lumen.HardwareRayTracing.MaxIterations"), DesiredMaxIterations);
        LastAppliedRTMaxIterations = DesiredMaxIterations;
    }
    if (DesiredFarField != LastAppliedRTFarField)
    {
        SetIntCVar(TEXT("r.Lumen.Reflections.HardwareRayTracing.FarField"), DesiredFarField);
        LastAppliedRTFarField = DesiredFarField;
    }
}

void AWorldEnvManager::UpdateUnderwaterLightShafts()
{
    check(IsInGameThread());
    if (!bShaftDefaultsCaptured)
    {
        // Capture after Blueprint defaults have been applied, before the first water transition.
        bAboveWaterSunOcclusion = IsValid(Sun) && Sun->bEnableLightShaftOcclusion;
        bAboveWaterSunBloom = IsValid(Sun) && Sun->bEnableLightShaftBloom;
        bAboveWaterMoonOcclusion = IsValid(Moon) && Moon->bEnableLightShaftOcclusion;
        bAboveWaterMoonBloom = IsValid(Moon) && Moon->bEnableLightShaftBloom;
        bShaftDefaultsCaptured = true;
    }
    const bool bHasOcean = bRenderingActive && IsValid(Data) && Data->bOcean;
    if (!bHasOcean && !bLastShaftOceanActive && !bUnderwaterScreenShaftsSuppressed)
    {
        return;
    }
    const APlayerCameraManager* Camera = bHasOcean ? UGameplayStatics::GetPlayerCameraManager(this, 0) : nullptr;
    const bool bOceanActive = bHasOcean && IsValid(Camera);
    const float OceanHeight = IsValid(Data) && FMath::IsFinite(Data->OceanHeightCm)
        ? static_cast<float>(Data->OceanHeightCm) : 0.0f;
    if (IsValid(OceanPostProcessMaterial) && IsValid(PostProcess))
    {
        const bool bEnableUnderwaterPP = bOceanActive
            && IsValid(Camera)
            && (Camera->GetCameraLocation().Z <= static_cast<double>(OceanHeight) + 150.0);
        const float DesiredUnderwaterWeight = bEnableUnderwaterPP ? 1.0f : 0.0f;
        if (!FMath::IsNearlyEqual(LastUnderwaterPPWeight, DesiredUnderwaterWeight, 1e-3f))
        {
            PostProcess->AddOrUpdateBlendable(OceanPostProcessMaterial, DesiredUnderwaterWeight);
            LastUnderwaterPPWeight = DesiredUnderwaterWeight;
        }
    }
    const bool bSuppress = V3DUnderwaterRender::SuppressScreenShafts(bOceanActive,
        IsValid(OceanPostProcessMaterial), IsValid(Camera) ? Camera->GetCameraLocation().Z : 0.0,
        OceanHeight, bUnderwaterScreenShaftsSuppressed);

    int32 EffectiveEffectsQuality = 2;
    int32 EffectivePostProcessQuality = 2;
    static const IConsoleVariable* EffectsCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("sg.EffectsQuality"));
    static const IConsoleVariable* PostCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("sg.PostProcessQuality"));
    if (EffectsCVar)
    {
        EffectiveEffectsQuality = EffectsCVar->GetInt();
    }
    if (PostCVar)
    {
        EffectivePostProcessQuality = PostCVar->GetInt();
    }
    bool bUserAllowsUnderwaterShafts = true;
    if (UGameManagerSubSystem* GameManager = SubSystem.Get())
    {
        if (const UGameSettings* Settings = GameManager->GetGameSettings())
        {
            EffectiveEffectsQuality = FMath::Min(EffectiveEffectsQuality, Settings->EffectsQuality);
            EffectivePostProcessQuality = FMath::Min(EffectivePostProcessQuality, Settings->PostProcessingQuality);
            bUserAllowsUnderwaterShafts = Settings->bUnderwaterShafts;
        }
    }
    const bool bShaftsEnabled = bOceanActive && bUserAllowsUnderwaterShafts
        && V3DUnderwaterRender::AllowUnderwaterShafts(EffectiveEffectsQuality, EffectivePostProcessQuality);

    if (IsValid(OceanCausticsDecal))
    {
        const bool bShowOceanCaustics = bOceanActive && IsValid(OceanCausticsDecalMaterial);
        if (OceanCausticsDecal->IsVisible() != bShowOceanCaustics)
        {
            OceanCausticsDecal->SetVisibility(bShowOceanCaustics, true);
            OceanCausticsDecal->SetHiddenInGame(!bShowOceanCaustics, true);
        }
        if (bShowOceanCaustics && IsValid(Camera))
        {
            // Snap horizontally in 5 m increments; only mutate transform & bounds when the snapped cell changes.
            const FVector CamLoc = Camera->GetCameraLocation();
            if (!CamLoc.ContainsNaN())
            {
                const FVector DesiredLoc(
                    FMath::GridSnap(CamLoc.X, 500.0),
                    FMath::GridSnap(CamLoc.Y, 500.0),
                    OceanHeight - 3950.0);
                if (!OceanCausticsDecal->GetComponentLocation().Equals(DesiredLoc, 1.0))
                {
                    OceanCausticsDecal->SetWorldLocation(DesiredLoc);
                    OceanCausticsDecal->UpdateBounds();
                    OceanCausticsDecal->MarkRenderStateDirty();
                }
            }
        }
    }
    if (IsValid(UnderwaterShaftOcclusion))
    {
        const bool bShaftConfigChanged = (LastConfiguredShaftMaterial.Get() != OceanPostProcessMaterial.Get())
            || (bLastShaftOceanActive != bShaftsEnabled)
            || !FMath::IsNearlyEqual(LastShaftOceanHeight, OceanHeight, 0.1f);
        if (bShaftConfigChanged)
        {
            UnderwaterShaftOcclusion->Configure(OceanPostProcessMaterial, Sun, bShaftsEnabled, OceanHeight);
            LastConfiguredShaftMaterial = OceanPostProcessMaterial;
            bLastShaftOceanActive = bShaftsEnabled;
            LastShaftOceanHeight = OceanHeight;
        }
    }
    if (bSuppress == bUnderwaterScreenShaftsSuppressed) return;
    bUnderwaterScreenShaftsSuppressed = bSuppress;
    // UE's radial SceneDepth occlusion cannot distinguish the water plane from a wall. It
    // would apply a second, shifted silhouette over the new water volume integration.
    if (IsValid(Sun))
    {
        Sun->SetEnableLightShaftOcclusion(!bSuppress && bAboveWaterSunOcclusion);
        Sun->SetEnableLightShaftBloom(!bSuppress && bAboveWaterSunBloom);
    }
    if (IsValid(Moon))
    {
        Moon->SetEnableLightShaftOcclusion(!bSuppress && bAboveWaterMoonOcclusion);
        Moon->SetEnableLightShaftBloom(!bSuppress && bAboveWaterMoonBloom);
    }
}
