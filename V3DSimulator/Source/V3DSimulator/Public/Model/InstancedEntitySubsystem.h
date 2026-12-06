// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file InstancedEntitySubsystem.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "Model/ModelData.h"
#include "Engine/EngineTypes.h"
#include "Subsystems/WorldSubsystem.h"
#include "InstancedEntitySubsystem.generated.h"

class AActor;
class AInstancedEntityRenderActor;
class UGravityFieldComponent;
class UPrimitiveComponent;
class UStaticMesh;

/** One renderable mesh node belonging to an entity model. */
struct V3DSIMULATOR_API FInstancedEntityMeshPart
{
    int32 MeshKey = INDEX_NONE;
    UStaticMesh* Mesh = nullptr;
    FTransform LocalTransform = FTransform::Identity;
};

/** Runtime policy shared by all mesh parts of one physics/entity proxy. Distances are centimeters. */
struct V3DSIMULATOR_API FInstancedEntityRegistrationOptions
{
    bool bDynamic = false;
    bool bEnableNearCameraFade = false;
    bool bAllowPhysicsDistanceDeactivation = false;
    bool bAlwaysRelevant = false;
    bool bStoreAsEntityTemplate = false;
    bool bStoreAsVehicleTemplate = false;

    float InterpolationSpeed = 18.0f;
    float TeleportDistance = 2500.0f;
    float MidDistance = 40000.0f;
    float PhysicsSuspendDistance = 80000.0f;
    float EndCullDistance = 150000.0f;
    float MidUpdateInterval = 1.0f / 30.0f;
    float FarUpdateInterval = 0.20f;
};

/** Authored vehicle geometry metadata retained beside the shared mesh instances. */
struct V3DSIMULATOR_API FInstancedVehicleTemplateData
{
    TArray<int32> WheelPartIndices;
    TArray<FQuat> WheelBaseRotations;
    TArray<FVector> WheelBaseScales;
    TArray<FVector> WheelVisualCenterOffsets;
    TArray<FVector> AuthoredWheelOffsets;
    TArray<float> WheelTargetSpringLengths;
    /** Per-wheel vertical center-to-road radius derived from the authored mesh bounds. */
    TArray<float> WheelGroundRadii;
    FBox BodyVisualBounds = FBox(ForceInit);
    FBox WheelVisualRestBounds = FBox(ForceInit);
    FBox CombinedLocalBounds = FBox(ForceInit);
    float RuntimeWheelRadius = 0.0f;
    TArray<FLightData> AuthoredLights;

    bool HasConsistentWheelData() const
    {
        const int32 WheelCount = WheelPartIndices.Num();
        return WheelCount > 0
            && WheelBaseRotations.Num() == WheelCount
            && WheelBaseScales.Num() == WheelCount
            && WheelVisualCenterOffsets.Num() == WheelCount
            && AuthoredWheelOffsets.Num() == WheelCount
            && WheelTargetSpringLengths.Num() == WheelCount
            && WheelGroundRadii.Num() == WheelCount;
    }
};

/**
 * Separates physics/entity actors from rendering.
 *
 * - One AInstancedEntityRenderActor is created per canonical v3d:// model UUID.
 * - Every entity keeps only its physics/collision proxy and contributes transforms to shared ISMs.
 * - Interpolation math is performed from immutable snapshots in ParallelFor and applied in one batch
 *   per ISM component on the game thread.
 * - Dynamic physics proxies are suspended outside the configured distance and restored with their
 *   transform and velocities when an observer returns.
 * - The render actor and its runtime meshes are released as soon as the last entity unregisters.
 */
UCLASS()
class V3DSIMULATOR_API UInstancedEntitySubsystem : public UWorldSubsystem
{
    GENERATED_BODY()

public:
    static UInstancedEntitySubsystem* Get(const UObject* WorldContextObject);

    virtual void Initialize(FSubsystemCollectionBase& Collection) override;
    virtual void Deinitialize() override;

    int32 RegisterEntity(
        const FString& ModelReference,
        AActor* Owner,
        UPrimitiveComponent* PhysicsRoot,
        const TArray<FInstancedEntityMeshPart>& MeshParts,
        const FInstancedEntityRegistrationOptions& Options,
        const FBox& LocalBounds = FBox(ForceInit));

