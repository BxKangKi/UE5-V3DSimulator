// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file DynamicLightSubsystem.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Quality-scaled active dynamic light & shadow budgets,
 * hysteresis distance culling, and throttled (1-2 per tick) light/decal transitions.
 */

#include "Model/DynamicLightSubsystem.h"
#include "Setting/GameSettings.h"
#include "System/GameManagerSubSystem.h"
#include "Async/ParallelFor.h"
#include <algorithm>
#include "CollisionQueryParams.h"
#include "HAL/IConsoleManager.h"
#include "Model/DynamicPointLightComponent.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SkyLightComponent.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/GameUserSettings.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Subsystems/SubsystemCollection.h"
#include "System/GameUpdateSubSystem.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/V3DSimulatorGameInstance.h"
#include "GameFramework/Actor.h"
#include "Camera/PlayerCameraManager.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"

namespace DynamicLightParamNames
{
    FORCEINLINE const FName& Param_AlphaExp() { static const FName Name(TEXT("AlphaExp")); return Name; }
    FORCEINLINE const FName& Param_AttenuationRadius() { static const FName Name(TEXT("AttenuationRadius")); return Name; }
    FORCEINLINE const FName& Param_Color() { static const FName Name(TEXT("Color")); return Name; }
    FORCEINLINE const FName& Param_Emissive() { static const FName Name(TEXT("Emissive")); return Name; }
    FORCEINLINE const FName& Param_Intensity() { static const FName Name(TEXT("Intensity")); return Name; }
    FORCEINLINE const FName& Param_LightColor() { static const FName Name(TEXT("LightColor")); return Name; }
    FORCEINLINE const FName& Param_MaxOpacity() { static const FName Name(TEXT("MaxOpacity")); return Name; }
    FORCEINLINE const FName& Param_MinOpacity() { static const FName Name(TEXT("MinOpacity")); return Name; }
    FORCEINLINE const FName& Param_Opacity() { static const FName Name(TEXT("Opacity")); return Name; }
    FORCEINLINE const FName& Param_Radius() { static const FName Name(TEXT("Radius")); return Name; }
}


namespace
{
    /** Lightweight 5-plane camera frustum (Near + Left/Right/Top/Bottom) for sphere culling. */
    struct FLightViewFrustum
    {
        FVector Origin = FVector::ZeroVector;
        FVector Normals[5];

        static FLightViewFrustum Build(
            const FVector& CamPos,
            const FRotator& CamRot,
            const float HorizontalFovDeg,
            const float AspectRatio)
        {
            FLightViewFrustum Out;
            Out.Origin = CamPos;
            const FRotationMatrix RotMat(CamRot);
            const FVector Forward = RotMat.GetScaledAxis(EAxis::X).GetSafeNormal();
            const FVector Right   = RotMat.GetScaledAxis(EAxis::Y).GetSafeNormal();
            const FVector Up      = RotMat.GetScaledAxis(EAxis::Z).GetSafeNormal();

            // Add a small angular margin (~6 deg) to avoid pop-in during rapid camera turns.
            const float HalfHFov = FMath::DegreesToRadians(FMath::Clamp(HorizontalFovDeg * 0.5f + 6.0f, 15.0f, 82.0f));
            const float SafeAspect = FMath::Clamp(AspectRatio, 0.4f, 4.0f);
            const float HalfVFov = FMath::Atan(FMath::Tan(HalfHFov) / SafeAspect);

            const float CosH = FMath::Cos(HalfHFov);
            const float SinH = FMath::Sin(HalfHFov);
            const float CosV = FMath::Cos(HalfVFov);
            const float SinV = FMath::Sin(HalfVFov);

            Out.Normals[0] = Forward;
            Out.Normals[1] = (Forward * SinH + Right * CosH).GetSafeNormal();
            Out.Normals[2] = (Forward * SinH - Right * CosH).GetSafeNormal();
            Out.Normals[3] = (Forward * SinV + Up * CosV).GetSafeNormal();
            Out.Normals[4] = (Forward * SinV - Up * CosV).GetSafeNormal();
            return Out;
        }

        FORCEINLINE bool IntersectsSphere(const FVector& Center, const float Radius) const
        {
            const FVector Delta = Center - Origin;
            const float NegRadius = -Radius;
            for (int32 i = 0; i < 5; ++i)
            {
                if (FVector::DotProduct(Delta, Normals[i]) < NegRadius)
                {
                    return false;
                }
            }
            return true;
        }
    };

    struct FDynamicLightQualityBudget
    {
        int32 MaxActiveLights = 64;
        int32 MaxShadowLights = 4;
        int32 MaxActiveDecals = 24;
        float DistanceScaleSq = 1.0f;
        int32 MaxTransitionsPerTick = 2;
        int32 MaxDecalCreationsPerTick = 1;
    };

