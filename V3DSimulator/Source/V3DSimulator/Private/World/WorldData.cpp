// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file WorldData.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "World/WorldData.h"
#include "World/PhysicalMaterialProfile.h"
#include "System/MacroLibrary.h"
#include "System/JsonMetadata.h"
#include "System/ProjectConfig.h"

namespace WorldDataJson
{
    static void SetColor(const TSharedRef<FJsonObject>& Json, const FString& FieldName, const FLinearColor& Color)
    {
        TSharedRef<FJsonObject> ColorJson = MakeShared<FJsonObject>();
        ColorJson->SetNumberField(TEXT("R"), Color.R);
        ColorJson->SetNumberField(TEXT("G"), Color.G);
        ColorJson->SetNumberField(TEXT("B"), Color.B);
        ColorJson->SetNumberField(TEXT("A"), Color.A);
        Json->SetObjectField(FieldName, ColorJson);
    }

    static void TryGetColor(const TSharedPtr<FJsonObject>& Json, const FString& FieldName, FLinearColor& OutColor)
    {
        const TSharedPtr<FJsonObject>* ColorObject = nullptr;
        if (!Json.IsValid() || !Json->TryGetObjectField(FieldName, ColorObject) || !ColorObject || !ColorObject->IsValid())
        {
            return;
        }

        double R = OutColor.R;
        double G = OutColor.G;
        double B = OutColor.B;
        double A = OutColor.A;
        (*ColorObject)->TryGetNumberField(TEXT("R"), R);
        (*ColorObject)->TryGetNumberField(TEXT("G"), G);
        (*ColorObject)->TryGetNumberField(TEXT("B"), B);
        (*ColorObject)->TryGetNumberField(TEXT("A"), A);
        OutColor = FLinearColor(R, G, B, A);
    }
}

TSharedRef<FJsonObject> FLevelCloudSettings::ToJson(bool bWriteTemplateDefaults) const
{
    TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
    Json->SetBoolField(TEXT("bEnabled"), bEnabled);
    if (bWriteTemplateDefaults || bHasCoverageOverride) Json->SetNumberField(TEXT("Coverage"), Coverage);
    Json->SetNumberField(TEXT("Density"), Density);
    Json->SetNumberField(TEXT("Opacity"), Opacity);
    Json->SetNumberField(TEXT("WindSpeed"), WindSpeed);
    WorldDataJson::SetColor(Json, TEXT("Tint"), Tint);
    Json->SetBoolField(TEXT("bUseWeatherDefaults"), bUseWeatherDefaults);
    // An absent override enables the weather-dependent fallback. Preserve presence on a round trip.
    if (bHasRainCoverageOverride) Json->SetNumberField(TEXT("RainCoverage"), RainCoverage);
    if (bHasRainDensityOverride) Json->SetNumberField(TEXT("RainDensity"), RainDensity);
    if (bHasRainOpacityOverride) Json->SetNumberField(TEXT("RainOpacity"), RainOpacity);
    if (bHasRainTintOverride) WorldDataJson::SetColor(Json, TEXT("RainTint"), RainTint);
    if (bWriteTemplateDefaults || bHasClearGlobalCoverageOverride) Json->SetNumberField(TEXT("ClearCloudGlobalCoverage"), ClearCloudGlobalCoverage);
    if (bWriteTemplateDefaults || bHasClearStormCloudOverride) Json->SetNumberField(TEXT("ClearStormCloud"), ClearStormCloud);
    if (bWriteTemplateDefaults || bHasRainGlobalCoverageOverride) Json->SetNumberField(TEXT("RainCloudGlobalCoverage"), RainCloudGlobalCoverage);
    if (bWriteTemplateDefaults || bHasRainStormCloudOverride) Json->SetNumberField(TEXT("RainStormCloud"), RainStormCloud);
    if (bWriteTemplateDefaults || bHasSnowGlobalCoverageOverride) Json->SetNumberField(TEXT("SnowCloudGlobalCoverage"), SnowCloudGlobalCoverage);
    if (bWriteTemplateDefaults || bHasSnowStormCloudOverride) Json->SetNumberField(TEXT("SnowStormCloud"), SnowStormCloud);
    Json->SetBoolField(TEXT("bRandomizeCloudIntensity"), bRandomizeCloudIntensity);
    Json->SetNumberField(TEXT("CloudIntensityMin"), CloudIntensityMin);
    Json->SetNumberField(TEXT("CloudIntensityMax"), CloudIntensityMax);
    Json->SetNumberField(TEXT("PostRainClearCoverageMin"), PostRainClearCoverageMin);
    Json->SetNumberField(TEXT("PostRainClearCoverageMax"), PostRainClearCoverageMax);
    return Json;
}

