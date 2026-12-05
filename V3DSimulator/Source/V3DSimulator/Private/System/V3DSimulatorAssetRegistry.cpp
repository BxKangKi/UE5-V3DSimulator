// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#include "System/V3DSimulatorAssetRegistry.h"
#include "System/V3DTerrain.h"
#include "System/V3DImpostor.h"
#include "Materials/MaterialInterface.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "UI/BuildStatusWidget.h"
#include "UI/CreatorHUDWidget.h"
#include "UI/DebugHUDWidget.h"
#include "UI/LoadingHUDWidget.h"
#include "UI/PauseMenuWidget.h"
#include "UI/MainWorldWidget.h"

UV3DSimulatorAssetRegistry::UV3DSimulatorAssetRegistry(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
    // Preserve top-level screen Blueprint overrides without registering code-only components.
    // These soft paths do not load widget instances while constructing the registry CDO.
    ProjectSelectionWidgetClass = TSoftClassPtr<UProjectSelectionWidget>(
        FSoftObjectPath(TEXT("/Game/Blueprints/UI/WBP_ProjectSelection.WBP_ProjectSelection_C")));
    BuildStatusWidgetClass = TSoftClassPtr<UBuildStatusWidget>(
        FSoftObjectPath(TEXT("/Game/Blueprints/UI/WBP_BuildStatus.WBP_BuildStatus_C")));
    RainWeatherActorClass = TSoftClassPtr<AActor>(FSoftObjectPath(
        TEXT("/ShaderLibrary/Niagara/Weather/BP_Weather.BP_Weather_C")));
    WeatherSurfaceDecalMaterial = TSoftObjectPtr<UMaterialInterface>(FSoftObjectPath(
        TEXT("/ShaderLibrary/Decals/M_WeatherDecal.M_WeatherDecal")));
    OceanPostProcessMaterial = TSoftObjectPtr<UMaterialInterface>(FSoftObjectPath(
        TEXT("/ShaderLibrary/Water/PostProcessing/MPP_UnderWater.MPP_UnderWater")));
    EnsureMenuDefaults();
}

void UV3DSimulatorAssetRegistry::EnsureMenuDefaults()
{
    if (TerrainMaterial.IsNull())
        TerrainMaterial = TSoftObjectPtr<UMaterialInterface>(FSoftObjectPath(V3DTerrain::DefaultMaterialPath));
    if (FoliageMaterial.IsNull())
        FoliageMaterial = TSoftObjectPtr<UMaterialInterface>(FSoftObjectPath(TEXT("/ShaderLibrary/Foliage/M_Foliage.M_Foliage")));
    if (ImpostorMaterial.IsNull())
        ImpostorMaterial = TSoftObjectPtr<UMaterialInterface>(FSoftObjectPath(V3DImpostor::DefaultMaterialPath));
    if (ShaderLibraryMPC.IsNull())
        ShaderLibraryMPC = TSoftObjectPtr<UMaterialParameterCollection>(FSoftObjectPath(
            TEXT("/ShaderLibrary/MPC_ShaderLibrary.MPC_ShaderLibrary")));
    if (SkyboxMesh.IsNull())
        SkyboxMesh = TSoftObjectPtr<UStaticMesh>(FSoftObjectPath(
            TEXT("/ShaderLibrary/Skybox/SM_Skybox.SM_Skybox")));
    if (CreatorHUDWidgetClass.IsNull())
        CreatorHUDWidgetClass = TSoftClassPtr<UCreatorHUDWidget>(UCreatorHUDWidget::StaticClass());
    if (PauseMenuWidgetClass.IsNull())
        PauseMenuWidgetClass = TSoftClassPtr<UPauseMenuWidget>(UPauseMenuWidget::StaticClass());
    if (DebugWidgetClass.IsNull())
        DebugWidgetClass = TSoftClassPtr<UUserWidget>(UDebugHUDWidget::StaticClass());
    if (LoadingWidgetClass.IsNull())
        LoadingWidgetClass = TSoftClassPtr<UUserWidget>(ULoadingHUDWidget::StaticClass());
    if (BuildStatusWidgetClass.IsNull())
        BuildStatusWidgetClass = TSoftClassPtr<UBuildStatusWidget>(UBuildStatusWidget::StaticClass());
    if (MultiplayerMenuWidgetClass.IsNull())
        MultiplayerMenuWidgetClass = TSoftClassPtr<UMainWorldWidget>(UMultiplayerMenuWidget::StaticClass());
    if (StartMenuWidgetClass.IsNull())
        StartMenuWidgetClass = TSoftClassPtr<UMainWorldWidget>(FSoftObjectPath(
            TEXT("/Game/Blueprints/UI/WBP_StartMenu.WBP_StartMenu_C")));
    if (WorldSelectionWidgetClass.IsNull())
        WorldSelectionWidgetClass = TSoftClassPtr<UWorldSelectionWidget>(FSoftObjectPath(
            TEXT("/Game/Blueprints/UI/WBP_WorldSelection.WBP_WorldSelection_C")));
    if (SettingsMenuWidgetClass.IsNull())
        SettingsMenuWidgetClass = TSoftClassPtr<USettingsMenuWidget>(FSoftObjectPath(
            TEXT("/Game/Blueprints/UI/WBP_Settings.WBP_Settings_C")));
    if (ProjectSelectionWidgetClass.IsNull())
        ProjectSelectionWidgetClass = TSoftClassPtr<UProjectSelectionWidget>(FSoftObjectPath(
            TEXT("/Game/Blueprints/UI/WBP_ProjectSelection.WBP_ProjectSelection_C")));
}

