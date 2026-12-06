// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#pragma once

#include "Components/PrimitiveComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Format/v3d.h"
#include "System/V3DRuntimePolicy.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"

namespace V3DMeshRendering
{
    inline void ApplyDynamicFadeDistance(UPrimitiveComponent* Component, const float FadeDistanceValue)
    {
        if (!IsValid(Component) || !FMath::IsFinite(FadeDistanceValue)) return;
        static const FName FadeDistance(TEXT("FadeDistance"));
        for (int32 Slot = 0; Slot < Component->GetNumMaterials(); ++Slot)
        {
            UMaterialInterface* Material = Component->GetMaterial(Slot);
            if (!IsValid(Material)) continue;
            // Shared facade materials can be used by actors with different fade policies.
            UMaterialInstanceDynamic* Instance = Cast<UMaterialInstanceDynamic>(Material);
            if (!IsValid(Instance) || Instance->GetOuter() != Component)
                Instance = Component->CreateDynamicMaterialInstance(Slot, Material);
            if (IsValid(Instance))
                Instance->SetScalarParameterValue(FadeDistance, FadeDistanceValue);
        }
    }

    inline void ApplyDynamicFade(UPrimitiveComponent* Component)
    {
        ApplyDynamicFadeDistance(Component, v3d_runtime::material_fade_distance(true));
    }

    inline bool IsTranslucentMaterialBlendMode(const EBlendMode Mode)
    {
        return Mode == BLEND_Translucent
            || Mode == BLEND_Additive
            || Mode == BLEND_Modulate
            || Mode == BLEND_AlphaComposite
            || Mode == BLEND_AlphaHoldout
            || Mode == BLEND_TranslucentColoredTransmittance;
    }

    inline bool IsPurelyTranslucent(const UPrimitiveComponent* Component)
    {
        if (!IsValid(Component)) return false;
        const int32 NumMats = Component->GetNumMaterials();
        if (NumMats <= 0) return false;
        bool bHasAnyValidMaterial = false;
        for (int32 Slot = 0; Slot < NumMats; ++Slot)
        {
            const UMaterialInterface* Mat = Component->GetMaterial(Slot);
            if (!IsValid(Mat)) continue;
            bHasAnyValidMaterial = true;
            if (IsTranslucentMaterialBlendMode(Mat->GetBlendMode())) continue;
            const UMaterial* Base = Mat->GetMaterial();
            if (!IsValid(Base) || !IsTranslucentMaterialBlendMode(Base->GetBlendMode()))
            {
                return false;
            }
        }
        return bHasAnyValidMaterial;
    }

    // Streamed static geometry is created after lighting was built and uses movable ISMs.
    // Opaque/masked meshes retain full raster shadows, CustomDepth, and RT visibility.
    // Purely translucent meshes (e.g. M_Glass windows/panels) disable shadow casting, RT TLAS
    // inclusion, CustomDepth, and distance-field/indirect lighting to eliminate severe GPU/RT
    // bottlenecks in glass-heavy areas.
    inline void ConfigureWorldMesh(UPrimitiveComponent* Component)
    {
        if (!IsValid(Component)) return;
        if (IsPurelyTranslucent(Component))
        {
            Component->SetRenderCustomDepth(false);
            Component->SetCastShadow(false);
            Component->SetVisibleInRayTracing(false);
            Component->SetReceivesDecals(false);
            Component->bUseAsOccluder = false;
            Component->bAffectDistanceFieldLighting = false;
            Component->bAffectDynamicIndirectLighting = false;
            if (Component->bCastDynamicShadow || Component->bCastStaticShadow)
            {
                Component->bCastDynamicShadow = false;
                Component->bCastStaticShadow = false;
            }
            Component->MarkRenderStateDirty();
            return;
        }

        bool bRequiresWPO = false;
        bool bIsFoliage = false;
        const int32 NumMats = Component->GetNumMaterials();
        for (int32 Slot = 0; Slot < NumMats; ++Slot)
        {
            const UMaterialInterface* Mat = Component->GetMaterial(Slot);
            if (!IsValid(Mat)) continue;
            const UMaterial* BaseMat = Mat->GetMaterial();
            const FString MatName = Mat->GetName();
            const FString BaseName = IsValid(BaseMat) ? BaseMat->GetName() : FString();
            if (MatName.Contains(TEXT("Foliage"), ESearchCase::IgnoreCase)
                || BaseName.Contains(TEXT("Foliage"), ESearchCase::IgnoreCase))
            {
                bIsFoliage = true;
                bRequiresWPO = true;
            }
            if (MatName.Contains(TEXT("Impostor"), ESearchCase::IgnoreCase)
                || BaseName.Contains(TEXT("Impostor"), ESearchCase::IgnoreCase))
            {
                bRequiresWPO = true;
            }
        }

        // Foliage must not rasterize as an occluder (masked/thin geometry),
        // while remaining occluded by buildings/terrain via GPU HZB occlusion culling.
        Component->bUseAsOccluder = !bIsFoliage;
        if (UStaticMeshComponent* SMC = Cast<UStaticMeshComponent>(Component))
        {
            SMC->bEvaluateWorldPositionOffset = bRequiresWPO;
        }
        Component->SetRenderCustomDepth(true);
        Component->SetCastShadow(true);
        Component->SetVisibleInRayTracing(true);
        if (!Component->bCastDynamicShadow || !Component->bCastStaticShadow)
        {
            Component->bCastDynamicShadow = true;
            Component->bCastStaticShadow = true;
            Component->MarkRenderStateDirty();
        }
    }
}