bool FLevelCloudSettings::FromJson(const TSharedPtr<FJsonObject>& Json)
{
    if (!Json.IsValid())
    {
        return false;
    }

    auto TryReadClampedScalar = [&Json](const TCHAR* Key, float& OutValue, float MinVal, float MaxVal)
    {
        double Raw = 0.0;
        if (!Json->TryGetNumberField(Key, Raw) || !FMath::IsFinite(Raw)) return false;
        OutValue = static_cast<float>(FMath::Clamp(Raw, double(MinVal), double(MaxVal)));
        return true;
    };

    Json->TryGetBoolField(TEXT("bEnabled"), bEnabled);
    bHasCoverageOverride = TryReadClampedScalar(TEXT("Coverage"), Coverage, 0.0f, 1.0f);
    TryReadClampedScalar(TEXT("Density"), Density, 0.0f, 10.0f);
    TryReadClampedScalar(TEXT("Opacity"), Opacity, 0.0f, 1.0f);
    TryReadClampedScalar(TEXT("WindSpeed"), WindSpeed, 0.0f, 100.0f);
    WorldDataJson::TryGetColor(Json, TEXT("Tint"), Tint);
    Json->TryGetBoolField(TEXT("bUseWeatherDefaults"), bUseWeatherDefaults);

    bHasRainCoverageOverride = TryReadClampedScalar(TEXT("RainCoverage"), RainCoverage, 0.0f, 1.0f);
    bHasRainDensityOverride = TryReadClampedScalar(TEXT("RainDensity"), RainDensity, 0.0f, 10.0f);
    bHasRainOpacityOverride = TryReadClampedScalar(TEXT("RainOpacity"), RainOpacity, 0.0f, 1.0f);
    bHasRainTintOverride = Json->HasField(TEXT("RainTint"));
    if (bHasRainTintOverride) { WorldDataJson::TryGetColor(Json, TEXT("RainTint"), RainTint); }

    bHasClearGlobalCoverageOverride = TryReadClampedScalar(
        TEXT("ClearCloudGlobalCoverage"),
        ClearCloudGlobalCoverage, 0.0f, 1.0f);
    bHasClearStormCloudOverride = TryReadClampedScalar(
        TEXT("ClearStormCloud"),
        ClearStormCloud, 0.0f, 1.0f);
    bHasRainGlobalCoverageOverride = TryReadClampedScalar(
        TEXT("RainCloudGlobalCoverage"),
        RainCloudGlobalCoverage, 0.0f, 1.0f);
    bHasRainStormCloudOverride = TryReadClampedScalar(
        TEXT("RainStormCloud"),
        RainStormCloud, 0.0f, 1.0f);
    bHasSnowGlobalCoverageOverride = TryReadClampedScalar(
        TEXT("SnowCloudGlobalCoverage"),
        SnowCloudGlobalCoverage, 0.0f, 1.0f);
    bHasSnowStormCloudOverride = TryReadClampedScalar(
        TEXT("SnowStormCloud"),
        SnowStormCloud, 0.0f, 1.0f);
    Json->TryGetBoolField(TEXT("bRandomizeCloudIntensity"), bRandomizeCloudIntensity);
    TryReadClampedScalar(TEXT("CloudIntensityMin"), CloudIntensityMin, 0.0f, 1.0f);
    TryReadClampedScalar(TEXT("CloudIntensityMax"), CloudIntensityMax, 0.0f, 1.0f);
    if (CloudIntensityMax < CloudIntensityMin) Swap(CloudIntensityMin, CloudIntensityMax);
    TryReadClampedScalar(TEXT("PostRainClearCoverageMin"), PostRainClearCoverageMin, 0.0f, 1.0f);
    TryReadClampedScalar(TEXT("PostRainClearCoverageMax"), PostRainClearCoverageMax, 0.0f, 1.0f);
    if (PostRainClearCoverageMax < PostRainClearCoverageMin) Swap(PostRainClearCoverageMin, PostRainClearCoverageMax);
    return true;
}

