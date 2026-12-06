// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file DroppedItemActor.h
 * Role: World pickup entity spawned when the player throws/drops an item from the hotbar or inventory.
 * Key responsibilities:
 *   - Simulates a physical drop with forward throw impulse and settles on the ground.
 *   - Displays a rotating, gently bobbing miniature 3D visual of any dropped V3D item (Static, Prop, Vehicle, Weapon).
 *   - Shows an instant fallback cube while async baked meshes stream in, then swaps seamlessly to the real 3D model.
 *   - Automatically magnetizes toward and gets picked up by the player after a brief throw grace period,
 *     depositing into the survival inventory (including while in Creative mode).
 */

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "System/GameManagerSubSystem.h"
#include "DroppedItemActor.generated.h"

class USphereComponent;
class USceneComponent;
class UStaticMeshComponent;
class UStaticMesh;
class UWorldBakedModelAsset;

UCLASS(BlueprintType)
class V3DSIMULATOR_API ADroppedItemActor : public AActor
{
    GENERATED_BODY()

public:
    ADroppedItemActor();

    virtual void Tick(float DeltaSeconds) override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

    /** Spawns a dropped item entity in front of the thrower with a gentle forward/upward throw impulse. */
    static ADroppedItemActor* SpawnDroppedItem(
        UWorld* World,
        const FToolbarItem& InItem,
        int32 InCount,
        const FVector& SpawnLocation,
        const FVector& ThrowDirection,
        AActor* Thrower = nullptr);

    void InitializeDroppedItem(const FToolbarItem& InItem, int32 InCount, const FVector& ThrowImpulse);

    const FToolbarItem& GetItem() const { return Item; }
    int32 GetStackCount() const { return StackCount; }

protected:
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Dropped Item")
    TObjectPtr<USphereComponent> CollisionSphere;

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category="Dropped Item")
    TObjectPtr<USceneComponent> VisualPivot;

    UPROPERTY(Transient)
    TObjectPtr<UStaticMeshComponent> FallbackMeshComponent;

    UPROPERTY(Transient)
    TArray<TObjectPtr<UStaticMeshComponent>> VisualMeshComponents;

    UPROPERTY(Transient)
    TObjectPtr<UWorldBakedModelAsset> BakedAsset;

    UPROPERTY(Transient)
    TMap<int32, TObjectPtr<UStaticMesh>> LoadedMeshes;

    FToolbarItem Item;
    int32 StackCount = 1;

    float ElapsedLifetime = 0.0f;
    float PickupDelaySeconds = 1.2f;
    float MagnetRadiusCm = 240.0f;
    float PickupRadiusCm = 95.0f;
    float TargetVisualExtentCm = 44.0f;
    bool bVisualBoundsFinalized = false;
    bool bBeingPulled = false;
    bool bPickedUp = false;

    uint64 AsyncLoadGeneration = 0;
    int32 PendingAsyncMeshLoads = 0;

    void SpawnVisualMesh();
    void CreateFallbackCubeVisual();
    void BuildVisualFromBakedMeshes();
    void FinalizeVisualBounds();
    void ClearVisualComponents();
};
