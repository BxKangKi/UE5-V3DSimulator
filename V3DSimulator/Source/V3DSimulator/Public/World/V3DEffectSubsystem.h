// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "V3DRuntimeServices.h"
#include "V3DEffectSubsystem.generated.h"

class UMaterialInstanceDynamic;
class UMaterialInterface;
class UNiagaraComponent;
class UNiagaraSystem;
class UTexture2D;
class FJsonObject;

/**
 * Unified runtime Niagara VFX spawner built around a single master material (M_V3D_VFX)
 * and a single master Niagara system (NS_V3D_VFX) registered in UV3DSimulatorAssetRegistry.
 * Lua scripts and weapon/world JSON configs customize both M_V3D_VFX material parameters
 * (pooled MID) and NS_V3D_VFX simulation parameters (burst or continuous loop) per spawn,
 * and can live-update or stop active effects by handle ID.
 */
UCLASS()
class V3DSIMULATOR_API UV3DEffectSubsystem : public UWorldSubsystem
{
    GENERATED_BODY()

public:
    static UV3DEffectSubsystem* Get(const UObject* WorldContextObject);

    virtual void Deinitialize() override;

    /** Spawns the unified NS_V3D_VFX system with pooled M_V3D_VFX MID and returns a handle (>0) or 0 on failure. */
    int32 SpawnEffect(const FV3DEffectSpawnRequest& Request);

    /** Live-updates an active effect's transform, Niagara User.* parameters, and pooled M_V3D_VFX material. */
    bool UpdateEffect(int32 EffectId, const FV3DEffectSpawnRequest& Request, bool bUpdateLocation, bool bUpdateRotation);

    /** Stops an active effect (bImmediate=true kills immediately; false lets existing particles fade out). */
    bool StopEffect(int32 EffectId, bool bImmediate = false);

    /** Returns true if the handle refers to a currently active Niagara effect. */
    bool IsEffectActive(int32 EffectId);

    /** Stops and releases all active effects managed by this subsystem. */
    void StopAllEffects();

    /** Parses an effect JSON object into FV3DEffectSpawnRequest. */
    static bool ParseEffectJson(const TSharedPtr<FJsonObject>& Obj, FV3DEffectSpawnRequest& OutRequest);

    /** Converts a shape name ("radial", "flare", "ring", "disc") to its M_V3D_VFX ShapeMode scalar (0..3). */
    static float ParseShapeModeString(const FString& ShapeName);

private:
    struct FActiveEffectEntry
    {
        int32 Id = 0;
        TWeakObjectPtr<UNiagaraComponent> Component;
    };

    UNiagaraSystem* ResolveNiagaraSystem(const FString& OverridePath);
    UMaterialInterface* ResolveBaseMaterial(const FString& OverridePath);
    UMaterialInstanceDynamic* ResolveDynamicMaterial(UMaterialInterface* BaseMaterial, UTexture2D* Texture, const FV3DEffectSpawnRequest& Request);
    UTexture2D* ResolveEffectTexture(const FString& TextureRef);
    void ApplyRequestToComponent(UNiagaraComponent* Comp, const FV3DEffectSpawnRequest& Request);
    void PruneFinishedEffects();

    UPROPERTY(Transient)
    TMap<FString, TObjectPtr<UNiagaraSystem>> SystemCache;

    UPROPERTY(Transient)
    TMap<FString, TObjectPtr<UMaterialInterface>> MaterialCache;

    UPROPERTY(Transient)
    TMap<uint64, TObjectPtr<UMaterialInstanceDynamic>> DynamicMaterialCache;

    UPROPERTY(Transient)
    TMap<FString, TObjectPtr<UTexture2D>> TextureCache;

    TMap<FString, FString> ImagePathCache;
    TArray<FActiveEffectEntry> ActiveEffects;
    int32 NextEffectId = 1;

    static constexpr int32 MaxActiveEffects = 64;
    static constexpr int32 MaxCachedTextures = 64;
    static constexpr int32 MaxCachedDynamicMaterials = 64;
};