TSharedRef<FJsonObject> FLevelWeatherSettings::ToJson() const
{
    TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
    Json->SetBoolField(TEXT("bEnabled"), bEnabled);
    Json->SetStringField(TEXT("Preset"), Preset);
    Json->SetNumberField(TEXT("Intensity"), Intensity);
    Json->SetNumberField(TEXT("TickIntervalSeconds"), TickIntervalSeconds);
    Json->SetBoolField(TEXT("bAutoCycle"), bAutoCycle);
    Json->SetNumberField(TEXT("MinDurationTicks"), MinDurationTicks);
    Json->SetNumberField(TEXT("MaxDurationTicks"), MaxDurationTicks);
    Json->SetNumberField(TEXT("ClearWeight"), ClearWeight);
    Json->SetNumberField(TEXT("RainWeight"), RainWeight);
    Json->SetNumberField(TEXT("SnowWeight"), SnowWeight);
    Json->SetBoolField(TEXT("bLimitPrecipitationHeight"), bLimitPrecipitationHeight);
    Json->SetNumberField(TEXT("MaxPrecipitationHeightCm"), MaxPrecipitationHeightCm);
    return Json;
}

bool FLevelWeatherSettings::FromJson(const TSharedPtr<FJsonObject>& Json)
{
    if (!Json.IsValid())
    {
        return false;
    }

    Json->TryGetBoolField(TEXT("bEnabled"), bEnabled);
    Json->TryGetStringField(TEXT("Preset"), Preset);
    Json->TryGetNumberField(TEXT("Intensity"), Intensity);

    double LoadedTickInterval = TickIntervalSeconds;
    if (Json->TryGetNumberField(TEXT("TickIntervalSeconds"), LoadedTickInterval) && FMath::IsFinite(LoadedTickInterval))
    {
        TickIntervalSeconds = FMath::Clamp(static_cast<float>(LoadedTickInterval), 0.05f, 3600.0f);
    }

    Json->TryGetBoolField(TEXT("bAutoCycle"), bAutoCycle);

    double LoadedMinTicks = MinDurationTicks;
    if (Json->TryGetNumberField(TEXT("MinDurationTicks"), LoadedMinTicks) && FMath::IsFinite(LoadedMinTicks))
    {
        MinDurationTicks = FMath::Clamp(FMath::RoundToInt(FMath::Clamp(LoadedMinTicks, 1.0, 100000000.0)), 1, 100000000);
    }

    double LoadedMaxTicks = MaxDurationTicks;
    if (Json->TryGetNumberField(TEXT("MaxDurationTicks"), LoadedMaxTicks) && FMath::IsFinite(LoadedMaxTicks))
    {
        MaxDurationTicks = FMath::Clamp(FMath::RoundToInt(FMath::Clamp(LoadedMaxTicks, 1.0, 100000000.0)), MinDurationTicks, 100000000);
    }
    MaxDurationTicks = FMath::Max(MinDurationTicks, MaxDurationTicks);

    auto LoadWeight = [Json](const TCHAR* FieldName, float& OutValue)
    {
        double LoadedValue = OutValue;
        if (Json->TryGetNumberField(FieldName, LoadedValue) && FMath::IsFinite(LoadedValue))
        {
            OutValue = FMath::Clamp(static_cast<float>(LoadedValue), 0.0f, 1000000.0f);
        }
    };
    LoadWeight(TEXT("ClearWeight"), ClearWeight);
    LoadWeight(TEXT("RainWeight"), RainWeight);
    LoadWeight(TEXT("SnowWeight"), SnowWeight);
    Json->TryGetBoolField(TEXT("bLimitPrecipitationHeight"), bLimitPrecipitationHeight);
    double LoadedMaxPrecipHeight = MaxPrecipitationHeightCm;
    if (Json->TryGetNumberField(TEXT("MaxPrecipitationHeightCm"), LoadedMaxPrecipHeight) && FMath::IsFinite(LoadedMaxPrecipHeight))
    {
        MaxPrecipitationHeightCm = FMath::Clamp(LoadedMaxPrecipHeight, -1.0e8, 1.0e8);
    }
    Intensity = FMath::Clamp(FMath::IsFinite(Intensity) ? Intensity : 1.0f, 0.0f, 10.0f);
    return true;
}

