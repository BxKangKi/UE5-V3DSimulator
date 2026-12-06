// Copyright © 2025 BxKangKi. Licensed under the MIT License.
// Copyright © 2025 Epic Games, Inc. All rights reserved.

/**
 * @file WaterActor.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "WaterActor.generated.h"

class USceneComponent;
class UBoxComponent;
class UDecalComponent;
class UPostProcessComponent;
class UStaticMeshComponent;
class UMaterialInterface;
class UMaterialInstanceDynamic;
class UTexture;
class UWaterQuerySubsystem;

UCLASS()
class V3DSIMULATOR_API AWaterActor : public AActor
{
    GENERATED_BODY()

public:

    AWaterActor();

    UPROPERTY(BlueprintReadOnly)
    float Level = 0.0f;

    void WaterTrigger(AActor *Actor, bool InWater);

    /** Marks this actor as the world-wide ocean. Global ocean presence is height-based, not overlap-based. */
    void SetGlobalOcean(bool bInGlobalOcean);

    /** Sizes the camera-following global-ocean render mesh and attached underwater decal volume to a world-space radius in centimeters. */
    void SetGlobalOceanRenderRadius(float RadiusCm);

    UFUNCTION(BlueprintPure, Category="Water")
    bool IsGlobalOcean() const { return bGlobalOcean; }

    UBoxComponent* GetWaterCollisionBox() const { return Collision.Get(); }

    static void CheckOverlappingWater(AActor *Target);

    /** Returns the configured global-ocean level without consulting collision or exclusion volumes. */
    static bool FindGlobalOceanLevel(const UObject* WorldContextObject, float& OutLevel);

    /**
     * Returns the water level for a world-space point even when the owning actor did not
     * receive an overlap event. This is used by detached ragdoll bodies: the capsule can
     * still be outside the water volume while a simulated limb/torso body is already inside.
     */
    static bool FindWaterLevelAtLocation(const UObject *WorldContextObject, const FVector &WorldLocation, float &OutLevel);

    /**
     * Strict water-volume query for controlled characters. Unlike the loose ragdoll
     * probe above, this does not allow horizontal tolerance, so swimming is cleared
     * as soon as the character reference leaves the water box side.
     */
    static bool FindWaterLevelAtLocationStrict(const UObject *WorldContextObject, const FVector &WorldLocation, float &OutLevel);

    /** Refreshes standardized exclusion-box parameters on every live water render material. */
    static void RefreshWaterExclusionRendering(const UObject* WorldContextObject);

    /** Enables/disables local underwater post processing according to the active exclusion boxes. */
    static void UpdateLocalViewWaterEffects(const UObject* WorldContextObject, const FVector& ViewLocation);

    /** Pushes up to 4 dynamic water-interactor wake/parting slots to this water actor's surface MIDs. */
    void ApplyWaterInteractorParameters(const FLinearColor PosSlots[4], const FLinearColor VelSlots[4]);

    /** Binds the runtime weather roof-depth render target to water surface MIDs for ceiling-masked rain ripples. */
    void ApplyWeatherRoofDepthTexture(UTexture* RoofDepthTex);

    /** Returns the active runtime caustics decal MID for shaft-shadow registration. */
    UMaterialInstanceDynamic* GetCausticsDecalMaterial() const { return CausticsDecalMaterial.Get(); }

    /** Returns the active local underwater post-process MID for shaft-shadow registration. */
    UMaterialInstanceDynamic* GetLocalPostProcessMaterial() const { return LocalPostProcessMaterial.Get(); }

    /** Enables or hides this water actor's caustics decal in sync with the Underwater Shafts setting. */
    void SetCausticsEnabled(bool bInEnabled);

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInterface> UnderWaterMaterial;

    /** Base decal material projected onto submerged geometry below WaterLevel (defaults to M_Caustics). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Water|Materials")
    TObjectPtr<UMaterialInterface> CausticsMaterial;

protected:

    virtual void OnConstruction(const FTransform& Transform) override;
    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
    virtual void NotifyActorBeginOverlap(AActor *OtherActor) override;
    virtual void NotifyActorEndOverlap(AActor *OtherActor) override;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Water|Components")
    TObjectPtr<UBoxComponent> Collision;

    /** Separate non-colliding bounds for local underwater post-process, extending above the waterline. */
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Water|Components")
    TObjectPtr<UBoxComponent> PostProcessBounds;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Water|Components")
    TObjectPtr<UPostProcessComponent> PostProcess;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Water|Components")
    TObjectPtr<UStaticMeshComponent> StaticMesh;

    /** Shaft-matched deferred decal projecting underwater caustics visible both above and below water. */
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Water|Components")
    TObjectPtr<UDecalComponent> CausticsDecal;

private:

    TWeakObjectPtr<UTexture> LastBoundRoofDepthTex;
    friend class UWaterQuerySubsystem;
    void SetCurrentLevel();
    void SyncPostProcessBounds();
    void EnsureWaterMaterialInstances();
    void ApplyWaterExclusionRenderParameters();
    void UpdateUnderwaterPostProcessForView(const FVector& ViewLocation, bool bExcluded);

    void EnsureCausticsDecalMaterial();
    void SyncCausticsDecalBounds();

    UPROPERTY(Transient)
    TArray<TObjectPtr<UMaterialInstanceDynamic>> WaterMaterialInstances;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInstanceDynamic> LocalPostProcessMaterial;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInstanceDynamic> CausticsDecalMaterial;

    void SetDistanceLoadedState(bool bShouldBeLoaded);

    bool bAuthoredPostProcessEnabled = true;
    bool bCausticsAllowedBySettings = true;
    /** Tracks whether this non-ocean water actor is currently loaded within render distance. */
    bool bDistanceLoaded = true;

    UPROPERTY(Transient)
    bool bGlobalOcean = false;

    /** Last applied camera-following visual radius; does not participate in water-volume queries. */
    float GlobalOceanRenderRadiusCm = 0.0f;
};