UMaterialInterface* UV3DSimulatorAssetRegistry::ResolveTerrainMaterial() const
{
    if (!IsInGameThread() || IsGarbageCollecting() || TerrainMaterial.IsNull())
    {
        return nullptr;
    }

    if (UMaterialInterface* Existing = TerrainMaterial.Get())
    {
        if (IsValid(Existing))
        {
            return Existing;
        }
    }

    return TerrainMaterial.LoadSynchronous();
}

UMaterialInterface* UV3DSimulatorAssetRegistry::ResolveFoliageMaterial() const
{
    if (!IsInGameThread() || IsGarbageCollecting() || FoliageMaterial.IsNull())
    {
        return nullptr;
    }

    if (UMaterialInterface* Existing = FoliageMaterial.Get())
    {
        if (IsValid(Existing))
        {
            return Existing;
        }
    }

    return FoliageMaterial.LoadSynchronous();
}

UMaterialInterface* UV3DSimulatorAssetRegistry::ResolveImpostorMaterial() const
{
    if (!IsInGameThread() || IsGarbageCollecting() || ImpostorMaterial.IsNull())
    {
        return nullptr;
    }

    if (UMaterialInterface* Existing = ImpostorMaterial.Get())
    {
        if (IsValid(Existing))
        {
            return Existing;
        }
    }

    return ImpostorMaterial.LoadSynchronous();
}

UStaticMesh* UV3DSimulatorAssetRegistry::ResolveImpostorPlaneMesh() const
{
    if (!IsInGameThread() || IsGarbageCollecting() || ImpostorPlaneMesh.IsNull())
    {
        return nullptr;
    }

    if (UStaticMesh* Existing = ImpostorPlaneMesh.Get())
    {
        if (IsValid(Existing))
        {
            return Existing;
        }
    }

    return ImpostorPlaneMesh.LoadSynchronous();
}

UPhysicalMaterial* UV3DSimulatorAssetRegistry::ResolveDefaultPhysicalMaterial() const
{
    if (!IsInGameThread() || IsGarbageCollecting() || DefaultPhysicalMaterial.IsNull()) return nullptr;
    if (UPhysicalMaterial* Existing = DefaultPhysicalMaterial.Get()) return Existing;
    return DefaultPhysicalMaterial.LoadSynchronous();
}