TSharedRef<FJsonObject> FLevelGameplaySettings::ToJson() const
{
    TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
    Json->SetStringField(TEXT("WorldGameMode"), WorldGameMode);
    Json->SetBoolField(TEXT("bCheatsEnabled"), bCheatsEnabled);
    Json->SetBoolField(TEXT("bCreativeRagdollEnabled"), bCreativeRagdollEnabled);
    Json->SetBoolField(TEXT("bLuaPrintToChat"), bLuaPrintToChat);
    Json->SetBoolField(TEXT("bLockLuaPrintToChat"), bLockLuaPrintToChat);
    Json->SetNumberField(TEXT("PlayerMaxHealth"), FMath::Max(1.0f, PlayerMaxHealth));
    Json->SetNumberField(TEXT("PlayerMassKg"), FMath::Clamp(PlayerMassKg, 1.0f, 10000.0f));
    Json->SetNumberField(TEXT("PlayerPushTractionCoefficient"), FMath::Clamp(PlayerPushTractionCoefficient, 0.0f, 2.0f));
    Json->SetNumberField(TEXT("PlayerStrength"), FMath::Clamp(PlayerStrength, 0.0f, 100.0f));
    return Json;
}

bool FLevelGameplaySettings::FromJson(const TSharedPtr<FJsonObject>& Json)
{
    if (!Json.IsValid())
    {
        return false;
    }

    Json->TryGetStringField(TEXT("WorldGameMode"), WorldGameMode);
    Json->TryGetBoolField(TEXT("bCheatsEnabled"), bCheatsEnabled);
    Json->TryGetBoolField(TEXT("bCreativeRagdollEnabled"), bCreativeRagdollEnabled);
    Json->TryGetBoolField(TEXT("bLuaPrintToChat"), bLuaPrintToChat);
    Json->TryGetBoolField(TEXT("bLockLuaPrintToChat"), bLockLuaPrintToChat);
    double LoadedMaxHealth = PlayerMaxHealth;
    if (Json->TryGetNumberField(TEXT("PlayerMaxHealth"), LoadedMaxHealth) && FMath::IsFinite(LoadedMaxHealth))
    {
        PlayerMaxHealth = FMath::Clamp(static_cast<float>(LoadedMaxHealth), 1.0f, 1000000000.0f);
    }

    double LoadedMassKg = PlayerMassKg;
    if (Json->TryGetNumberField(TEXT("PlayerMassKg"), LoadedMassKg) && FMath::IsFinite(LoadedMassKg))
    {
        PlayerMassKg = FMath::Clamp(static_cast<float>(LoadedMassKg), 1.0f, 10000.0f);
    }

    double LoadedTraction = PlayerPushTractionCoefficient;
    if (Json->TryGetNumberField(TEXT("PlayerPushTractionCoefficient"), LoadedTraction) && FMath::IsFinite(LoadedTraction))
    {
        PlayerPushTractionCoefficient = FMath::Clamp(static_cast<float>(LoadedTraction), 0.0f, 2.0f);
    }

    double LoadedStrength = PlayerStrength;
    if (Json->TryGetNumberField(TEXT("PlayerStrength"), LoadedStrength) && FMath::IsFinite(LoadedStrength))
    {
        PlayerStrength = FMath::Clamp(static_cast<float>(LoadedStrength), 0.0f, 100.0f);
    }
    return true;
}

