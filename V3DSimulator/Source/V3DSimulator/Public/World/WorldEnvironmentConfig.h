// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once
#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "WorldEnvironmentConfig.generated.h"

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FV3DWorldAudioSettings
{
    GENERATED_BODY()
    TOptional<bool> DefaultFootstepLoop, WaterLoop, UnderwaterLoop, EnvironmentMusicLoop;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio") bool bGlobalAcoustics = false;
    // Python strips the boolean 'b' prefix. Keep the serialized C++/Blueprint property name,
    // while separating the enabled switch from the EnvironmentMusic sound-reference string.
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio", meta=(ScriptName="environment_music_enabled")) bool bEnvironmentMusic = true;
    /** Enable smooth crossfade when transitioning ambient/environment audio between biomes. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio") bool bBiomeAudioCrossfade = true;
    /** Crossfade duration in seconds when transitioning biome ambient audio. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio", meta=(ClampMin="0", ClampMax="30")) float BiomeCrossfadeSeconds = 1.5f;
    /** Empty uses AssetRegistry. "none" explicitly mutes. Otherwise v3d://sound/UUID. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio") FString DefaultFootstep;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio") FString Water;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio") FString Underwater;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio") FString EnvironmentMusic;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio", meta=(ClampMin="0", ClampMax="2")) float MusicVolume = 0.4f;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio", meta=(ClampMin="0.02", ClampMax="1")) float Absorption = 0.25f;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Audio", meta=(ClampMin="100", ClampMax="20000")) float ProbeDistanceCm = 3000;
};

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FV3DBiomeDefinition
{
    GENERATED_BODY()
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome") FName Name;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome") bool bSphere = false;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome") FVector Min = FVector(-1000);
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome") FVector Max = FVector(1000);
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome") FVector Center = FVector::ZeroVector;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome") float Radius = 1000;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome") int32 Priority = 0;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome") FString Music;
    TOptional<bool> MusicLoop;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome") FName EnterCommand;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome") FName ExitCommand;

    /** Optional source 3D node ending with ;BIOME whose convex bounds define this biome volume. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome") FString SourceNode;
    /** Optional convex hull half-space planes (outward-pointing normal + W) for ;BIOME mesh bounds. */
    TArray<FPlane> ConvexPlanes;

    /** Whether global/local weather applies inside this biome. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome|Weather") bool bWeatherEnabled = true;
    /** Whether rain precipitation is allowed inside this biome. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome|Weather") bool bAllowRain = true;
    /** Whether snow precipitation is allowed inside this biome. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome|Weather") bool bAllowSnow = true;
    /** Wind intensity multiplier inside this biome (0..10, default 1.0). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome|Weather", meta=(ClampMin="0", ClampMax="10")) float WindStrength = 1.0f;
    /** Whether this biome overrides ExponentialHeightFog density & color. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome|Fog") bool bOverrideFog = false;
    /** Fog density override when bOverrideFog is true. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome|Fog", meta=(ClampMin="0", ClampMax="1")) float FogDensity = 0.02f;
    /** Fog inscattering color override when bOverrideFog is true. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Biome|Fog") FLinearColor FogColor = FLinearColor(0.55f, 0.65f, 0.78f, 1.0f);

    bool Contains(const FVector& Point) const;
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
    TArray<FV3DBiomeDefinition> Biomes;
    TArray<FV3DWaterRegionDefinition> Waters;
    static bool Parse(const TSharedPtr<FJsonObject>& Root, FV3DEnvironmentConfig& Out, FString& Error);
};