    /** Copies an existing entity template's cached UStaticMesh parts (used by local wireframe placement previews). */
    bool TryGetEntityTemplateMeshParts(
        const FString& ModelReference,
        TArray<FInstancedEntityMeshPart>& OutParts,
        FBox& OutLocalBounds) const;

    /** Reuses the first entity's mesh-node template without loading the glTF meshes again. */
    int32 RegisterEntityFromEntityTemplate(
        const FString& ModelReference,
        AActor* Owner,
        UPrimitiveComponent* PhysicsRoot,
        const FInstancedEntityRegistrationOptions& Options,
        FBox& OutLocalBounds);

    /** Registers a vehicle from the retained authored part list without reopening the glTF parser. */
    int32 RegisterVehicleEntityFromTemplate(
        const FString& ModelReference,
        AActor* Owner,
        UPrimitiveComponent* PhysicsRoot,
        const FInstancedEntityRegistrationOptions& Options);

    bool GetVehicleTemplateData(
        const FString& ModelReference,
        FInstancedVehicleTemplateData& OutTemplateData) const;

    bool StoreVehicleTemplateData(
        const FString& ModelReference,
        const FInstancedVehicleTemplateData& TemplateData);

    void UnregisterEntity(int32 RegistrationId);

    bool UpdateEntityPartLocalTransform(int32 RegistrationId, int32 PartIndex, const FTransform& LocalTransform);
    bool UpdateEntityPartLocalTransforms(int32 RegistrationId, const TArray<FTransform>& LocalTransforms);
    void SetEntityAlwaysRelevant(int32 RegistrationId, bool bAlwaysRelevant);
    void SetEntityNearCameraFade(int32 RegistrationId, bool bEnable, float FadeDistanceOverride = -1.0f);
    bool IsEntityPhysicsActive(int32 RegistrationId) const;

    /** Returns a mesh already owned by the shared renderer for this built model, if available. */
    UStaticMesh* FindSharedMesh(const FString& ModelReference, int32 MeshKey) const;

    /** Safe Outer for generated runtime meshes; meshes are kept alive by the shared ISM components. */
    UObject* GetRuntimeMeshOuter() { return this; }

    void UpdateFromGameUpdate(float DeltaSeconds);

private:
    enum class EDistanceTier : uint8
    {
        Near,
        Mid,
        Far
    };

    struct FEntityPartBinding
    {
        int32 MeshKey = INDEX_NONE;
        int32 InstanceIndex = INDEX_NONE;
        FTransform LocalTransform = FTransform::Identity;
        FTransform RenderWorldTransform = FTransform::Identity;
    };

    struct FEntityRegistration
    {
        int32 Id = INDEX_NONE;
        uint64 Revision = 1;
        bool bUpdatingPhysics = false;
        FString ResourceKey;
        TWeakObjectPtr<AActor> Owner;
        TWeakObjectPtr<UPrimitiveComponent> PhysicsRoot;
        TWeakObjectPtr<UGravityFieldComponent> GravityField;
        bool bGravityFieldResolved = false;
        TArray<FEntityPartBinding> Parts;
        FInstancedEntityRegistrationOptions Options;

        FTransform LastRootTransform = FTransform::Identity;
        FTransform PrevPhysicsTransform = FTransform::Identity;
        // Two-snapshot interval interpolation + critically-damped spring state for jitter-free async physics rendering.
        FTransform RenderRootTransform = FTransform::Identity;
        FVector RenderLinearVelocity = FVector::ZeroVector;
        FVector RenderAngularVelocity = FVector::ZeroVector;
        FVector SmoothedTargetLinearVel = FVector::ZeroVector;
        FVector SmoothedTargetAngularVel = FVector::ZeroVector;
        double LastPhysicsChangeClock = 0.0;
        double SmoothedPhysicsStepInterval = 1.0 / 60.0;
        bool bHasPrevPhysicsTransform = false;
        bool bHasRenderRoot = false;
        float UpdateAccumulator = 0.0f;
        bool bForceUpdate = true;
        bool bRenderAtTarget = true;
        bool bPhysicsSuspended = false;
        bool bOriginalSimulatePhysics = false;
        ECollisionEnabled::Type OriginalCollisionEnabled = ECollisionEnabled::NoCollision;
        FTransform SuspendedWorldTransform = FTransform::Identity;
        FVector SuspendedLinearVelocity = FVector::ZeroVector;
        FVector SuspendedAngularVelocity = FVector::ZeroVector;
    };

