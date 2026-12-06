// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once
#include <array>
#include <cmath>
#include <cstddef>

// Value-only optics and transition math. No engine objects, allocation, or mutable global state.
namespace V3DFog
{
    enum EField : std::size_t
    {
        Density, HeightFalloff, StartDistanceCm, MaxOpacity,
        ColorR, ColorG, ColorB, ScatteringDistribution, ExtinctionScale,
        ViewDistanceCm, AlbedoR, AlbedoG, AlbedoB, FieldCount
    };

    struct FProfile
    {
        std::array<float, FieldCount> Values = {
            .0005f, .2f, 2000.f, .75f, .025f, .035f, .048f, .25f, .8f,
            8000.f, .78f, .82f, .86f
        };
        float& operator[](EField Field) { return Values[Field]; }
        float operator[](EField Field) const { return Values[Field]; }
        bool operator==(const FProfile& Other) const { return Values == Other.Values; }
        bool operator!=(const FProfile& Other) const { return !(*this == Other); }
    };

    struct FPatch
    {
        FProfile Values;
        std::array<bool, FieldCount> Overrides{};
        void Set(EField Field, float Value) { Values[Field] = Value; Overrides[Field] = true; }
        FProfile Apply(FProfile Base) const
        {
            for (std::size_t I = 0; I < FieldCount; ++I)
                if (Overrides[I]) Base.Values[I] = Values.Values[I];
            return Base;
        }
    };

    inline float Unit(float Value)
    {
        return !std::isfinite(Value) ? 0.f : (Value < 0.f ? 0.f : (Value > 1.f ? 1.f : Value));
    }

    inline float SmoothStep01(float Edge0, float Edge1, float Value)
    {
        if (!std::isfinite(Value) || Edge1 <= Edge0) return 0.f;
        const float T = Unit((Value - Edge0) / (Edge1 - Edge0));
        return T * T * (3.f - 2.f * T);
    }

    struct FDayNightLighting
    {
        std::array<float, 3> InscatteringScale = {1.f, 1.f, 1.f};
        std::array<float, 3> DirectionalScale = {.35f, .35f, .35f};
    };

    /**
     * Computes realistic day/twilight/night RGB multipliers for height fog inscattering
     * from solar and lunar elevation sines (-1..1).
     * Daytime brightens fog naturally with sky luminance; sunrise/sunset adds warm horizon
     * scatter; nighttime darkens fog deeply with subtle cool moonlight fill.
     */
    inline FDayNightLighting EvaluateDayNightLighting(float SunElevationSin, float MoonElevationSin)
    {
        const float SafeSun = std::isfinite(SunElevationSin) ? SunElevationSin : 0.5f;
        const float SafeMoon = std::isfinite(MoonElevationSin) ? MoonElevationSin : -1.f;

        const float DayFactor = SmoothStep01(-0.06f, 0.26f, SafeSun);
        const float HighNoonBoost = SmoothStep01(0.15f, 0.75f, SafeSun);
        const float NightFactor = 1.f - SmoothStep01(-0.08f, 0.10f, SafeSun);
        const float MoonFill = SmoothStep01(-0.02f, 0.25f, SafeMoon);
        const float TwilightFactor = SmoothStep01(-0.12f, 0.01f, SafeSun)
            * (1.f - SmoothStep01(0.02f, 0.24f, SafeSun));

        // Base ambient sky brightness: dark at night (0.045..0.115 with moonlight), bright by day (1.0..1.55).
        const float NightLuminance = NightFactor * (0.045f + 0.070f * MoonFill);
        const float DayLuminance = DayFactor * (1.00f + 0.55f * HighNoonBoost);

        // Combine cool moonlit night, warm golden twilight, and crisp daylight tints.
        FDayNightLighting Out;
        Out.InscatteringScale[0] = NightLuminance * 0.72f + TwilightFactor * 0.58f + DayLuminance * 1.00f;
        Out.InscatteringScale[1] = NightLuminance * 0.84f + TwilightFactor * 0.34f + DayLuminance * 1.02f;
        Out.InscatteringScale[2] = NightLuminance * 1.15f + TwilightFactor * 0.20f + DayLuminance * 1.06f;

        // Directional inscattering follows the active celestial light (warm sun vs faint cool moon).
        const float DirDay = DayFactor * 0.45f;
        const float DirTwilight = TwilightFactor * 0.35f;
        const float DirMoon = NightFactor * MoonFill * 0.035f;
        Out.DirectionalScale[0] = DirMoon * 0.75f + DirTwilight * 1.35f + DirDay * 1.00f;
        Out.DirectionalScale[1] = DirMoon * 0.88f + DirTwilight * 0.82f + DirDay * 0.98f;
        Out.DirectionalScale[2] = DirMoon * 1.15f + DirTwilight * 0.48f + DirDay * 0.94f;
        return Out;
    }

