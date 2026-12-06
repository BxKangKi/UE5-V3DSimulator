// Light-space depth for underwater scattering. Never read back to the CPU.
#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "UnderwaterShaftOcclusionComponent.generated.h"

class AWaterActor;
class UDirectionalLightComponent;
class UMaterialInstanceDynamic;
class USceneCaptureComponent2D;
class UTexture2D;
class UTextureRenderTarget2D;

UCLASS()
class V3DSIMULATOR_API UUnderwaterShaftOcclusionComponent : public UActorComponent
{
    GENERATED_BODY()
public:
    UUnderwaterShaftOcclusionComponent();
    /** Configures primary underwater post-process target, directional sun light, and ocean waterline. */
    void Configure(UMaterialInstanceDynamic* Material, UDirectionalLightComponent* Sun,
        bool bOceanEnabled, float WaterHeight);
    /** Registers an additional MID (e.g., M_Caustics decal) to receive synchronized shaft shadow maps. */
    void RegisterExtraTargetMaterial(UMaterialInstanceDynamic* Material);
    /** Unregisters a previously registered extra MID and restores safe fallback textures. */
    void UnregisterExtraTargetMaterial(UMaterialInstanceDynamic* Material);
    /** Locates the active underwater shaft occlusion component in the given world context, if any. */
    static UUnderwaterShaftOcclusionComponent* FindInWorld(const UObject* WorldContextObject);
    virtual void TickComponent(float DeltaTime, ELevelTick TickType,
        FActorComponentTickFunction* ThisTickFunction) override;
protected:
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
    virtual void OnUnregister() override;
private:
    bool EnsureResources();
    void ReleaseResources();
    void ResetCachedParameters();
    void SetReady(bool bReady);
    void ApplyFallbackTextures(UMaterialInstanceDynamic* Material);
    template<typename FnType> void ForEachBoundMaterial(FnType&& Fn);
    bool HasAnyBoundMaterial() const;
    UTexture2D* GetFallbackTexture();

    UPROPERTY(Transient) TObjectPtr<UMaterialInstanceDynamic> TargetMaterial;
    /** Additional decal/water MIDs (e.g. M_Caustics) receiving the exact same light-space depth cascades. */
    TArray<TWeakObjectPtr<UMaterialInstanceDynamic>> ExtraTargetMaterials;
    UPROPERTY(Transient) TObjectPtr<UDirectionalLightComponent> SunLight;
    UPROPERTY(Transient) TArray<TObjectPtr<USceneCaptureComponent2D>> Captures;
    UPROPERTY(Transient) TArray<TObjectPtr<UTextureRenderTarget2D>> DepthTargets;
    UPROPERTY(Transient) TObjectPtr<UTexture2D> FallbackTexture;
    TArray<AWaterActor*> CachedWaterActors;

    FLinearColor LastWrittenOrigins[2] = { FLinearColor::Transparent, FLinearColor::Transparent };
    FVector LastWrittenRight = FVector::ZeroVector;
    FVector LastWrittenForward = FVector::ZeroVector;
    FVector LastCapturedOrigins[2] = { FVector::ZeroVector, FVector::ZeroVector };
    FQuat LastCapturedRotations[2] = { FQuat::Identity, FQuat::Identity };
    TArray<TWeakObjectPtr<UPrimitiveComponent>> CachedOwnerPrimitives;

    float WaterLevel = 0.0f;
    uint32 CaptureFrameCounter = 0;
    bool bOceanCaptureEnabled = false;
    bool bMaterialBindingsAvailable = false;
    bool bTexturesBound = false;
    bool bLastReadyState = false;
    bool bHasCachedLightBasis = false;
    bool bHasCachedOrigins[2] = { false, false };
    bool bHasCapturedOnce[2] = { false, false };
    bool bOwnerPrimitivesCached = false;
};