    struct FEntityTemplatePart
    {
        int32 MeshKey = INDEX_NONE;
        FTransform LocalTransform = FTransform::Identity;
    };

    struct FResourceState
    {
        TArray<FEntityTemplatePart> EntityTemplateParts;
        FBox EntityTemplateBounds = FBox(ForceInit);
        TArray<FEntityTemplatePart> VehicleTemplateParts;
        FInstancedVehicleTemplateData VehicleTemplateData;
        bool bHasVehicleTemplateData = false;
    };

    UPROPERTY(Transient)
    TMap<FString, TObjectPtr<AInstancedEntityRenderActor>> RenderActors;

    TMap<FString, FResourceState> ResourceStates;
    TMap<int32, FEntityRegistration> Registrations;
    TSet<int32> UnregisteringIds;
    struct FEntityInterpolationWorkItem
    {
        int32 RegistrationId = INDEX_NONE;
        uint64 Revision = 0;
        FTransform CurrentRootTransform = FTransform::Identity;
        FTransform TargetRootTransform = FTransform::Identity;
        FVector CurrentLinearVelocity = FVector::ZeroVector;
        FVector CurrentAngularVelocity = FVector::ZeroVector;
        FVector TargetLinearVelocity = FVector::ZeroVector;
        FVector TargetAngularVelocity = FVector::ZeroVector;
        FTransform ResultRootTransform = FTransform::Identity;
        FVector ResultLinearVelocity = FVector::ZeroVector;
        FVector ResultAngularVelocity = FVector::ZeroVector;
        float DeltaSeconds = 0.0f;
        float MaxFeedforwardDeltaTime = 1.0f / 60.0f;
        float InterpolationSpeed = 0.0f;
        float TeleportDistance = 0.0f;
        bool bAtTarget = true;
    };

    TArray<int32> ScratchInvalidRegistrationIds;
    TArray<FVector> ScratchObserverLocations;
    TArray<int32> ScratchRegistrationIds;
    struct FPartTransformWorkItem
    {
        int32 WorkItemIndex = INDEX_NONE;
        int32 PartIndex = INDEX_NONE;
        FTransform LocalTransform = FTransform::Identity;
        FTransform ResultWorldTransform = FTransform::Identity;
    };

    TArray<FEntityInterpolationWorkItem> ScratchWorkItems;
    TArray<FPartTransformWorkItem> ScratchPartWorkItems;
    bool bUpdatingEntities = false;
    bool bDeinitializing = false;
    int32 NextRegistrationId = 1;
    int32 GameUpdateHandle = INDEX_NONE;
    double ElapsedClock = 0.0;
    float SmoothedDeltaSeconds = 1.0f / 60.0f;

    FString MakeResourceKey(const FString& ModelReference) const;
    void RegisterGameUpdate();
    void UnregisterGameUpdate();
    AInstancedEntityRenderActor* GetOrCreateRenderActor(const FString& ResourceKey);
    FTransform GetRegistrationRootTransform(const FEntityRegistration& Registration) const;
    void GatherObserverLocations(TArray<FVector>& OutLocations) const;
    float CalculateNearestObserverDistanceSquared(const FVector& Location, const TArray<FVector>& ObserverLocations) const;
    EDistanceTier ResolveDistanceTier(const FEntityRegistration& Registration, float DistanceSquared) const;
    float ResolveUpdateInterval(const FEntityRegistration& Registration, float DistanceSquared) const;
    void UpdatePhysicsActivation(int32 RegistrationId, bool bShouldBeActive);
    void ReleaseResourceIfUnused(const FString& ResourceKey);
    bool IsResourceReferenced(const FString& ResourceKey) const;
};