    /**
     * Computes the post-process Distance Horizon Fog linear RGB color from the active fog
     * profile chromatic tint, solar/lunar elevation sines (-1..1), and overcast weather state.
     *
     * Unlike ExponentialHeightFog's low-luminance InscatteringColor (~0.025..0.048), the
     * distance horizon fog post-process directly unifies distant geometry and the horizon band,
     * so daytime values match bright atmospheric sky haze instead of rendering dark gray.
     */
    inline std::array<float, 3> EvaluateDistanceHorizonFogColor(
        const FProfile& Profile,
        float SunElevationSin,
        float MoonElevationSin,
        float OvercastAlpha = 0.f,
        bool bSnowWeather = false,
        float ActualSkyBrightness = -1.f)
    {
        const float SafeSun = std::isfinite(SunElevationSin) ? SunElevationSin : 0.5f;
        const float SafeMoon = std::isfinite(MoonElevationSin) ? MoonElevationSin : -1.f;
        const float Overcast = Unit(OvercastAlpha);

        // Anchor day/twilight tightly to actual sky illumination when available so dusk/night
        // transitions never lag behind the rendered SkyAtmosphere or blow out under auto-exposure.
        const float ElevDay = SmoothStep01(-0.02f, 0.22f, SafeSun);
        const float HasMeasuredSky = (std::isfinite(ActualSkyBrightness) && ActualSkyBrightness >= 0.f) ? 1.f : 0.f;
        const float MeasuredDay = Unit(ActualSkyBrightness);
        const float DayFactor = HasMeasuredSky > 0.5f ? (ElevDay * 0.25f + MeasuredDay * 0.75f) : ElevDay;
        const float HighNoonFactor = SmoothStep01(0.18f, 0.72f, SafeSun);
        const float NightFactor = 1.f - SmoothStep01(-0.04f, 0.06f, SafeSun);
        const float MoonFill = SmoothStep01(-0.02f, 0.25f, SafeMoon);
        const float TwilightRaw = SmoothStep01(-0.05f, 0.01f, SafeSun)
            * (1.f - SmoothStep01(0.02f, 0.18f, SafeSun));
        const float TwilightFactor = HasMeasuredSky > 0.5f
            ? TwilightRaw * SmoothStep01(0.01f, 0.18f, MeasuredDay)
            : TwilightRaw;

        const auto LerpF = [](float A, float B, float T) { return A + (B - A) * T; };

        const std::array<float, 3> DayClear = {
            LerpF(0.58f, 0.66f, HighNoonFactor),
            LerpF(0.72f, 0.80f, HighNoonFactor),
            LerpF(0.88f, 0.96f, HighNoonFactor)
        };
        const std::array<float, 3> TwilightClear = { 0.42f, 0.24f, 0.16f };
        // Keep night linear luminance very low so UE auto-exposure at night does not lift fog into bright gray/white.
        const std::array<float, 3> NightClear = {
            LerpF(0.0016f, 0.0032f, MoonFill),
            LerpF(0.0024f, 0.0048f, MoonFill),
            LerpF(0.0048f, 0.0090f, MoonFill)
        };

        const std::array<float, 3> DayOvercast = bSnowWeather
            ? std::array<float, 3>{ 0.68f, 0.74f, 0.82f }
            : std::array<float, 3>{ 0.38f, 0.43f, 0.50f };
        const std::array<float, 3> TwilightOvercast = bSnowWeather
            ? std::array<float, 3>{ 0.26f, 0.22f, 0.24f }
            : std::array<float, 3>{ 0.15f, 0.13f, 0.15f };
        const std::array<float, 3> NightOvercast = bSnowWeather
            ? std::array<float, 3>{ 0.0026f, 0.0032f, 0.0046f }
            : std::array<float, 3>{ 0.0012f, 0.0016f, 0.0024f };

        std::array<float, 3> Base{};
        for (std::size_t I = 0; I < 3; ++I)
        {
            const float DayC = LerpF(DayClear[I], DayOvercast[I], Overcast);
            const float TwilightC = LerpF(TwilightClear[I], TwilightOvercast[I], Overcast);
            const float NightC = LerpF(NightClear[I], NightOvercast[I], Overcast);
            Base[I] = NightC * NightFactor + TwilightC * TwilightFactor + DayC * DayFactor;
        }

        // Preserve biome/weather chromatic tint from Profile[ColorR..B] without letting
        // ExponentialHeightFog's low linear luminance darken the daytime horizon fog.
        const float R = std::isfinite(Profile[ColorR]) && Profile[ColorR] > 0.f ? Profile[ColorR] : 0.f;
        const float G = std::isfinite(Profile[ColorG]) && Profile[ColorG] > 0.f ? Profile[ColorG] : 0.f;
        const float B = std::isfinite(Profile[ColorB]) && Profile[ColorB] > 0.f ? Profile[ColorB] : 0.f;
        const float MaxC = (R > G ? (R > B ? R : B) : (G > B ? G : B));
        if (MaxC > 1.0e-4f)
        {
            static constexpr std::array<float, 3> DefaultChroma = {
                0.025f / 0.048f,
                0.035f / 0.048f,
                1.0f
            };
            const std::array<float, 3> ProfileChroma = { R / MaxC, G / MaxC, B / MaxC };
            std::array<float, 3> Tint{};
            for (std::size_t I = 0; I < 3; ++I)
            {
                const float Ratio = ProfileChroma[I] / DefaultChroma[I];
                Tint[I] = Ratio < 0.65f ? 0.65f : (Ratio > 1.35f ? 1.35f : Ratio);
            }
            const float TintLuma = 0.2126f * Tint[0] + 0.7152f * Tint[1] + 0.0722f * Tint[2];
            if (TintLuma > 1.0e-4f)
            {
                for (std::size_t I = 0; I < 3; ++I)
                {
                    Base[I] *= LerpF(1.0f, Tint[I] / TintLuma, 0.60f);
                }
            }
        }
        return Base;
    }

