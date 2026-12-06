// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file WeaponActor.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "V3DRuntimeServices.h"
#include "System/RuntimeSoundSubsystem.h"
#include "WeaponActor.generated.h"

class UWorldBakedModelAsset;
struct FResolvedRuntimeModel;
class UStaticMeshComponent;
class UStaticMesh;
class USceneComponent;
class AWeaponProjectileActor;
class AController;

USTRUCT(BlueprintType)
struct FWeaponConfig
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon")
    int32 Version = 1;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon")
    FName AttachSocketName = TEXT("rightHand");

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon")
    FTransform HoldTransform = FTransform(FRotator(0.0f, 0.0f, 0.0f), FVector(45.0f, 18.0f, -18.0f), FVector(1.0f));

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon")
    FTransform RightHandIK = FTransform(FRotator::ZeroRotator, FVector(20.0f, 8.0f, -4.0f), FVector::OneVector);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon")
    FTransform LeftHandIK = FTransform(FRotator::ZeroRotator, FVector(65.0f, -9.0f, -4.0f), FVector::OneVector);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon")
    FVector MuzzleOffset = FVector(95.0f, 0.0f, 0.0f);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon")
    float Range = 20000.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon")
    float Damage = 20.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon")
    float ImpactImpulse = 24000.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon")
    float FireInterval = 0.12f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon")
    float TraceRadius = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon")
    bool bRequiresAim = true;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon")
    bool bProjectile = false;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon")
    float ProjectileSpeed = 6500.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon")
    float ProjectileLifeSeconds = 5.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon|Audio")
    FString FireSound;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon|VFX")
    FLinearColor TracerColor = FLinearColor::White;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon|VFX")
    float TracerThickness = 0.35f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Weapon|VFX")
    float TracerDuration = 0.055f;

    bool bHasMuzzleEffect = false;
    FV3DEffectSpawnRequest MuzzleEffect;

    bool bHasImpactEffect = false;
    FV3DEffectSpawnRequest ImpactEffect;
};

UCLASS(BlueprintType)
class V3DSIMULATOR_API AWeaponActor : public AActor
{
    GENERATED_BODY()

public:
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Gravity")
    TObjectPtr<class UGravityFieldComponent> GravityField;

    AWeaponActor();

    /** Equips a model addressed by its immutable v3d:// reference. */
    UFUNCTION(BlueprintCallable, Category="Weapon")
    bool EquipFromModel(const FString& InModelReference, USceneComponent* AttachTarget);


    UFUNCTION(BlueprintCallable, Category="Weapon")
    bool EquipDefault(USceneComponent* AttachTarget);

    UFUNCTION(BlueprintCallable, Category="Weapon")
    void Fire(AController* InstigatorController);

    UFUNCTION(BlueprintPure, Category="Weapon")
    FString GetModelReference() const { return ModelReference; }


    UFUNCTION(BlueprintPure, Category="Weapon")
    FWeaponConfig GetWeaponConfig() const { return Config; }

    UFUNCTION(BlueprintPure, Category="Weapon|IK")
    FTransform GetRightHandIKWorldTransform() const;

    UFUNCTION(BlueprintPure, Category="Weapon|IK")
    FTransform GetLeftHandIKWorldTransform() const;

    UFUNCTION(BlueprintPure, Category="Weapon|IK")
    FVector GetMuzzleWorldLocation() const;

    /** Temporarily stows/hides the weapon while the owner is swimming, ragdolled, or otherwise unable to hold it. */
    UFUNCTION(BlueprintCallable, Category="Weapon")
    void SetTemporarilyStowed(bool bStowed);

    UFUNCTION(BlueprintPure, Category="Weapon")
    bool IsTemporarilyStowed() const { return bTemporarilyStowed; }

    UFUNCTION(BlueprintPure, Category="Weapon")
    double GetLastFireTime() const { return LastFireTime; }

    UFUNCTION(BlueprintPure, Category="Weapon")
    bool IsRecentlyFiring(double WorldTimeSeconds, double HoldSeconds = 0.65) const
    {
        return !bTemporarilyStowed && LastFireTime >= 0.0 && (WorldTimeSeconds - LastFireTime) <= HoldSeconds;
    }

protected:
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
    virtual void Destroyed() override;

private:
    bool bRuntimeResourcesReleased = false;
    bool bTemporarilyStowed = false;
    void ApplyStowedVisibility();
    FV3DPcmPtr CachedFireSoundPcm;
    bool bFireSoundLoading = false;
    void PlayFireSoundAtLocation(UWorld* World, const FVector& Location);

    /** Runtime default mesh resolved on demand from the central Asset Registry. */
    UPROPERTY(Transient)
    TObjectPtr<UStaticMesh> DefaultWeaponMesh = nullptr;

    UPROPERTY(VisibleAnywhere)
    TObjectPtr<USceneComponent> Root;

    UPROPERTY()
    /** Range-reading facade for one v3d:// model; it never contains or opens a source GLB. */
    TObjectPtr<UWorldBakedModelAsset> BakedAsset;

    UPROPERTY()
    TArray<TObjectPtr<UStaticMeshComponent>> MeshComponents;

    UPROPERTY()
    TMap<int32, TObjectPtr<UStaticMesh>> MeshCache;

    UPROPERTY()
    FString ModelReference;

    UPROPERTY(Transient)
    TSubclassOf<AWeaponProjectileActor> ProjectileClass;

    FWeaponConfig Config;
    double LastFireTime = -1000.0;
    uint64 AsyncMeshLoadGeneration = 0;
    int32 PendingAsyncMeshLoads = 0;
    bool bAsyncMeshLoadFailed = false;
    bool bResumingAsyncMeshLoad = false;
    bool bDispatchingAsyncMeshPreload = false;
    FString PendingAsyncModelReference;

    void ResolveProjectileClass();
    bool LoadConfigJson(const FString& DefinitionJson);
    bool LoadWeaponMesh(const FResolvedRuntimeModel& Model);
    bool CreateDefaultBoxMesh();
    UStaticMesh* LoadMeshByIndex(int32 MeshIndex);
    bool BeginAsyncMeshPreload();
    void HandleAsyncMeshPreloadResult(uint64 Generation, int32 MeshIndex, UStaticMesh* Mesh);
    void FinishAsyncMeshPreload(uint64 Generation);
    void AttachToTarget(USceneComponent* AttachTarget);
    void ClearLoadedComponents();
    void ReleaseRuntimeResources();
};
