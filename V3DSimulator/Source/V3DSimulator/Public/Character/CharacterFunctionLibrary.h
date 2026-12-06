// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file CharacterFunctionLibrary.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "CharacterFunctionLibrary.generated.h"

class USkeletalMeshComponent;
class UPhysicsAsset;
class USkeletalMesh;
class USkeleton;

/** Per-character continuous state for Euphoria-style active ragdoll reflexes, bracing, impact curl, and relaxation. */
struct FEuphoriaRagdollState
{
    float ActiveTime = 0.0f;
    float MotionPhase = 0.0f;
    float SmoothedAirborneAlpha = 0.0f;
    float FallFlailBlendAlpha = 0.0f;
    float FallEntryBlendAlpha = 1.0f;
    float SmoothedGroundDragScale = 0.35f;
    float SmoothedVitality = 1.0f;
    float SmoothedBraceAlpha = 0.0f;
    float ImpactShockAlpha = 0.0f;
    float GroundDistanceCm = 500.0f;
    float GroundTraceCooldown = 0.0f;
    FVector PrevCoreVelocity = FVector::ZeroVector;
    FVector CachedGroundPoint = FVector::ZeroVector;
    FVector CachedGroundNormal = FVector::UpVector;
    bool bHasGroundContactNear = false;
    bool bEnteredFromFall = false;
    bool bInitialized = false;

    void Reset()
    {
        ActiveTime = 0.0f;
        MotionPhase = 0.0f;
        SmoothedAirborneAlpha = 0.0f;
        FallFlailBlendAlpha = 0.0f;
        FallEntryBlendAlpha = 1.0f;
        SmoothedGroundDragScale = 0.35f;
        SmoothedVitality = 1.0f;
        SmoothedBraceAlpha = 0.0f;
        ImpactShockAlpha = 0.0f;
        GroundDistanceCm = 500.0f;
        GroundTraceCooldown = 0.0f;
        PrevCoreVelocity = FVector::ZeroVector;
        CachedGroundPoint = FVector::ZeroVector;
        CachedGroundNormal = FVector::UpVector;
        bHasGroundContactNear = false;
        bEnteredFromFall = false;
        bInitialized = false;
    }
};

UCLASS()
class V3DSIMULATOR_API UCharacterFunctionLibrary : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    static void BlendRagdoll(USkeletalMeshComponent &Mesh, const float Weight, const float Threshold = 0.0f, const bool bKeepPelvisFullPhysics = false);
    /** Drives Euphoria-style active ragdoll muscle tone, head stabilization, ground bracing, windmilling, and impact curl reflexes. */
    static void UpdateEuphoriaActiveRagdoll(USkeletalMeshComponent &Mesh, const FVector &GravityUp, float VitalityAlpha, float DeltaSeconds, FEuphoriaRagdollState* InOutState = nullptr);
    static void PrepareHairForRagdoll(USkeletalMeshComponent &Mesh, const FVector &LinearVelocity);
    /** Validate the current physics pose before changing movement/collision state. Game-thread only. */
    static bool ValidateRagdollActivation(USkeletalMeshComponent& Mesh, FString& OutReason);
    /** Shared bounded ancestry test used by physics, buoyancy and ragdoll probes. */
    static bool IsSecondaryPhysicsBone(const USkeletalMeshComponent& Mesh, FName BoneName);
    static void KeepSecondaryPhysicsBodies(USkeletalMeshComponent &Mesh);
    /** Clamps hair/secondary body velocities relative to character movement to prevent high-speed popping. */
    static void StabilizeSecondaryPhysicsBodies(USkeletalMeshComponent &Mesh, const FVector &ReferenceLinearVelocity, float DeltaSeconds);
    static void DisableRagdollPhysicsButKeepSecondary(USkeletalMeshComponent &Mesh);
    static bool HasNonSecondarySimulatingPhysicsBodies(USkeletalMeshComponent &Mesh);
    /** Removes invalid/duplicate entries from a private runtime PhysicsAsset copy without replacing surviving subobjects. */
    static bool SanitizeRuntimePhysicsAsset(UPhysicsAsset *PhysicsAsset, const USkeletalMesh *MeshAsset);
    /** Rebuilds lookup/bounds/cooked state once after all runtime physics mutations are complete. */
    static void FinalizeRuntimePhysicsAsset(UPhysicsAsset *PhysicsAsset);
    static void SetupAllBodiesBelowCollidersAndConstraints(UPhysicsAsset *PhysicsAsset,
                                                           const USkeletalMesh *MeshAsset,
                                                           const FName &RootBoneName);
    /** Removes all Chaos hair bodies and constraints from a runtime PhysicsAsset so hair stays 100% animation-driven (including during full ragdoll). */
    static void RemoveHairPhysicsBodiesAndConstraints(UPhysicsAsset *PhysicsAsset, const USkeletalMesh *MeshAsset);
    static FVector GetBoneLocation(const USkeletalMeshComponent &SkeletalMesh, const FName &BoneName);
    static FRotator GetBoneRotation(const USkeletalMeshComponent &SkeletalMesh, const FName &BoneName);

    UFUNCTION(BlueprintCallable, Category = "Character|Skeleton")
    static USkeleton *DuplicateSkeleton(const USkeleton *SourceSkeleton);

    UFUNCTION(BlueprintCallable, Category = "Character|Skeleton")
    static USkeleton *MergeSkeleton(const USkeleton *Source, const USkeleton *Target);

    UFUNCTION(BlueprintCallable, Category = "Character|BitMask")
    static bool IsStateActive(int32 State, int32 BitFlag);

private:
    static void ConfigureHairPhysics(USkeletalMeshComponent& Mesh);
    static void SetBodiesBelowPhysics(USkeletalMeshComponent &Mesh, bool bWakeSecondaryBodies);
    static FTransform GetBoneDeltaTransform(const USkeletalMesh &MeshAsset, const int32 BoneIndex, const int32 InParentIndex);
    static void ConfigureBodyPhysics(USkeletalMeshComponent &Mesh,
                                     const FName &RootBone, const bool bSimulate, const float BlendWeight, const bool bIncludeSelf);
};
