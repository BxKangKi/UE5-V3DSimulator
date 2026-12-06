// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once
#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "WorldEnvironmentConfig.generated.h"

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FV3DWorldAudioSettings
{
    GENERATED_BODY()
    TOptional<bool> DefaultFootstepLoop;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio") bool bGlobalAcoustics = true;
    /** Empty uses AssetRegistry. "none" explicitly mutes. Otherwise v3d://sound/UUID. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio") FString DefaultFootstep;
    /** Optional splash sound played once when entering water. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio") FString WaterEnter;
    /** Optional splash sound played once when exiting water. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio") FString WaterExit;
    /** Optional water-wade step clips played when walking through shallow water. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio") TArray<FString> WaterWadeSounds;
    /** Optional surface freestyle swim stroke clips. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio") TArray<FString> SwimSurfaceSounds;
    /** Optional submerged underwater swim stroke clips. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio") TArray<FString> SwimUnderwaterSounds;
    /** Optional wet-surface footstep splash clips layered during rain/wet ground. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio") TArray<FString> WetFootstepSounds;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio", meta=(ClampMin="0", ClampMax="2")) float MusicVolume = 0.65f;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio", meta=(ClampMin="0.02", ClampMax="1")) float Absorption = 0.25f;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio", meta=(ClampMin="100", ClampMax="20000")) float ProbeDistanceCm = 3000;
};

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FV3DWaterRegionDefinition
{
    GENERATED_BODY()
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Water") FName Name;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Water") bool bSphere = false;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Water") FVector Min = FVector(-1000.0, -1000.0, -500.0);
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Water") FVector Max = FVector(1000.0, 1000.0, 0.0);
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Water") FVector Center = FVector(0.0, 0.0, -250.0);
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Water") float Radius = 1000.0f;
    /** Water surface elevation in world cm (Z). Defaults to Max.Z for Box/Convex or Center.Z + Radius for Sphere. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Water") float WaterLevel = 0.0f;
    /** Optional source 3D node ending with ;WATER whose bounds define this water volume. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Water") FString SourceNode;
    /** Optional convex hull half-space planes for ;WATER mesh bounds. */
    TArray<FPlane> ConvexPlanes;

    bool Contains(const FVector& Point) const;
};

struct V3DSIMULATOR_API FV3DEnvironmentConfig
{
    FV3DWorldAudioSettings Audio;
    TArray<FV3DWaterRegionDefinition> Waters;
    static bool Parse(const TSharedPtr<FJsonObject>& Root, FV3DEnvironmentConfig& Out, FString& Error);
};
