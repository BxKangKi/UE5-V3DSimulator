// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file DynamicActor.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "DynamicActor.generated.h"

class UBoxComponent;
class UBuoyancyComponent;
class UWorldBakedModelAsset;
class UMaterialInterface;
class UStaticMesh;
class UStaticMeshComponent;


USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FDynamicActorConfig
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Dynamic")
    FString DisplayName;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Dynamic")
    bool bOverrideLocalTransform = false;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Dynamic")
    FTransform LocalTransform = FTransform::Identity;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Dynamic")
    bool bEnableCollision = true;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Dynamic")
    FString CollisionProfileName = TEXT("BlockAll");

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Dynamic")
    bool bSimulatePhysics = false;
    bool bEnableBuoyancy = true;

    /** Optional authored rigid-body mass. A value <= 0 keeps Chaos auto-calculated mass. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Dynamic", meta=(ClampMin="0.0"))
    float MassKg = 0.0f;
};

UCLASS(BlueprintType)
class V3DSIMULATOR_API ADynamicActor : public AActor
{
    GENERATED_BODY()

public:
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Gravity")
    TObjectPtr<class UGravityFieldComponent> GravityField;

    ADynamicActor();

    /** Runtime-only load. InModelReference must resolve to an immutable .v3d member. */
    UFUNCTION(BlueprintCallable, Category="Dynamic")
    bool LoadDynamic(const FString& InModelReference, const FString& InObjectName);

    UFUNCTION(BlueprintCallable, Category="Dynamic")
    void SetRenderOnlyMode(bool bInRenderOnlyMode);

    UFUNCTION(BlueprintPure, Category="Dynamic")
    bool IsRenderOnlyMode() const { return bRenderOnlyMode; }

    /** Renders local UStaticMeshComponents with a custom guide/wireframe material instead of shared ISM batching. */
    void SetPreviewMaterialOverride(UMaterialInterface* InMaterial);

    UFUNCTION(BlueprintCallable, Category="Dynamic")
    FString GetObjectName() const { return ObjectName; }

    UFUNCTION(BlueprintCallable, Category="Dynamic")
    FString GetModelReference() const { return ModelReference; }


    UFUNCTION(BlueprintCallable, Category="Dynamic")
    FString GetBaseName() const { return BaseName; }

    UFUNCTION(BlueprintCallable, Category="Dynamic")
    FString GetDisplayName() const { return Config.DisplayName.IsEmpty() ? BaseName : Config.DisplayName; }

    UFUNCTION(BlueprintCallable, Category="Dynamic")
    FDynamicActorConfig GetDynamicConfig() const { return Config; }

    UFUNCTION(BlueprintCallable, Category="Dynamic")
    bool IsDynamicLoaded() const { return bLoaded; }

    /**
     * Applies a wall-safe, velocity-clamped player interaction push.
     * When Chaos Async Physics Tick is enabled, the push is deferred to AsyncPhysicsTickActor
     * so player impulses stay synchronized with static wall constraints and cannot tunnel through walls.
     */
    void QueuePlayerInteractionPush(const FVector& Impulse, const FVector& ImpactLocation);

protected:
    virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
    virtual void AsyncPhysicsTickActor(float DeltaTime, float SimTime) override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
    virtual void Destroyed() override;

private:

    /** Lightweight per-entity physics/collision proxy. Rendering is owned by UInstancedEntitySubsystem. */
    UPROPERTY(VisibleAnywhere)
    TObjectPtr<UBoxComponent> Root;

    UPROPERTY(Transient)
    TObjectPtr<UBuoyancyComponent> BuoyancyComponent;

    UPROPERTY()
    /** Range-reading facade for one v3d:// model; it never contains or opens a source GLB. */
    TObjectPtr<UWorldBakedModelAsset> BakedAsset;


    UPROPERTY()
    TMap<int32, TObjectPtr<UStaticMesh>> MeshCache;

    UPROPERTY(Transient)
    TObjectPtr<UMaterialInterface> PreviewMaterialOverride;

    UPROPERTY(Transient)
    TArray<TObjectPtr<UStaticMeshComponent>> LocalPreviewMeshComponents;

protected:
    // Kept non-private for UE 5.8 replication registration (DOREPLIFETIME accessibility check).
    UPROPERTY(ReplicatedUsing=OnRep_DynamicReplicationData)
    FString ReplicatedModelReference;

    UPROPERTY(ReplicatedUsing=OnRep_DynamicReplicationData)
    FString ReplicatedObjectName;

private:
    UFUNCTION()
    void OnRep_DynamicReplicationData();

    UPROPERTY()
    FString ModelReference;

    UPROPERTY()
    FString ObjectName;

    UPROPERTY()
    FString BaseName;

    UPROPERTY()
    FDynamicActorConfig Config;

    int32 InstancedRegistrationId = INDEX_NONE;
    FBox LoadedLocalBounds = FBox(ForceInit);
    bool bLoaded = false;
    bool bRenderOnlyMode = false;
    bool bRuntimeResourcesReleased = false;
    uint64 AsyncMeshLoadGeneration = 0;
    int32 PendingAsyncMeshLoads = 0;
    bool bAsyncMeshLoadFailed = false;
    bool bResumingAsyncMeshLoad = false;
    bool bDispatchingAsyncMeshPreload = false;
    FString PendingAsyncModelReference;
    FString PendingAsyncObjectName;

    FCriticalSection PendingPlayerPushMutex;
    FVector PendingPlayerPushImpulse = FVector::ZeroVector;
    FVector PendingPlayerPushLocation = FVector::ZeroVector;
    float PendingPlayerPushRemainingSeconds = 0.0f;
    bool bHasPendingPlayerPush = false;
    void UpdateAsyncPhysicsTickRegistration(bool bEnable);

    FVector ClampPushAgainstStaticWalls(const FVector& Impulse) const;
    bool LoadConfigJson(const FString& DefinitionJson);
    void ApplyConfigToPhysicsProxy();
    UStaticMesh* LoadMeshByIndex(int32 MeshIndex);
    bool BeginAsyncMeshPreload();
    void HandleAsyncMeshPreloadResult(uint64 Generation, int32 MeshIndex, UStaticMesh* Mesh);
    void FinishAsyncMeshPreload(uint64 Generation);
    void BuildLocalPreviewMeshes(const TArray<struct FInstancedEntityMeshPart>& MeshParts);
    void ClearLoadedComponents();
    void ReleaseRuntimeResources();
};
