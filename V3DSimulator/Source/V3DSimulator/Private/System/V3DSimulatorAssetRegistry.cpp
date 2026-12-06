// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#include "System/V3DSimulatorAssetRegistry.h"
#include "Character/CharacterAnimInstance.h"
#include "Engine/Font.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialParameterCollection.h"
#include "NiagaraSystem.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "UI/BuildStatusWidget.h"
#include "UI/CreatorHUDWidget.h"
#include "UI/DebugHUDWidget.h"
#include "UI/LoadingHUDWidget.h"
#include "UI/MainWorldWidget.h"
#include "UI/PauseMenuWidget.h"
#include "UI/ProjectSelectionWidget.h"
#include "UI/SettingsMenuWidget.h"
#include "UI/WorldSelectionWidget.h"

UV3DSimulatorAssetRegistry::UV3DSimulatorAssetRegistry(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
    // Default all UI screens to their native C++ classes instead of hardcoded asset paths.
    // Content assets (materials, maps, fonts, meshes) are assigned via Blueprint subclass defaults.
    EnsureMenuDefaults();
}

void UV3DSimulatorAssetRegistry::EnsureMenuDefaults()
{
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
        StartMenuWidgetClass = TSoftClassPtr<UMainWorldWidget>(UMainWorldWidget::StaticClass());
    if (WorldSelectionWidgetClass.IsNull())
        WorldSelectionWidgetClass = TSoftClassPtr<UWorldSelectionWidget>(UWorldSelectionWidget::StaticClass());
    if (SettingsMenuWidgetClass.IsNull())
        SettingsMenuWidgetClass = TSoftClassPtr<USettingsMenuWidget>(USettingsMenuWidget::StaticClass());
    if (ProjectSelectionWidgetClass.IsNull())
        ProjectSelectionWidgetClass = TSoftClassPtr<UProjectSelectionWidget>(UProjectSelectionWidget::StaticClass());
    if (DefaultCharacterAnimInstanceClass.IsNull())
        DefaultCharacterAnimInstanceClass = TSoftClassPtr<UAnimInstance>(UCharacterAnimInstance::StaticClass());
}

namespace
{
    template <typename AssetType>
    AssetType* ResolveSoftAsset(const TSoftObjectPtr<AssetType>& SoftRef)
    {
        if (!IsInGameThread() || IsGarbageCollecting() || SoftRef.IsNull())
        {
            return nullptr;
        }
        if (AssetType* Existing = SoftRef.Get(); IsValid(Existing))
        {
            return Existing;
        }
        return SoftRef.LoadSynchronous();
    }
}

UMaterialInterface* UV3DSimulatorAssetRegistry::ResolveTerrainMaterial() const { return ResolveSoftAsset(TerrainMaterial); }
UMaterialInterface* UV3DSimulatorAssetRegistry::ResolveFoliageMaterial() const { return ResolveSoftAsset(FoliageMaterial); }
UMaterialInterface* UV3DSimulatorAssetRegistry::ResolveDecalMaterial() const { return ResolveSoftAsset(DecalMaterial); }
UMaterialInterface* UV3DSimulatorAssetRegistry::ResolveImpostorMaterial() const { return ResolveSoftAsset(ImpostorMaterial); }
UStaticMesh* UV3DSimulatorAssetRegistry::ResolveImpostorPlaneMesh() const { return ResolveSoftAsset(ImpostorPlaneMesh); }
UPhysicalMaterial* UV3DSimulatorAssetRegistry::ResolveDefaultPhysicalMaterial() const { return ResolveSoftAsset(DefaultPhysicalMaterial); }
UMaterialInterface* UV3DSimulatorAssetRegistry::ResolveDistanceFogPostProcessMaterial() const { return ResolveSoftAsset(DistanceFogPostProcessMaterial); }
UMaterialInterface* UV3DSimulatorAssetRegistry::ResolveWaterDecalMaterial() const { return ResolveSoftAsset(WaterDecalMaterial); }
UMaterialInterface* UV3DSimulatorAssetRegistry::ResolveStaticDecalLightMaterial() const { return ResolveSoftAsset(StaticDecalLightMaterial); }
UMaterialParameterCollection* UV3DSimulatorAssetRegistry::ResolveShaderLibraryMPC() const { return ResolveSoftAsset(ShaderLibraryMPC); }
UFont* UV3DSimulatorAssetRegistry::ResolveMainUIFont() const { return ResolveSoftAsset(MainUIFont); }
UTexture2D* UV3DSimulatorAssetRegistry::ResolveFallbackWhiteTexture() const { return ResolveSoftAsset(FallbackWhiteTexture); }
UMaterialInterface* UV3DSimulatorAssetRegistry::ResolvePlacementGuideMaterial() const { return ResolveSoftAsset(PlacementGuideMaterial); }
UMaterialInterface* UV3DSimulatorAssetRegistry::ResolvePlacementGridMaterial() const { return ResolveSoftAsset(PlacementGridMaterial); }
UMaterialInterface* UV3DSimulatorAssetRegistry::ResolveFallbackTranslucentMaterial() const { return ResolveSoftAsset(FallbackTranslucentMaterial); }
UMaterialInterface* UV3DSimulatorAssetRegistry::ResolveVFXMaterial() const { return ResolveSoftAsset(EffectDefaults.VFXMaterial); }
UNiagaraSystem* UV3DSimulatorAssetRegistry::ResolveVFXSystem() const { return ResolveSoftAsset(EffectDefaults.VFXSystem); }