UWorldData::UWorldData()
{
    Version = V3DSimulatorJsonMetadata::SchemaVersion;
    WorldName = TEXT("New World");
    Latitude = 38.0f;
    Longitude = 127.0f;
    AxialTilt = 23.5f;
    OneYearDays = 365.0f;
    OneDayTime = 24.0f * 60.0f * 60.0f;
    // A new .dat starts at local noon. With no star-dome dependency, midnight is correctly
    // almost black and was easily mistaken for a missing WorldEnvManager during the first Play.
    WorldTime = OneDayTime * 0.5f;
    TimeSpeed = 60.0f;
    SunAngularRadius = V3DPhysicalMaterial::DefaultSunAngularRadiusRadians;
    MoonAngularRadius = V3DPhysicalMaterial::DefaultMoonAngularRadiusRadians;
    bOcean = false;
    OceanHeightCm = 0.0;
    bAllowProjectAssets = false;
    RequiredModules.Reset();
    AllowedModules.Reset();
    bAllowPlayerSwitching = true;
    DefaultPlayerCharacter.Reset();
    WorldIcon.Reset();
    PlayerLocation = FVector::ZeroVector;
    // An empty value means that no external character has been selected yet. The previous
    // "Player" placeholder was indistinguishable from a real filename and blocked first-run GLBs.
    Player.Reset();
}

