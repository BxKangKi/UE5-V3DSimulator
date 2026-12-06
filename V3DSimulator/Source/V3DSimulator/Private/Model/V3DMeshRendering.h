// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#pragma once

#include "Components/DecalComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "GameFramework/Actor.h"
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


    inline bool IsDecalMaterial(const UMaterialInterface* Mat)
    {
        if (!IsValid(Mat)) return false;
        const UMaterial* Base = Mat->GetMaterial();
        return IsValid(Base) && Base->MaterialDomain == MD_DeferredDecal;
    }

    inline UMaterialInterface* FindDecalMaterial(const UStaticMesh* Mesh)
    {
        if (!IsValid(Mesh)) return nullptr;
        const TArray<FStaticMaterial>& Mats = Mesh->GetStaticMaterials();
        for (const FStaticMaterial& Slot : Mats)
        {
            if (IsDecalMaterial(Slot.MaterialInterface))
            {
                return Slot.MaterialInterface;
            }
        }
        return nullptr;
    }

    inline bool HasAnyDecalMaterial(const UPrimitiveComponent* Component)
    {
        if (!IsValid(Component)) return false;
        for (int32 Slot = 0; Slot < Component->GetNumMaterials(); ++Slot)
        {
            if (IsDecalMaterial(Component->GetMaterial(Slot)))
            {
                return true;
            }
        }
        return false;
    }

    // Computes a UDecalComponent world transform and DecalSize matching the mesh's oriented bounding box.
    // Aligns UE's local -X decal projection axis with the mesh's thinnest axis (Z for floor/ceiling quads,
    // Y for side walls, X for X-facing walls) and folds instance scale into DecalSize so component scale stays 1.
    inline void ComputeDecalPlacement(
        const UStaticMesh* Mesh,
        const FTransform& InstanceWorldTransform,
        FTransform& OutDecalWorldTransform,
        FVector& OutDecalSize)
    {
        FBox LocalBox(ForceInit);
        if (IsValid(Mesh))
        {
            LocalBox = Mesh->GetBoundingBox();
            if (!LocalBox.IsValid)
            {
                LocalBox = Mesh->GetBounds().GetBox();
            }
        }
        const FVector LocalCenter = LocalBox.IsValid ? LocalBox.GetCenter() : FVector::ZeroVector;
        const FVector LocalExtent = LocalBox.IsValid ? LocalBox.GetExtent() : FVector(50.0, 50.0, 50.0);
        const FVector AbsScale = InstanceWorldTransform.GetScale3D().GetAbs();
        const FVector WorldExtent = LocalExtent * AbsScale;

        FQuat ProjectionRot = FQuat::Identity;
        if (WorldExtent.Z <= WorldExtent.X && WorldExtent.Z <= WorldExtent.Y)
        {
            // Floor / ceiling decal: local +X -> -Z (depth), local +Y -> +Y, local +Z -> +X.
            ProjectionRot = FQuat(FRotator(-90.0f, 0.0f, 0.0f));
            OutDecalSize = FVector(
                FMath::Max(WorldExtent.Z, 10.0),
                FMath::Max(WorldExtent.Y, 1.0),
                FMath::Max(WorldExtent.X, 1.0));
        }
        else if (WorldExtent.Y <= WorldExtent.X && WorldExtent.Y <= WorldExtent.Z)
        {
            // Side-wall decal: local +X -> +Y (depth), local +Y -> -X, local +Z -> +Z.
            ProjectionRot = FQuat(FRotator(0.0f, 90.0f, 0.0f));
            OutDecalSize = FVector(
                FMath::Max(WorldExtent.Y, 10.0),
                FMath::Max(WorldExtent.X, 1.0),
                FMath::Max(WorldExtent.Z, 1.0));
        }
        else
        {
            // X-facing wall decal: local +X already aligns with projection depth.
            OutDecalSize = FVector(
                FMath::Max(WorldExtent.X, 10.0),
                FMath::Max(WorldExtent.Y, 1.0),
                FMath::Max(WorldExtent.Z, 1.0));
        }

        const FVector WorldCenter = InstanceWorldTransform.TransformPosition(LocalCenter);
        const FQuat WorldRot = (InstanceWorldTransform.GetRotation() * ProjectionRot).GetNormalized();
        OutDecalWorldTransform = FTransform(WorldRot, WorldCenter, FVector::OneVector);
    }

    inline void UpdateManagedDecalTransform(
        UDecalComponent* Decal,
        const UStaticMesh* SourceMesh,
        const FTransform& InstanceWorldTransform)
    {
        if (!IsValid(Decal) || InstanceWorldTransform.ContainsNaN()) return;
        FTransform DecalWorldTransform;
        FVector DecalSize;
        ComputeDecalPlacement(SourceMesh, InstanceWorldTransform, DecalWorldTransform, DecalSize);
        if (!Decal->DecalSize.Equals(DecalSize, 0.5))
        {
            Decal->DecalSize = DecalSize;
            Decal->MarkRenderStateDirty();
        }
        Decal->SetWorldTransform(DecalWorldTransform, false, nullptr, ETeleportType::TeleportPhysics);
    }

    inline UDecalComponent* SpawnManagedDecal(
        AActor* Owner,
        USceneComponent* AttachParent,
        UMaterialInterface* DecalMaterial,
        const UStaticMesh* SourceMesh,
        const FTransform& InstanceWorldTransform,
        const FName NameHint)
    {
        if (!IsValid(Owner) || !IsValid(AttachParent) || !IsValid(DecalMaterial) || InstanceWorldTransform.ContainsNaN())
        {
            return nullptr;
        }
        UDecalComponent* Decal = NewObject<UDecalComponent>(
            Owner,
            MakeUniqueObjectName(Owner, UDecalComponent::StaticClass(), NameHint),
            RF_Transient);
        if (!IsValid(Decal)) return nullptr;
        Owner->AddInstanceComponent(Decal);
        Decal->SetupAttachment(AttachParent);
        // Keep absolute world transform/scale so parent actor scale never distorts DecalSize.
        Decal->SetAbsolute(true, true, true);
        Decal->SetDecalMaterial(DecalMaterial);
        Decal->FadeScreenSize = 0.002f;
        UpdateManagedDecalTransform(Decal, SourceMesh, InstanceWorldTransform);
        Decal->RegisterComponent();
        return Decal;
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
        if (HasAnyDecalMaterial(Component))
        {
            // Deferred decal meshes are rendered via spawned UDecalComponents sized to mesh bounds;
            // keep the backing mesh component invisible and non-occluding.
            Component->SetVisibility(false, false);
            Component->SetHiddenInGame(true, false);
            Component->SetRenderCustomDepth(false);
            Component->SetCastShadow(false);
            Component->SetVisibleInRayTracing(false);
            Component->SetReceivesDecals(false);
            Component->bUseAsOccluder = false;
            Component->bAffectDistanceFieldLighting = false;
            Component->bAffectDynamicIndirectLighting = false;
            Component->bCastDynamicShadow = false;
            Component->bCastStaticShadow = false;
            Component->MarkRenderStateDirty();
            return;
        }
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
        bool bIsImpostor = false;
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
                bIsImpostor = true;
                bRequiresWPO = true;
            }
        }

        if (UStaticMeshComponent* SMC = Cast<UStaticMeshComponent>(Component))
        {
            SMC->bEvaluateWorldPositionOffset = bRequiresWPO;
        }

        // Distant billboard impostors do not need Shadow Maps, CustomDepth, Distance Fields, or Lumen cards.
        if (bIsImpostor)
        {
            Component->bUseAsOccluder = false;
            Component->SetRenderCustomDepth(false);
            Component->SetCastShadow(false);
            Component->bCastDynamicShadow = false;
            Component->bCastStaticShadow = false;
            Component->bAffectDistanceFieldLighting = false;
            Component->bAffectDynamicIndirectLighting = false;
            Component->SetVisibleInRayTracing(false);
            Component->MarkRenderStateDirty();
            return;
        }

        // Foliage must not rasterize as an occluder, CustomDepth, or Distance Field (major draw-call savings),
        // while remaining occluded by buildings/terrain via GPU HZB occlusion culling.
        Component->bUseAsOccluder = !bIsFoliage;
        Component->SetRenderCustomDepth(!bIsFoliage);
        if (bIsFoliage)
        {
            Component->bAffectDistanceFieldLighting = false;
        }
        Component->SetCastShadow(true);
        Component->SetVisibleInRayTracing(!bIsFoliage);
        // Streamed HISM components are Movable; disable unused static shadow flags while keeping dynamic/VSM shadows.
        if (!Component->bCastDynamicShadow || Component->bCastStaticShadow)
        {
            Component->bCastDynamicShadow = true;
            Component->bCastStaticShadow = false;
            Component->MarkRenderStateDirty();
        }
    }
}