    FDynamicLightQualityBudget ResolveLightQualityBudget(const UWorld* World = nullptr)
    {
        if (World)
        {
            if (const UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(const_cast<UWorld*>(World)))
            {
                if (const UGameSettings* GameSettings = Manager->GetGameSettings(); IsValid(GameSettings) && GameSettings->bCinematicMode)
                {
                    FDynamicLightQualityBudget CinematicBudget;
                    CinematicBudget.MaxActiveLights = MAX_int32;
                    CinematicBudget.MaxShadowLights = 64;
                    CinematicBudget.MaxActiveDecals = 0; // Zero decals: render all lights as real lights.
                    CinematicBudget.DistanceScaleSq = 100.0f;
                    CinematicBudget.MaxTransitionsPerTick = MAX_int32;
                    CinematicBudget.MaxDecalCreationsPerTick = 0;
                    return CinematicBudget;
                }
            }
        }
        int32 Quality = 2; // Default High
        if (GEngine)
        {
            if (const UGameUserSettings* Settings = GEngine->GetGameUserSettings())
            {
                Quality = FMath::Clamp(Settings->GetShadingQuality(), 0, 4);
            }
        }

        FDynamicLightQualityBudget Budget;
        switch (Quality)
        {
        case 0: // Low
            Budget.MaxActiveLights = 48;
            Budget.MaxShadowLights = 2;
            Budget.MaxActiveDecals = 4096;
            Budget.DistanceScaleSq = 0.85f * 0.85f;
            Budget.MaxTransitionsPerTick = 6;
            Budget.MaxDecalCreationsPerTick = 4;
            break;
        case 1: // Medium
            Budget.MaxActiveLights = 96;
            Budget.MaxShadowLights = 4;
            Budget.MaxActiveDecals = 4096;
            Budget.DistanceScaleSq = 1.0f;
            Budget.MaxTransitionsPerTick = 8;
            Budget.MaxDecalCreationsPerTick = 6;
            break;
        case 2: // High
            Budget.MaxActiveLights = 192;
            Budget.MaxShadowLights = 8;
            Budget.MaxActiveDecals = 4096;
            Budget.DistanceScaleSq = 1.25f * 1.25f;
            Budget.MaxTransitionsPerTick = 10;
            Budget.MaxDecalCreationsPerTick = 8;
            break;
        case 3: // Epic
            Budget.MaxActiveLights = 320;
            Budget.MaxShadowLights = 12;
            Budget.MaxActiveDecals = 4096;
            Budget.DistanceScaleSq = 1.50f * 1.50f;
            Budget.MaxTransitionsPerTick = 12;
            Budget.MaxDecalCreationsPerTick = 8;
            break;
        case 4: // Cinematic
        default:
            Budget.MaxActiveLights = 512;
            Budget.MaxShadowLights = 16;
            Budget.MaxActiveDecals = 4096;
            Budget.DistanceScaleSq = 1.80f * 1.80f;
            Budget.MaxTransitionsPerTick = 16;
            Budget.MaxDecalCreationsPerTick = 10;
            break;
        }
#if PLATFORM_ANDROID || PLATFORM_IOS
        Budget.MaxActiveLights = FMath::Max(16, Budget.MaxActiveLights / 2);
        Budget.MaxShadowLights = Budget.MaxShadowLights / 2;
        Budget.MaxActiveDecals = 512;
#endif
        if (const IConsoleVariable* ShadowCvar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.ShadowQuality")))
        {
            if (ShadowCvar->GetInt() <= 0)
            {
                Budget.MaxShadowLights = 0;
            }
        }
        return Budget;
    }

    void DestroyManagedDecal(UDecalComponent* Decal)
    {
        if (!IsValid(Decal))
        {
            return;
        }

        Decal->SetDecalMaterial(nullptr);
        if (AActor* Owner = Decal->GetOwner(); IsValid(Owner))
        {
            Owner->RemoveInstanceComponent(Decal);
        }
        Decal->UnregisterComponent();
        Decal->DestroyComponent();
    }

    struct FPhysicalLightDecalParams
    {
        FLinearColor DecalColor = FLinearColor(1.0f, 1.0f, 1.0f, 1.0f);
        FRotator DecalRotation = FRotator(-90.0f, 0.0f, 0.0f);
        float DecalRadius = 100.0f;
        float AttenuationRadius = 100.0f;
        float Opacity = 0.0f;
        float MaxOpacity = 0.25f;
        float EmissiveIntensity = 0.0f;
        float AlphaExp = 2.0f;
        bool bShouldRender = true;
    };

    /**
     * Computes physically-calibrated HDR light decal parameters matching a real UE5 UPointLightComponent:
     * - Accounts for LightColor, ColorTemperature, AttenuationRadius, SourceRadius/SourceLength,
     *   receiving surface distance & Lambertian incidence angle (N dot L), IntensityUnits
     *   (Lumens / Candelas / EV / Nits / Unitless), and inverse-squared vs exponent falloff.
     * - Compensates for BOTH M_DynamicLightDecal's (Falloff * Opacity) emissive scaling AND
     *   UE5 DBM_Translucent's BF_SourceAlpha hardware blend (effective ClampedOpacity^2) so
     *   linear HDR SceneColor addition (> 1.0 allowed) matches a real UE5 PointLight.
     * - Factors in live day/night ambient illuminance (plus indoor ceiling shade detection during daytime)
     *   so weak outdoor point lights naturally fade out in bright daylight while indoor & nighttime lights shine.
     */
    FPhysicalLightDecalParams ComputePhysicalLightDecalParams(
        const UDynamicPointLightComponent* LightComp,
        float WorldAmbientLux)
    {
        FPhysicalLightDecalParams Out;
        if (!IsValid(LightComp))
        {
            Out.bShouldRender = false;
            return Out;
        }

        const float AttenuationRadius = FMath::Max(1.0f, LightComp->AttenuationRadius);
        const float MaxAllowedSize = FMath::Max(AttenuationRadius, LightComp->GetMaxLightDecalSize());
        Out.AttenuationRadius = AttenuationRadius;
        Out.DecalRadius = FMath::Clamp(AttenuationRadius, 1.0f, MaxAllowedSize);

        // Combine authored linear LightColor with Kelvin ColorTemperature; preserve exact chromaticity & energy.
        FLinearColor Tint = LightComp->GetLightColor();
        if (LightComp->bUseTemperature)
        {
            Tint *= FLinearColor::MakeFromColorTemperature(LightComp->Temperature);
        }
        Tint.R = FMath::Max(0.0f, Tint.R);
        Tint.G = FMath::Max(0.0f, Tint.G);
        Tint.B = FMath::Max(0.0f, Tint.B);
        const float MaxCh = FMath::Max3(Tint.R, Tint.G, Tint.B);
        float ColorEnergyScale = 1.0f;
        if (MaxCh > KINDA_SMALL_NUMBER)
        {
            ColorEnergyScale = MaxCh;
            Tint.R /= MaxCh;
            Tint.G /= MaxCh;
            Tint.B /= MaxCh;
        }
        else
        {
            Tint = FLinearColor::White;
        }

        const float RawIntensity = FMath::Max(0.0f, LightComp->Intensity);
        if (RawIntensity <= KINDA_SMALL_NUMBER)
        {
            Out.DecalColor = FLinearColor(Tint.R, Tint.G, Tint.B, 0.0f);
            Out.Opacity = 0.0f;
            Out.EmissiveIntensity = 0.0f;
            Out.bShouldRender = false;
            return Out;
        }

        // Convert authored IntensityUnits to luminous intensity in Candelas (cd) matching UE5 ULocalLightComponent.
        const float SourceRadiusM = FMath::Max(0.0f, LightComp->SourceRadius * 0.01f);
        const float SourceLengthM = FMath::Max(0.0f, LightComp->SourceLength * 0.01f);
        const float SourceAreaM2 = FMath::Max(
            0.01f,
            4.0f * PI * SourceRadiusM * SourceRadiusM + 2.0f * PI * SourceRadiusM * SourceLengthM);

        float Candelas = 0.0f;
        switch (LightComp->IntensityUnits)
        {
        case ELightUnits::Lumens:
            Candelas = RawIntensity / (4.0f * PI);
            break;
        case ELightUnits::Candelas:
            Candelas = RawIntensity;
            break;
        case ELightUnits::EV:
            Candelas = FMath::Pow(2.0f, FMath::Clamp(RawIntensity, -8.0f, 20.0f));
            break;
        case ELightUnits::Nits:
            Candelas = RawIntensity * SourceAreaM2;
            break;
        case ELightUnits::Unitless:
        default:
            // UE5 inverse-squared unitless conversion: 16 / 10000 = 1 / 625 (5000 unitless == 8.0 cd).
            Candelas = LightComp->bUseInverseSquaredFalloff ? (RawIntensity / 625.0f) : (RawIntensity * 12.0f);
            break;
        }

        // Probe receiving surfaces around the light (down + forward + cardinal axes) to find
        // the nearest lit surface distance, incidence angle (N dot L), and projection axis.
        float SurfaceDistCm = AttenuationRadius * 0.35f;
        float NdotL = 0.85f;
        bool bUnderDaytimeRoof = false;
        Out.DecalRotation = FRotator(-90.0f, 0.0f, 0.0f);
        if (UWorld* World = LightComp->GetWorld())
        {
            const FVector Start = LightComp->GetComponentLocation();
            FCollisionQueryParams TraceParams(SCENE_QUERY_STAT(LightDecalRangeTrace), false);
            if (const AActor* Owner = LightComp->GetOwner())
            {
                TraceParams.AddIgnoredActor(Owner);
            }

            const FVector ProbeDirs[7] = {
                FVector(0.0, 0.0, -1.0),
                LightComp->GetForwardVector().GetSafeNormal(),
                FVector(1.0, 0.0, 0.0),
                FVector(-1.0, 0.0, 0.0),
                FVector(0.0, 1.0, 0.0),
                FVector(0.0, -1.0, 0.0),
                FVector(0.0, 0.0, 1.0)
            };

            float BestDist = AttenuationRadius;
            bool bFoundSurface = false;
            for (const FVector& Dir : ProbeDirs)
            {
                if (Dir.IsNearlyZero()) continue;
                FHitResult Hit;
                const FVector End = Start + Dir * static_cast<double>(AttenuationRadius);
                if (World->LineTraceSingleByChannel(Hit, Start, End, ECC_Visibility, TraceParams)
                    && Hit.bBlockingHit && Hit.Distance > 1.0f && Hit.Distance < BestDist)
                {
                    BestDist = Hit.Distance;
                    const FVector SurfaceNormal = Hit.ImpactNormal.GetSafeNormal();
                    if (!SurfaceNormal.IsNearlyZero())
                    {
                        NdotL = FMath::Clamp(static_cast<float>(FVector::DotProduct(SurfaceNormal, -Dir)), 0.25f, 1.0f);
                        Out.DecalRotation = (-SurfaceNormal).Rotation();
                    }
                    bFoundSurface = true;
                }
            }
            if (bFoundSurface)
            {
                SurfaceDistCm = FMath::Clamp(BestDist, 1.0f, AttenuationRadius * 0.90f);
            }

            // During bright daytime, check whether this light is sheltered indoors (under a roof/ceiling)
            // so indoor point lights remain properly visible while outdoor streetlights fade naturally in sunlight.
            if (WorldAmbientLux > 1.5f)
            {
                FHitResult SkyHit;
                const FVector SkyEnd = Start + FVector(0.0, 0.0, 2500.0);
                if (World->LineTraceSingleByChannel(SkyHit, Start, SkyEnd, ECC_Visibility, TraceParams)
                    && SkyHit.bBlockingHit)
                {
                    bUnderDaytimeRoof = true;
                }
            }
        }

        const float NormDist = FMath::Clamp(SurfaceDistCm / AttenuationRadius, 0.0f, 0.92f);
        const float NormDist2 = NormDist * NormDist;
        // UE5 smooth inverse-square distance window: (1 - (d/R)^4)^2.
        const float RadialWindow = FMath::Square(FMath::Clamp(1.0f - NormDist2 * NormDist2, 0.0f, 1.0f));

        // Compute surface illuminance (lux) and reflected HDR radiance (cd/m^2 = nits) matching a real UE5 PointLight.
        float IlluminanceLux = 0.0f;
        if (LightComp->bUseInverseSquaredFalloff)
        {
            const float DistM = FMath::Max(SurfaceDistCm * 0.01f, 0.15f);
            const float EffDistSqM2 = DistM * DistM + SourceRadiusM * SourceRadiusM + 0.04f;
            IlluminanceLux = (Candelas / EffDistSqM2) * RadialWindow * NdotL * ColorEnergyScale;
            Out.AlphaExp = 2.0f;
        }
        else
        {
            const float FalloffExp = FMath::Clamp(LightComp->LightFalloffExponent, 0.5f, 16.0f);
            const float DistanceAtten = FMath::Pow(FMath::Clamp(1.0f - NormDist, 0.0f, 1.0f), FalloffExp);
            IlluminanceLux = (Candelas * 0.25f) * DistanceAtten * NdotL * ColorEnergyScale;
            Out.AlphaExp = FMath::Clamp(FalloffExp * 0.5f, 1.0f, 4.0f);
        }

        // Day/night contrast evaluation: compare local point-light illuminance against live sun+sky ambient lux.
        // Under UE5 auto-exposure, lights whose illuminance is tiny relative to daylight are imperceptible;
        // suppressing them smoothly also avoids any daytime white-BaseColor artifact and saves GPU overdraw.
        const float EffectiveAmbientLux = bUnderDaytimeRoof
            ? FMath::Max(0.15f, WorldAmbientLux * 0.12f)
            : FMath::Max(0.05f, WorldAmbientLux);
        const float ContrastRatio = IlluminanceLux / EffectiveAmbientLux;
        const float DaylightVisibility = FMath::SmoothStep(0.08f, 0.40f, ContrastRatio);

        if (DaylightVisibility <= 0.005f || IlluminanceLux <= KINDA_SMALL_NUMBER)
        {
            Out.DecalColor = FLinearColor(Tint.R, Tint.G, Tint.B, 0.0f);
            Out.Opacity = 0.0f;
            Out.EmissiveIntensity = 0.0f;
            Out.bShouldRender = false;
            return Out;
        }

        // Convert illuminance (lux) to linear HDR reflected radiance (cd/m^2 = nits).
        // 0.55 / PI accounts for average scene diffuse reflectance + specular/indirect bounce perception.
        const float TargetRadianceNits = IlluminanceLux * (0.55f / PI) * DaylightVisibility;

        // M_DynamicLightDecal outputs Emissive = LightColor * Intensity * ClampedOpacity, AND
        // UE5 DBM_Translucent blends Emissive with BF_SourceAlpha (* ClampedOpacity again) -> ClampedOpacity^2!
        // Keep Opacity low so BaseColor=(1,1,1) never washes out dark surfaces, while raising HDR Intensity > 1.0
        // to deliver the exact TargetRadianceNits to SceneColor (safely below FP16 max 65504).
        const float ShaderFalloffAtSurface = FMath::Max(0.08f, FMath::Pow(1.0f - NormDist, Out.AlphaExp));
        Out.MaxOpacity = FMath::Clamp(LightComp->GetMaxLightDecalOpacity(), 0.04f, 0.25f);
        float DesiredOpacity = FMath::Clamp(0.08f * DaylightVisibility, 0.015f, Out.MaxOpacity);
        float EffectiveSurfaceOpacity = FMath::Clamp(ShaderFalloffAtSurface * DesiredOpacity, 0.005f, Out.MaxOpacity);

        // Ensure EmissivePin (Intensity * EffectiveSurfaceOpacity) stays safely below FP16 limit (<= 4096).
        const float RequiredPinEmissive = TargetRadianceNits / EffectiveSurfaceOpacity;
        if (RequiredPinEmissive > 4096.0f)
        {
            const float NeededSurfaceOpacity = FMath::Clamp(TargetRadianceNits / 4096.0f, EffectiveSurfaceOpacity, Out.MaxOpacity);
            DesiredOpacity = FMath::Clamp(NeededSurfaceOpacity / ShaderFalloffAtSurface, DesiredOpacity, Out.MaxOpacity);
            EffectiveSurfaceOpacity = FMath::Clamp(ShaderFalloffAtSurface * DesiredOpacity, 0.005f, Out.MaxOpacity);
        }

        Out.Opacity = DesiredOpacity;
        Out.EmissiveIntensity = FMath::Clamp(
            TargetRadianceNits / (EffectiveSurfaceOpacity * EffectiveSurfaceOpacity),
            0.0f,
            32000.0f);
        Out.DecalColor = FLinearColor(Tint.R, Tint.G, Tint.B, 1.0f);
        Out.bShouldRender = true;
        return Out;
    }

    void ApplyPhysicalParamsToDecal(
        UDecalComponent* DecalComp,
        const UDynamicPointLightComponent* LightComp,
        float WorldAmbientLux)
    {
        if (!IsValid(DecalComp) || !IsValid(LightComp))
        {
            return;
        }

        const FPhysicalLightDecalParams Params = ComputePhysicalLightDecalParams(LightComp, WorldAmbientLux);
        if (!Params.bShouldRender)
        {
            DecalComp->SetHiddenInGame(true);
            DecalComp->SetVisibility(false);
            if (UMaterialInstanceDynamic* DecalMID = Cast<UMaterialInstanceDynamic>(DecalComp->GetDecalMaterial()))
            {
                DecalMID->SetScalarParameterValue(DynamicLightParamNames::Param_Opacity(), 0.0f);
                DecalMID->SetScalarParameterValue(DynamicLightParamNames::Param_Intensity(), 0.0f);
            }
            return;
        }

        const FVector TargetSize(Params.DecalRadius, Params.DecalRadius, Params.DecalRadius);
        if (!DecalComp->DecalSize.Equals(TargetSize, 1.0f))
        {
            DecalComp->DecalSize = TargetSize;
            DecalComp->MarkRenderStateDirty();
        }

        DecalComp->SetWorldLocationAndRotation(LightComp->GetComponentLocation(), Params.DecalRotation);
        DecalComp->SetDecalColor(Params.DecalColor);

        if (UMaterialInstanceDynamic* DecalMID = Cast<UMaterialInstanceDynamic>(DecalComp->GetDecalMaterial()))
        {
            DecalMID->SetVectorParameterValue(DynamicLightParamNames::Param_Color(), Params.DecalColor);
            DecalMID->SetVectorParameterValue(DynamicLightParamNames::Param_LightColor(), Params.DecalColor);
            DecalMID->SetVectorParameterValue(
                DynamicLightParamNames::Param_Emissive(),
                FLinearColor(
                    Params.DecalColor.R * Params.EmissiveIntensity,
                    Params.DecalColor.G * Params.EmissiveIntensity,
                    Params.DecalColor.B * Params.EmissiveIntensity,
                    Params.Opacity));
            DecalMID->SetScalarParameterValue(DynamicLightParamNames::Param_Opacity(), Params.Opacity);
            DecalMID->SetScalarParameterValue(DynamicLightParamNames::Param_MaxOpacity(), Params.MaxOpacity);
            DecalMID->SetScalarParameterValue(DynamicLightParamNames::Param_MinOpacity(), 0.0f);
            DecalMID->SetScalarParameterValue(DynamicLightParamNames::Param_AlphaExp(), Params.AlphaExp);
            DecalMID->SetScalarParameterValue(DynamicLightParamNames::Param_Intensity(), Params.EmissiveIntensity);
            DecalMID->SetScalarParameterValue(DynamicLightParamNames::Param_Radius(), Params.DecalRadius);
            DecalMID->SetScalarParameterValue(DynamicLightParamNames::Param_AttenuationRadius(), Params.AttenuationRadius);
        }

        DecalComp->SetHiddenInGame(false);
        DecalComp->SetVisibility(true);
    }

    UMaterialInterface* ResolveDecalMaterialForLight(
        const UObject* WorldContext,
        UDynamicPointLightComponent* InLight)
    {
        if (IsValid(InLight) && IsValid(InLight->GetLightDecal()))
        {
            return InLight->GetLightDecal();
        }
        if (const UV3DSimulatorAssetRegistry* Registry =
            UV3DSimulatorGameInstance::GetAssetRegistryFromContext(WorldContext))
        {
            return Registry->ResolveStaticDecalLightMaterial();
        }
        return nullptr;
    }
}

void UDynamicLightSubsystem::Initialize(FSubsystemCollectionBase &Collection)
{
    Super::Initialize(Collection);
}

void UDynamicLightSubsystem::Deinitialize()
{
    UnregisterGameUpdate();
    for (FLightOptimizationData& Data : ManagedLights)
    {
        DestroyManagedDecal(Data.DecalComponent.Get());
        Data.DecalComponent.Reset();
        Data.TargetDecalMaterial.Reset();
    }
    ManagedLights.Empty();
    ScratchRankedLights.Empty();
    ScratchDecalCandidates.Empty();
    ScratchPendingTransitions.Empty();
    CachedSunLight.Reset();
    CachedSkyLight.Reset();
    LastAmbientRefreshLux = -1.0f;
    bAmbientRefreshPending = false;
    AmbientRefreshCursor = 0;
    Super::Deinitialize();
}

void UDynamicLightSubsystem::RegisterLight(UDynamicPointLightComponent *InLight)
{
    if (!IsValid(InLight))
    {
        return;
    }

    CompactManagedLights();

    UMaterialInterface* ResolvedMaterial = ResolveDecalMaterialForLight(this, InLight);
    const float CullingDist = FMath::Max(0.0f, InLight->GetCullingDistance());
    const float DecalDist = FMath::Max(0.0f, InLight->GetDecalTransitionDistance());
    const bool bInfiniteDecalRange = (DecalDist <= KINDA_SMALL_NUMBER);
    const bool bCanUseDecalFallback = InLight->IsLightDecalFallbackEnabled()
        && IsValid(ResolvedMaterial)
        && (bInfiniteDecalRange || DecalDist > CullingDist);
    const float EffectiveDecalDistSq = bCanUseDecalFallback
        ? (bInfiniteDecalRange ? 0.0f : FMath::Square(DecalDist))
        : -1.0f;

    // Refresh existing entry if re-registered after SetLightDecal / distance updates.
    for (FLightOptimizationData& Existing : ManagedLights)
    {
        if (Existing.LightComponent.Get() == InLight)
        {
            Existing.Position = InLight->GetComponentLocation();
            Existing.CullingDistanceSq = FMath::Square(CullingDist);
            Existing.DecalTransitionDistanceSq = EffectiveDecalDistSq;
            Existing.TargetDecalMaterial = bCanUseDecalFallback ? ResolvedMaterial : nullptr;
            if (!bCanUseDecalFallback)
            {
                DestroyManagedDecal(Existing.DecalComponent.Get());
                Existing.DecalComponent.Reset();
                Existing.bCurrentDecalVisibility = false;
                Existing.bTargetDecalVisibility = false;
            }
            else if (UDecalComponent* DecalComp = Existing.DecalComponent.Get(); IsValid(DecalComp))
            {
                ApplyPhysicalParamsToDecal(DecalComp, InLight, CurrentAmbientLux);
            }
            return;
        }
    }

    const FDynamicLightQualityBudget Budget = ResolveLightQualityBudget(GetWorld());

    FLightOptimizationData NewData;
    NewData.Position = InLight->GetComponentLocation();
    NewData.CullingDistanceSq = FMath::Square(CullingDist);
    NewData.DecalTransitionDistanceSq = EffectiveDecalDistSq;
    NewData.LightComponent = InLight;
    NewData.TargetDecalMaterial = bCanUseDecalFallback ? ResolvedMaterial : nullptr;
    NewData.bAuthoredCastShadows = InLight->CastShadows != 0;

    // Start newly streamed lights disabled when already at/above the active light cap so
    // streaming a dense chunk of streetlights never causes a 1-frame GPU lighting/VSM spike.
    if (ManagedLights.Num() >= Budget.MaxActiveLights)
    {
        if (InLight->IsVisible())
        {
            InLight->SetVisibility(false);
        }
        if (InLight->CastShadows != 0)
        {
            InLight->SetCastShadows(false);
        }
        NewData.bCurrentLightVisibility = false;
        NewData.bCurrentCastShadows = false;
    }
    else
    {
        NewData.bCurrentLightVisibility = InLight->IsVisible();
        NewData.bCurrentCastShadows = InLight->CastShadows != 0;
    }

    ManagedLights.Add(NewData);
    RegisterGameUpdate();
}

void UDynamicLightSubsystem::UnregisterLight(UDynamicPointLightComponent *InLight)
{
    for (int32 i = ManagedLights.Num() - 1; i >= 0; --i)
    {
        if (ManagedLights[i].LightComponent.Get() == InLight)
        {
            DestroyManagedDecal(ManagedLights[i].DecalComponent.Get());
            ManagedLights[i].DecalComponent.Reset();
            ManagedLights[i].TargetDecalMaterial.Reset();
            ManagedLights.RemoveAtSwap(i, 1, EAllowShrinking::No);
            break;
        }
    }

    CompactManagedLights();
}

void UDynamicLightSubsystem::RegisterGameUpdate()
{
    check(IsInGameThread());
    if (GameUpdateHandle != INDEX_NONE)
    {
        return;
    }

    if (UGameUpdateSubSystem* GameUpdate = UGameUpdateSubSystem::Get(this))
    {
        TWeakObjectPtr<UDynamicLightSubsystem> WeakThis(this);
        GameUpdateHandle = GameUpdate->RegisterUpdate(
            this,
            [WeakThis](const float DeltaSeconds)
            {
                if (UDynamicLightSubsystem* StrongThis = WeakThis.Get())
                {
                    StrongThis->UpdateLightsFromGameUpdate(DeltaSeconds);
                }
            },
            40);
    }
}

void UDynamicLightSubsystem::UnregisterGameUpdate()
{
    check(IsInGameThread());
    if (GameUpdateHandle == INDEX_NONE)
    {
        return;
    }

    if (UGameUpdateSubSystem* GameUpdate = UGameUpdateSubSystem::Get(this))
    {
        GameUpdate->UnregisterUpdate(GameUpdateHandle);
    }
    GameUpdateHandle = INDEX_NONE;
}

void UDynamicLightSubsystem::CompactManagedLights()
{
    check(IsInGameThread());
    int32 RemovedCount = 0;
    for (int32 Index = ManagedLights.Num() - 1; Index >= 0; --Index)
    {
        if (ManagedLights[Index].LightComponent.IsValid())
        {
            continue;
        }

        DestroyManagedDecal(ManagedLights[Index].DecalComponent.Get());
        ManagedLights[Index].DecalComponent.Reset();
        ManagedLights[Index].TargetDecalMaterial.Reset();
        ManagedLights.RemoveAtSwap(Index, 1, EAllowShrinking::No);
        ++RemovedCount;
    }

    if (ManagedLights.Num() == 0)
    {
        ManagedLights.Empty();
        UnregisterGameUpdate();
    }
    else if (RemovedCount > 0 && ManagedLights.Max() > FMath::Max(32, ManagedLights.Num() * 2))
    {
        ManagedLights.Shrink();
    }
}

void UDynamicLightSubsystem::RefreshWorldAmbientLux(UWorld* World, float DeltaTime)
{
    if (!IsValid(World)) return;

    AmbientLookupCooldown -= DeltaTime;
    if ((!CachedSunLight.IsValid() || !CachedSkyLight.IsValid()) && AmbientLookupCooldown <= 0.0f)
    {
        AmbientLookupCooldown = 5.0f;
        for (TActorIterator<AActor> It(World); It; ++It)
        {
            AActor* Actor = *It;
            if (!IsValid(Actor)) continue;
            if (!CachedSunLight.IsValid())
            {
                TInlineComponentArray<UDirectionalLightComponent*> DirLights(Actor);
                for (UDirectionalLightComponent* Dir : DirLights)
                {
                    if (IsValid(Dir) && Dir->IsUsedAsAtmosphereSunLight() && Dir->AtmosphereSunLightIndex == 0)
                    {
                        CachedSunLight = Dir;
                        break;
                    }
                }
            }
            if (!CachedSkyLight.IsValid())
            {
                if (USkyLightComponent* Sky = Actor->FindComponentByClass<USkyLightComponent>(); IsValid(Sky))
                {
                    CachedSkyLight = Sky;
                }
            }
            if (CachedSunLight.IsValid() && CachedSkyLight.IsValid())
            {
                break;
            }
        }
    }

    float AmbientLux = 0.05f; // Nighttime starlight/moonlight baseline
    if (const UDirectionalLightComponent* Sun = CachedSunLight.Get(); IsValid(Sun) && Sun->IsVisible())
    {
        const float SunElevationSin = FMath::Max(0.0f, static_cast<float>(-Sun->GetForwardVector().Z));
        AmbientLux += FMath::Max(0.0f, Sun->Intensity) * FMath::Lerp(0.15f, 1.0f, SunElevationSin);
    }
    if (const USkyLightComponent* Sky = CachedSkyLight.Get(); IsValid(Sky) && Sky->IsVisible())
    {
        AmbientLux += FMath::Max(0.0f, Sky->Intensity) * 6.0f;
    }

    CurrentAmbientLux = FMath::Clamp(AmbientLux, 0.05f, 150000.0f);
    if (LastAmbientRefreshLux < 0.0f)
    {
        LastAmbientRefreshLux = CurrentAmbientLux;
    }
    else
    {
        const float RelDelta = FMath::Abs(CurrentAmbientLux - LastAmbientRefreshLux)
            / FMath::Max(LastAmbientRefreshLux, 0.15f);
        if (RelDelta > 0.12f)
        {
            LastAmbientRefreshLux = CurrentAmbientLux;
            bAmbientRefreshPending = true;
            AmbientRefreshCursor = 0;
        }
    }
}

void UDynamicLightSubsystem::UpdateLightsFromGameUpdate(float DeltaTime)
{
    if (!FMath::IsFinite(DeltaTime) || DeltaTime < 0.f) return;
    // Visibility decisions do not need the physics/input update rate.
    CullingAccumulator += DeltaTime;
#if PLATFORM_ANDROID || PLATFORM_IOS
    constexpr float Interval = .2f;
#else
    constexpr float Interval = .1f;
#endif
    if (CullingAccumulator < Interval) return;
    CullingAccumulator = FMath::Fmod(CullingAccumulator, Interval);
    CompactManagedLights();
    const int32 LightCount = ManagedLights.Num();
    if (LightCount == 0)
    {
        return;
    }

    UWorld* World = GetWorld();
    if (!IsValid(World)) return;
    RefreshWorldAmbientLux(World, Interval);
    APlayerController *PC = UGameplayStatics::GetPlayerController(World, 0);
    if (!IsValid(PC))
    {
        return;
    }

    FVector CameraLocation;
    FRotator CameraRotation;
    PC->GetPlayerViewPoint(CameraLocation, CameraRotation);
    if (CameraLocation.ContainsNaN()) return;

    float HorizontalFovDeg = 90.0f;
    float AspectRatio = 16.0f / 9.0f;
    if (const APlayerCameraManager* CamMgr = PC->PlayerCameraManager; IsValid(CamMgr))
    {
        if (FMath::IsFinite(CamMgr->GetFOVAngle()) && CamMgr->GetFOVAngle() > 10.0f)
        {
            HorizontalFovDeg = CamMgr->GetFOVAngle();
        }
        if (FMath::IsFinite(CamMgr->DefaultAspectRatio) && CamMgr->DefaultAspectRatio > 0.2f)
        {
            AspectRatio = CamMgr->DefaultAspectRatio;
        }
    }
    // Detect rapid camera rotation so we avoid VSM/Lumen/decal churn while panning.
    float CameraYawPitchDeltaDeg = 0.0f;
    if (bHasLastCameraRotation)
    {
        const FRotator DeltaRot = (CameraRotation - LastCameraRotation).GetNormalized();
        CameraYawPitchDeltaDeg = FMath::Sqrt(
            static_cast<float>(DeltaRot.Yaw * DeltaRot.Yaw + DeltaRot.Pitch * DeltaRot.Pitch));
    }
    LastCameraRotation = CameraRotation;
    bHasLastCameraRotation = true;
    const bool bFastCameraRotation = (CameraYawPitchDeltaDeg > 8.0f);

    // Widen frustum by +32 deg so panning does not thrash lights near screen borders.
    const float PaddedFovDeg = FMath::Clamp(HorizontalFovDeg + 32.0f, 60.0f, 155.0f);
    const FLightViewFrustum ViewFrustum = FLightViewFrustum::Build(CameraLocation, CameraRotation, PaddedFovDeg, AspectRatio);
    FDynamicLightQualityBudget Budget = ResolveLightQualityBudget(GetWorld());
    if (bFastCameraRotation)
    {
        Budget.MaxTransitionsPerTick = FMath::Min(Budget.MaxTransitionsPerTick, 2);
        Budget.MaxDecalCreationsPerTick = FMath::Min(Budget.MaxDecalCreationsPerTick, 1);
    }

    // Pass 1A (GameThread): Snapshot live component positions & attenuation radii (UObject access stays strictly on GT).
    for (int32 Index = 0; Index < LightCount; ++Index)
    {
        FLightOptimizationData& Data = ManagedLights[Index];
        if (UDynamicPointLightComponent* LightComp = Data.LightComponent.Get(); IsValid(LightComp))
        {
            Data.Position = LightComp->GetComponentLocation();
            Data.AttenuationRadius = FMath::Max(1.0f, LightComp->AttenuationRadius);
        }
    }

    // Pass 1B (Parallel): Compute distances, hysteresis, and camera-frustum visibility on detached native data.
    TArray<uint8, TInlineAllocator<256>> EligibleLightFlags;
    EligibleLightFlags.SetNumZeroed(LightCount);
    const float DistScaleSq = Budget.DistanceScaleSq;
    ParallelFor(LightCount, [&](const int32 Index)
    {
        FLightOptimizationData& Data = ManagedLights[Index];
        const float DistSq = static_cast<float>(FVector::DistSquared(CameraLocation, Data.Position));
        Data.LastDistanceSq = DistSq;
        Data.bTargetLightVisibility = false;
        Data.bTargetCastShadows = false;
        Data.bTargetDecalVisibility = false;

        const float EffectiveCullSq = Data.CullingDistanceSq * DistScaleSq;
        const float HysteresisThresholdSq = Data.bCurrentLightVisibility ? EffectiveCullSq : (EffectiveCullSq * 0.81f);
        if (DistSq < HysteresisThresholdSq)
        {
            // Keep nearby lights within a 360-degree inner radius stably active across camera rotations;
            // UE5 GPU light culling handles offscreen point lights without CPU/VSM/Lumen invalidation hitches.
            const float InnerNoFrustumCullSq = FMath::Min(EffectiveCullSq * 0.45f, 4500.0f * 4500.0f);
            const float SphereRadius = Data.AttenuationRadius * (Data.bCurrentLightVisibility ? 1.35f : 1.15f);
            if (DistSq <= InnerNoFrustumCullSq || ViewFrustum.IntersectsSphere(Data.Position, SphereRadius))
            {
                EligibleLightFlags[Index] = 1;
            }
        }
    }, LightCount < 128 ? EParallelForFlags::ForceSingleThread : EParallelForFlags::None);

    ScratchRankedLights.Reset();
    for (int32 Index = 0; Index < LightCount; ++Index)
    {
        if (!EligibleLightFlags[Index]) continue;
        const FLightOptimizationData& Data = ManagedLights[Index];
        if (!Data.LightComponent.IsValid()) continue;
        // Small distance bonus for already-active lights prevents rank thrashing between equal-distance pairs.
        const float SortKey = Data.bCurrentLightVisibility ? (Data.LastDistanceSq * 0.90f) : Data.LastDistanceSq;
        ScratchRankedLights.Emplace(SortKey, Index);
    }

    // Pass 2: Pick only the closest MaxActiveLights for real point lights,
    // and only the closest MaxShadowLights among them for shadow casting (O(N) partial selection when over budget).
    auto PairLess = [](const TPair<float, int32>& A, const TPair<float, int32>& B) { return A.Key < B.Key; };
    if (ScratchRankedLights.Num() > Budget.MaxActiveLights && Budget.MaxActiveLights > 0)
    {
        TPair<float, int32>* BeginPtr = ScratchRankedLights.GetData();
        std::nth_element(BeginPtr, BeginPtr + Budget.MaxActiveLights, BeginPtr + ScratchRankedLights.Num(), PairLess);
        std::sort(BeginPtr, BeginPtr + Budget.MaxActiveLights, PairLess);
    }
    else if (ScratchRankedLights.Num() > 1)
    {
        ScratchRankedLights.Sort(PairLess);
    }

    const int32 ActiveBudget = FMath::Min(ScratchRankedLights.Num(), Budget.MaxActiveLights);
    int32 AssignedShadows = 0;
    for (int32 Rank = 0; Rank < ActiveBudget; ++Rank)
    {
        FLightOptimizationData& Data = ManagedLights[ScratchRankedLights[Rank].Value];
        Data.bTargetLightVisibility = true;
        if (Data.bAuthoredCastShadows && AssignedShadows < Budget.MaxShadowLights)
        {
            Data.bTargetCastShadows = true;
            ++AssignedShadows;
        }
    }

    // Pass 3A: Rank all eligible far-LOD decal candidates by distance from camera so decals
    // follow the player evenly across the entire world instead of biasing toward early-streamed chunks.
    ScratchDecalCandidates.Reset();
    for (int32 Index = 0; Index < ManagedLights.Num(); ++Index)
    {
        FLightOptimizationData& Data = ManagedLights[Index];
        if (!Data.LightComponent.IsValid() || Data.bTargetLightVisibility)
        {
            continue;
        }

        // Every light within visibility range that did not receive a real-light slot gets a
        // calibrated decal fallback so no visible lights go dark.
        const float EffectiveCullSq = Data.CullingDistanceSq * Budget.DistanceScaleSq;
        const float MaxVisibleDecalDistSq = (Data.DecalTransitionDistanceSq > 0.0f)
            ? FMath::Max(Data.DecalTransitionDistanceSq, EffectiveCullSq * 4.0f)
            : FMath::Max(EffectiveCullSq * 16.0f, 150000.0f * 150000.0f);
        const bool bWithinDecalRange = Data.LastDistanceSq < MaxVisibleDecalDistSq;
        if (Data.TargetDecalMaterial.IsValid()
            && Data.DecalTransitionDistanceSq >= 0.0f
            && bWithinDecalRange)
        {
            const float SortKey = Data.bCurrentDecalVisibility ? (Data.LastDistanceSq * 0.90f) : Data.LastDistanceSq;
            ScratchDecalCandidates.Emplace(SortKey, Index);
        }
    }

    if (ScratchDecalCandidates.Num() > Budget.MaxActiveDecals && Budget.MaxActiveDecals > 0)
    {
        TPair<float, int32>* BeginPtr = ScratchDecalCandidates.GetData();
        std::nth_element(BeginPtr, BeginPtr + Budget.MaxActiveDecals, BeginPtr + ScratchDecalCandidates.Num(), PairLess);
    }
    else if (ScratchDecalCandidates.Num() > 1)
    {
        ScratchDecalCandidates.Sort(PairLess);
    }

    const int32 DecalBudget = FMath::Min(ScratchDecalCandidates.Num(), Budget.MaxActiveDecals);
    for (int32 Rank = 0; Rank < DecalBudget; ++Rank)
    {
        ManagedLights[ScratchDecalCandidates[Rank].Value].bTargetDecalVisibility = true;
    }

    // Pass 3B: Collect pending state transitions sorted nearest-first so we throttle strictly per tick.
    ScratchPendingTransitions.Reset();
    for (int32 Index = 0; Index < ManagedLights.Num(); ++Index)
    {
        FLightOptimizationData& Data = ManagedLights[Index];
        UDynamicPointLightComponent* LightComp = Data.LightComponent.Get();
        if (!IsValid(LightComp))
        {
            continue;
        }

        const bool bNeedsTransition = (Data.bTargetLightVisibility != Data.bCurrentLightVisibility)
            || (Data.bTargetDecalVisibility != Data.bCurrentDecalVisibility)
            || (Data.bTargetLightVisibility && Data.bTargetCastShadows != Data.bCurrentCastShadows);

        if (bNeedsTransition)
        {
            ScratchPendingTransitions.Emplace(Data.LastDistanceSq, Index);
        }
        else if (Data.bCurrentDecalVisibility)
        {
            // Keep already-visible decal synced with moving dynamic lights and updated range/opacity.
            if (UDecalComponent* DecalComp = Data.DecalComponent.Get(); IsValid(DecalComp))
            {
                const double MoveDistSq = FVector::DistSquared(DecalComp->GetComponentLocation(), Data.Position);
                if (MoveDistSq > 25.0 * 25.0)
                {
                    ApplyPhysicalParamsToDecal(DecalComp, LightComp, CurrentAmbientLux);
                }
                else if (MoveDistSq > 1.0)
                {
                    DecalComp->SetWorldLocation(Data.Position);
                }
            }
        }
    }

    const int32 TransitionSelectCount = FMath::Min(ScratchPendingTransitions.Num(), Budget.MaxTransitionsPerTick * 2);
    if (ScratchPendingTransitions.Num() > TransitionSelectCount && TransitionSelectCount > 0)
    {
        TPair<float, int32>* BeginPtr = ScratchPendingTransitions.GetData();
        std::nth_element(BeginPtr, BeginPtr + TransitionSelectCount, BeginPtr + ScratchPendingTransitions.Num(), PairLess);
        std::sort(BeginPtr, BeginPtr + TransitionSelectCount, PairLess);
    }
    else if (ScratchPendingTransitions.Num() > 1)
    {
        ScratchPendingTransitions.Sort(PairLess);
    }

    // Pass 4: Execute at most MaxTransitionsPerTick light/decal switches per update
    // to eliminate render-state / VSM invalidation hitches.
    int32 TransitionsApplied = 0;
    int32 DecalCreationsApplied = 0;
    for (const TPair<float, int32>& Entry : ScratchPendingTransitions)
    {
        if (TransitionsApplied >= Budget.MaxTransitionsPerTick)
        {
            break;
        }

        FLightOptimizationData& Data = ManagedLights[Entry.Value];
        UDynamicPointLightComponent* LightComp = Data.LightComponent.Get();
        if (!IsValid(LightComp))
        {
            continue;
        }

        // Handle decal creation cap before switching a light off -> decal on.
        if (Data.bTargetDecalVisibility && !Data.bCurrentDecalVisibility)
        {
            UDecalComponent* DecalComp = Data.DecalComponent.Get();
            if (!IsValid(DecalComp) && Data.TargetDecalMaterial.IsValid())
            {
                if (DecalCreationsApplied >= Budget.MaxDecalCreationsPerTick)
                {
                    continue; // Defer creation to next tick.
                }
                DecalComp = CreateDecalComponent(LightComp, Data.TargetDecalMaterial.Get());
                Data.DecalComponent = DecalComp;
                ++DecalCreationsApplied;
            }
            Data.bCurrentDecalVisibility = true;
            if (IsValid(DecalComp))
            {
                ApplyPhysicalParamsToDecal(DecalComp, LightComp, CurrentAmbientLux);
            }
        }
        else if (!Data.bTargetDecalVisibility && Data.bCurrentDecalVisibility)
        {
            Data.bCurrentDecalVisibility = false;
            if (UDecalComponent* DecalComp = Data.DecalComponent.Get(); IsValid(DecalComp))
            {
                const float EffectiveCullSq = Data.CullingDistanceSq * Budget.DistanceScaleSq;
                const float FarDestroyDistSq = FMath::Max(EffectiveCullSq * 25.0f, 200000.0f * 200000.0f);
                if (Data.LastDistanceSq > FarDestroyDistSq)
                {
                    DestroyManagedDecal(DecalComp);
                    Data.DecalComponent.Reset();
                }
                else
                {
                    // Pool the decal by toggling visibility instead of destroying/recreating UObjects & MIDs on camera pan.
                    DecalComp->SetVisibility(false);
                }
            }
        }

        // Apply shadow casting change before or alongside light visibility.
        const bool bDesiredShadow = Data.bTargetLightVisibility && Data.bTargetCastShadows;
        if (bDesiredShadow != Data.bCurrentCastShadows)
        {
            Data.bCurrentCastShadows = bDesiredShadow;
            LightComp->SetCastShadows(bDesiredShadow);
        }

        if (Data.bTargetLightVisibility != Data.bCurrentLightVisibility)
        {
            Data.bCurrentLightVisibility = Data.bTargetLightVisibility;
            LightComp->SetVisibility(Data.bCurrentLightVisibility);
        }

        ++TransitionsApplied;
    }

    // Pass 5: When sun/sky ambient lux shifts (dawn/dusk/time-of-day change), smoothly refresh
    // active decals in small per-tick batches so daytime suppression & HDR brightness stay in sync.
    if (bAmbientRefreshPending && !bFastCameraRotation)
    {
        constexpr int32 MaxAmbientRefreshesPerTick = 32;
        int32 Refreshed = 0;
        const int32 TotalCount = ManagedLights.Num();
        while (AmbientRefreshCursor < TotalCount && Refreshed < MaxAmbientRefreshesPerTick)
        {
            FLightOptimizationData& Data = ManagedLights[AmbientRefreshCursor++];
            if (Data.bCurrentDecalVisibility)
            {
                if (UDecalComponent* DecalComp = Data.DecalComponent.Get(); IsValid(DecalComp))
                {
                    if (UDynamicPointLightComponent* LightComp = Data.LightComponent.Get(); IsValid(LightComp))
                    {
                        ApplyPhysicalParamsToDecal(DecalComp, LightComp, CurrentAmbientLux);
                        ++Refreshed;
                    }
                }
            }
        }
        if (AmbientRefreshCursor >= TotalCount)
        {
            bAmbientRefreshPending = false;
            AmbientRefreshCursor = 0;
        }
    }
}

UDecalComponent *UDynamicLightSubsystem::CreateDecalComponent(UDynamicPointLightComponent *LightComp, UMaterialInterface *Material)
{
    if (!IsValid(LightComp) || !IsValid(Material))
    {
        return nullptr;
    }

    AActor *Owner = LightComp->GetOwner();
    USceneComponent* RootComponent = IsValid(Owner) ? Owner->GetRootComponent() : nullptr;
    if (!IsValid(Owner) || !IsValid(RootComponent))
    {
        return nullptr;
    }

    UDecalComponent *NewDecal = NewObject<UDecalComponent>(Owner);
    if (!IsValid(NewDecal))
    {
        return nullptr;
    }

    Owner->AddInstanceComponent(NewDecal);
    NewDecal->SetMobility(EComponentMobility::Movable);
    NewDecal->SetupAttachment(RootComponent);
    // Keep absolute world transform/scale so parent actor scale never shrinks or distorts DecalSize.
    NewDecal->SetAbsolute(true, true, true);
    NewDecal->SetHiddenInGame(false);
    NewDecal->SetVisibility(true);
    NewDecal->SetWorldLocationAndRotation(LightComp->GetComponentLocation(), FRotator(-90.0f, 0.0f, 0.0f));

    // Draw after ground weather/caustics decals (SortOrder -10..2) so emissive light never fights WeatherSurfaceDecal.
    NewDecal->SortOrder = 5;
    NewDecal->FadeScreenSize = 0.0f;
    NewDecal->SetFadeOut(0.0f, 0.0f, false);
    NewDecal->bDestroyOwnerAfterFade = false;

    if (UMaterialInstanceDynamic* DecalMID = UMaterialInstanceDynamic::Create(Material, NewDecal))
    {
        NewDecal->SetDecalMaterial(DecalMID);
    }
    else
    {
        NewDecal->SetDecalMaterial(Material);
    }

    ApplyPhysicalParamsToDecal(NewDecal, LightComp, CurrentAmbientLux);
    NewDecal->RegisterComponent();
    return NewDecal;
}