bool UWorldData::DeserializeData(UWorldData *Data, TSharedPtr<FJsonObject> Json)
{
    if (IsValid(Data) && V3DSimulatorJsonMetadata::IsSupportedVersion(Json))
    {
        // Validate both nested schemas before modifying an existing live world.
        FV3DEnvironmentConfig Environment;
        FV3DWorldFogConfig Fog;
        FString Error;
        if (!FV3DEnvironmentConfig::Parse(Json, Environment, Error)
            || !FV3DWorldFogConfig::ParseWorldConfig(Json, Fog, Error))
        {
            UE_LOG(LogTemp, Error, TEXT("%s"), *Error);
            return false;
        }
        Data->Version = V3DSimulatorJsonMetadata::SchemaVersion;
        Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldName, Data->WorldName);
        Json->TryGetNumberField(LATITUDE, Data->Latitude);
        Json->TryGetNumberField(LONGITUDE, Data->Longitude);
        Json->TryGetNumberField(AXIAL_TILT, Data->AxialTilt);
        Json->TryGetNumberField(ONE_YEAR_DAYS, Data->OneYearDays);
        Json->TryGetNumberField(ONE_DAY_TIME, Data->OneDayTime);
        Json->TryGetNumberField(TIME_SPEED, Data->TimeSpeed);
        double LoadedSunRadius = Data->SunAngularRadius;
        if (Json->TryGetNumberField(TEXT("SunAngularRadius"), LoadedSunRadius) && FMath::IsFinite(LoadedSunRadius))
        {
            Data->SunAngularRadius = FMath::Clamp(static_cast<float>(LoadedSunRadius),
                V3DPhysicalMaterial::MinCelestialAngularRadiusRadians,
                V3DPhysicalMaterial::MaxCelestialAngularRadiusRadians);
        }
        double LoadedMoonRadius = Data->MoonAngularRadius;
        if (Json->TryGetNumberField(TEXT("MoonAngularRadius"), LoadedMoonRadius) && FMath::IsFinite(LoadedMoonRadius))
        {
            Data->MoonAngularRadius = FMath::Clamp(static_cast<float>(LoadedMoonRadius),
                V3DPhysicalMaterial::MinCelestialAngularRadiusRadians,
                V3DPhysicalMaterial::MaxCelestialAngularRadiusRadians);
        }
        Json->TryGetBoolField(OCEAN, Data->bOcean);
        double LoadedOceanHeight = Data->OceanHeightCm;
        if (Json->TryGetNumberField(TEXT("OceanHeightCm"), LoadedOceanHeight) && FMath::IsFinite(LoadedOceanHeight))
        {
            Data->OceanHeightCm = LoadedOceanHeight;
        }
        Json->TryGetBoolField(V3DSimulatorJsonMetadata::AllowProjectAssets, Data->bAllowProjectAssets);
        auto ReadUuidList = [&](const TCHAR* FieldKey, TArray<FString>& Target)
        {
            Target.Reset();
            const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
            if (!Json->TryGetArrayField(FieldKey, Arr) || !Arr) return;
            TSet<FString> Seen;
            for (const TSharedPtr<FJsonValue>& Entry : *Arr)
            {
                FString Raw;
                FGuid Parsed;
                if (Entry.IsValid() && Entry->TryGetString(Raw) && FGuid::Parse(Raw.TrimStartAndEnd(), Parsed) && Parsed.IsValid())
                {
                    const FString Canon = Parsed.ToString(EGuidFormats::DigitsWithHyphensLower);
                    if (!Seen.Contains(Canon)) { Seen.Add(Canon); Target.Add(Canon); }
                }
            }
        };
        ReadUuidList(V3DSimulatorJsonMetadata::RequiredModules, Data->RequiredModules);
        ReadUuidList(V3DSimulatorJsonMetadata::AllowedModules, Data->AllowedModules);
        Json->TryGetBoolField(V3DSimulatorJsonMetadata::AllowPlayerSwitching, Data->bAllowPlayerSwitching);
        if (Json->TryGetStringField(V3DSimulatorJsonMetadata::DefaultPlayerCharacter, Data->DefaultPlayerCharacter))
        {
            Data->DefaultPlayerCharacter.TrimStartAndEndInline();
        }
        if (Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldIcon, Data->WorldIcon))
        {
            Data->WorldIcon.TrimStartAndEndInline();
        }

        Data->Audio = MoveTemp(Environment.Audio);
        Data->Waters = MoveTemp(Environment.Waters);
        Data->Fog = MoveTemp(Fog);
        if (Data->Fog.CloudJson.IsValid() && !Json->HasField(TEXT("Cloud")))
        {
            Data->Cloud.FromJson(Data->Fog.CloudJson);
        }
        const TSharedPtr<FJsonObject>* CloudObject = nullptr;
        if (Json->TryGetObjectField(TEXT("Cloud"), CloudObject) && CloudObject && CloudObject->IsValid())
        {
            Data->Cloud.FromJson(*CloudObject);
        }

        const TSharedPtr<FJsonObject>* WeatherObject = nullptr;
        if (Json->TryGetObjectField(TEXT("Weather"), WeatherObject) && WeatherObject && WeatherObject->IsValid())
        {
            Data->Weather.FromJson(*WeatherObject);
        }

        const TSharedPtr<FJsonObject>* GameplayObject = nullptr;
        if (Json->TryGetObjectField(TEXT("Gameplay"), GameplayObject) && GameplayObject && GameplayObject->IsValid())
        {
            Data->Gameplay.FromJson(*GameplayObject);
        }
        return true;
    }
    return false;
}
