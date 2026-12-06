// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file WorldData.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "World/WorldEnvironmentConfig.h"
#include "World/WorldFogConfig.h"
#include "WorldData.generated.h"

#define LATITUDE TEXT("Latitude")
#define LONGITUDE TEXT("Longitude")
#define AXIAL_TILT TEXT("AxialTilt")
#define ONE_YEAR_DAYS TEXT("OneYearDays")
#define ONE_DAY_TIME TEXT("OneDayTime")
#define TIME_SPEED TEXT("TimeSpeed")
#define OCEAN TEXT("bOcean")
#define PLAYER_X TEXT("X")
#define PLAYER_Y TEXT("Y")
#define PLAYER_Z TEXT("Z")
#define LEVEL_FILE_NAME TEXT("project.json")

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FLevelCloudSettings
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud")
    bool bEnabled = true;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud")
    float Coverage = 0.24f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud")
    float Density = 0.45f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud")
    float Opacity = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud")
    float WindSpeed = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud")
    FLinearColor Tint = FLinearColor::White;

    /** When true (default), rain/snow automatically increases cloud coverage/density unless overridden in project.json. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud")
    bool bUseWeatherDefaults = true;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud")
    float RainCoverage = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud")
    float RainDensity = 1.8f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud")
    float RainOpacity = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud")
    FLinearColor RainTint = FLinearColor(0.42f, 0.46f, 0.52f, 1.0f);

    /** Volumetric cloud Cloud_GlobalCoverage & StormCloud per weather state (overridable via project.json). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud", meta=(ClampMin="0.0", ClampMax="1.0"))
    float ClearCloudGlobalCoverage = 0.20f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud", meta=(ClampMin="0.0", ClampMax="1.0"))
    float ClearStormCloud = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud", meta=(ClampMin="0.0", ClampMax="1.0"))
    float RainCloudGlobalCoverage = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud", meta=(ClampMin="0.0", ClampMax="1.0"))
    float RainStormCloud = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud", meta=(ClampMin="0.0", ClampMax="1.0"))
    float SnowCloudGlobalCoverage = 0.95f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud", meta=(ClampMin="0.0", ClampMax="1.0"))
    float SnowStormCloud = 0.75f;

    /** Randomized cloud intensity range [Min, Max] and post-rain clear coverage range. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud")
    bool bRandomizeCloudIntensity = true;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud", meta=(ClampMin="0.0", ClampMax="1.0"))
    float CloudIntensityMin = 0.12f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud", meta=(ClampMin="0.0", ClampMax="1.0"))
    float CloudIntensityMax = 0.60f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud", meta=(ClampMin="0.0", ClampMax="1.0"))
    float PostRainClearCoverageMin = 0.03f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud", meta=(ClampMin="0.0", ClampMax="1.0"))
    float PostRainClearCoverageMax = 0.12f;

    bool bHasCoverageOverride = false;
    bool bHasRainCoverageOverride = false;
    bool bHasRainDensityOverride = false;
    bool bHasRainOpacityOverride = false;
    bool bHasRainTintOverride = false;
    bool bHasClearGlobalCoverageOverride = false;
    bool bHasClearStormCloudOverride = false;
    bool bHasRainGlobalCoverageOverride = false;
    bool bHasRainStormCloudOverride = false;
    bool bHasSnowGlobalCoverageOverride = false;
    bool bHasSnowStormCloudOverride = false;

    TSharedRef<FJsonObject> ToJson(bool bWriteTemplateDefaults = true) const;
    bool FromJson(const TSharedPtr<FJsonObject>& Json);
};

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FLevelWeatherSettings
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Weather")
    bool bEnabled = false;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Weather")
    FString Preset = TEXT("Rain");

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Weather")
    float Intensity = 1.0f;

    /** Real seconds per simulation weather tick. This is the Minecraft-style discrete weather clock. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Weather", meta=(ClampMin="0.05", Units="s"))
    float TickIntervalSeconds = 1.0f;

    /** Automatically choose clear/rain/snow again when the current weather duration expires. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Weather")
    bool bAutoCycle = true;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Weather", meta=(ClampMin="1"))
    int32 MinDurationTicks = 300;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Weather", meta=(ClampMin="1"))
    int32 MaxDurationTicks = 1200;

    /** Relative weights used only when bAutoCycle is true. They do not need to sum to 1. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Weather", meta=(ClampMin="0.0"))
    float ClearWeight = 0.55f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Weather", meta=(ClampMin="0.0"))
    float RainWeight = 0.35f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Weather", meta=(ClampMin="0.0"))
    float SnowWeight = 0.10f;

    /** Hide rain and snow precipitation when the observer rises above MaxPrecipitationHeightCm. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Weather")
    bool bLimitPrecipitationHeight = false;

    /** World-space altitude threshold (cm) above which rain and snow are hidden when bLimitPrecipitationHeight is enabled. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Weather", meta=(Units="cm"))
    double MaxPrecipitationHeightCm = 100000.0;

    TSharedRef<FJsonObject> ToJson() const;
    bool FromJson(const TSharedPtr<FJsonObject>& Json);
};

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FLevelGameplaySettings
{
    GENERATED_BODY()

    /**
     * Runtime rule-mode key consumed by GameManagerSubSystem. Accepted values are Default, Creator,
     * and RealLife. This field does not choose Unreal's AGameModeBase.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Gameplay", meta=(DisplayName="Runtime Play Mode Key"))
    FString WorldGameMode = TEXT("Default");

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Gameplay")
    bool bCheatsEnabled = false;

    /** Game rule: enables ragdoll transitions while playing in Creative (Creator) mode. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Gameplay")
    bool bCreativeRagdollEnabled = true;

    /** Game rule: routes Lua print()/log() output to the in-game chat log (changeable in Singleplay menu unless locked). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Gameplay")
    bool bLuaPrintToChat = true;

    /** When true, prevents changing bLuaPrintToChat from the Singleplay world settings menu. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Gameplay")
    bool bLockLuaPrintToChat = false;

    /** Map-author setting. Current player health is mutable state stored in WorldName.dat. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Gameplay", meta=(ClampMin="1.0"))
    float PlayerMaxHealth = 100.0f;

    /**
     * Map-authored non-ragdoll character mass in kilograms. CharacterMovement uses this value for
     * momentum, standing weight, object impacts, and the mass-aware push-force calculation.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Gameplay", meta=(ClampMin="1.0", ClampMax="10000.0"))
    float PlayerMassKg = 80.0f;

    /**
     * Effective horizontal traction used while a walking character pushes a simulated body.
     * The sustained push-force limit is PlayerMassKg * gravity * this coefficient.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Gameplay", meta=(ClampMin="0.0", ClampMax="2.0"))
    float PlayerPushTractionCoefficient = 0.30f;

    /**
     * Physical pushing strength multiplier for the player character (1.0 = baseline human).
     * Combined with PlayerMassKg and per-player Strength to scale physics object pushing force.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Gameplay", meta=(ClampMin="0.0", ClampMax="100.0"))
    float PlayerStrength = 1.0f;

    TSharedRef<FJsonObject> ToJson() const;
    bool FromJson(const TSharedPtr<FJsonObject>& Json);
};

UCLASS(BlueprintType)
class V3DSIMULATOR_API UWorldData : public UObject
{
    GENERATED_BODY()

public:
    UWorldData();

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level")
    int32 Version = 1;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level")
    FString WorldName;

    /** Mutable runtime time. Persisted only in WorldName.dat, never in project.json. */
    UPROPERTY(Transient, BlueprintReadWrite, Category="Level|Runtime")
    float WorldTime = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level")
    float Latitude = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level")
    float Longitude = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level")
    float AxialTilt = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level")
    float OneYearDays = 365.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level")
    float OneDayTime;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level")
    float TimeSpeed;

    /** Angular radius of the sun disk in radians. Configurable in project.json. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Celestial", meta=(ClampMin="0.001", ClampMax="0.35"))
    float SunAngularRadius = 0.042f;

    /** Angular radius of the moon disk in radians. Configurable in project.json. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Celestial", meta=(ClampMin="0.001", ClampMax="0.35"))
    float MoonAngularRadius = 0.048f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Water")
    bool bOcean;

    /** Fixed global-ocean surface height. The ocean follows the local camera in XY only. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Water", meta=(EditCondition="bOcean", Units="cm"))
    double OceanHeightCm = 0.0;

    /** Allows this world to mount built V3D module packs from V3Ds/Modules/*.v3dx. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Modules")
    bool bAllowProjectAssets = false;

    /** Required V3D module dependency UUIDs (.v3dx) mounted with this world. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Modules")
    TArray<FString> RequiredModules;

    /** Optional allowlist of external V3D module UUIDs when bAllowProjectAssets is true (empty = allow any). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Modules")
    TArray<FString> AllowedModules;

    /** Enables cycling between playable characters via player-switch input. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Player")
    bool bAllowPlayerSwitching = true;

    /** Default playable character selector (UUID, Name, or DisplayName). Empty = first playable character. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Player")
    FString DefaultPlayerCharacter;

    /** World icon image asset UUID. Empty = default world icon. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|World")
    FString WorldIcon;

    /** Runtime player location mirror. All player transforms persist in WorldName.dat. */
    UPROPERTY(Transient, BlueprintReadWrite, Category="Level|Runtime")
    FVector PlayerLocation;

    /** Selected built character UUID. Persisted only in WorldName.dat. */
    UPROPERTY(Transient, BlueprintReadWrite, Category="Level|Runtime")
    FString Player;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Cloud")
    FLevelCloudSettings Cloud;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Weather")
    FLevelWeatherSettings Weather;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Gameplay")
    FLevelGameplaySettings Gameplay;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Audio") FV3DWorldAudioSettings Audio;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Level|Water") TArray<FV3DWaterRegionDefinition> Waters;
    /** Immutable authored snapshot; effective weather fog lives in WorldEnvManager. */
    FV3DWorldFogConfig Fog;
    static bool DeserializeData(UWorldData *Data, TSharedPtr<FJsonObject> Json);
};