    inline FProfile Blend(const FProfile& From, const FProfile& To, float Weight)
    {
        const float T = Unit(Weight);
        if (T == 0.f) return From;
        if (T == 1.f) return To;
        FProfile Result;
        for (std::size_t I = 0; I < FieldCount; ++I)
            Result.Values[I] = From.Values[I] + (To.Values[I] - From.Values[I]) * T;
        return Result;
    }

    // Global is immutable. Omitted fields inherit; weather overrides only its authored fields.
    inline FProfile Resolve(const FProfile& Global, const FPatch* Biome,
        const FPatch* Weather, float WeatherWeight)
    {
        const FProfile Base = Biome ? Biome->Apply(Global) : Global;
        return Weather ? Blend(Base, Weather->Apply(Base), WeatherWeight) : Base;
    }

    struct FTransition
    {
        FProfile Current, Start, Target;
        float Elapsed = 0.f;
        bool Initialized = false;

        void Reset() { *this = FTransition(); }
        const FProfile& Update(const FProfile& Next, float DeltaSeconds, float Duration)
        {
            if (!Initialized || !std::isfinite(Duration) || Duration <= 0.f)
            {
                Current = Start = Target = Next;
                Elapsed = 0.f;
                Initialized = true;
                return Current;
            }
            if (Next != Target)
            {
                Start = Current; Target = Next; Elapsed = 0.f;
            }
            if (Current == Target) return Current;
            if (std::isfinite(DeltaSeconds) && DeltaSeconds > 0.f)
                Elapsed = DeltaSeconds >= Duration - Elapsed ? Duration : Elapsed + DeltaSeconds;
            const float T = Unit(Elapsed / Duration);
            Current = Blend(Start, Target, T * T * (3.f - 2.f * T));
            return Current;
        }
    };
}
