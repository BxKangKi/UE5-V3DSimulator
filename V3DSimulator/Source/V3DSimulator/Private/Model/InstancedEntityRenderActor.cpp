// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file InstancedEntityRenderActor.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Model/InstancedEntityRenderActor.h"
#include "System/WorldSurfaceSubsystem.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/StaticMesh.h"
#include "Model/V3DMeshRendering.h"

AInstancedEntityRenderActor::AInstancedEntityRenderActor()
{
    PrimaryActorTick.bCanEverTick = false;
    SetActorEnableCollision(false);
    SetReplicates(false);

    Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
    Root->SetMobility(EComponentMobility::Movable);
    SetRootComponent(Root);
}

void AInstancedEntityRenderActor::InitializeResource(const FString& InResourcePath)
{
    ResourcePath = InResourcePath;
    SetActorTransform(FTransform::Identity, false, nullptr, ETeleportType::TeleportPhysics);
}

void AInstancedEntityRenderActor::ApplyNearCameraFadeToComponent(
    const int32 MeshKey,
    UInstancedStaticMeshComponent* Component)
{
    if (!IsValid(Component) || NearCameraFadeAppliedKeys.Contains(MeshKey))
    {
        return;
    }

    V3DMeshRendering::ApplyDynamicFade(Component);
    NearCameraFadeAppliedKeys.Add(MeshKey);
}

void AInstancedEntityRenderActor::SetMeshNearCameraFade(
    const int32 MeshKey,
    const bool bEnable,
    const float FadeDistanceOverride)
{
    TObjectPtr<UInstancedStaticMeshComponent>* ComponentPtr = MeshComponents.Find(MeshKey);
    UInstancedStaticMeshComponent* Component = ComponentPtr ? ComponentPtr->Get() : nullptr;
    if (!IsValid(Component))
    {
        return;
    }

    const float TargetFadeDistance = bEnable
        ? ((FMath::IsFinite(FadeDistanceOverride) && FadeDistanceOverride > 0.0f)
            ? FadeDistanceOverride
            : v3d_runtime::material_fade_distance(true))
        : v3d_runtime::material_fade_distance(false);
    V3DMeshRendering::ApplyDynamicFadeDistance(Component, TargetFadeDistance);
    if (bEnable)
    {
        NearCameraFadeAppliedKeys.Add(MeshKey);
    }
    else
    {
        NearCameraFadeAppliedKeys.Remove(MeshKey);
    }
}

UInstancedStaticMeshComponent* AInstancedEntityRenderActor::FindOrCreateMeshComponent(
    int32 MeshKey,
    UStaticMesh* Mesh,
    int32 StartCullDistance,
    int32 EndCullDistance,
    bool bEnableNearCameraFade)
{
    if (!IsValid(Mesh) || MeshKey == INDEX_NONE)
    {
        return nullptr;
    }

    if (TObjectPtr<UInstancedStaticMeshComponent>* Existing = MeshComponents.Find(MeshKey))
    {
        UInstancedStaticMeshComponent* Component = Existing->Get();
        if (IsValid(Component))
        {
            const int32 SafeStartCull = FMath::Max(0, StartCullDistance);
            const int32 SafeEndCull = FMath::Max(SafeStartCull, EndCullDistance);
            Component->SetCullDistances(SafeStartCull, SafeEndCull);
            if (bEnableNearCameraFade)
            {
                ApplyNearCameraFadeToComponent(MeshKey, Component);
            }
            return Component;
        }
    }

    UInstancedStaticMeshComponent* Component = NewObject<UInstancedStaticMeshComponent>(
        this,
        *FString::Printf(TEXT("InstancedMesh_%d"), MeshKey));
    if (!IsValid(Component))
    {
        return nullptr;
    }
    // These instances are visible world surfaces, including imported ground and roofs.
    Component->SetReceivesDecals(true);

    AddInstanceComponent(Component);
    Component->SetupAttachment(Root);
    Component->SetMobility(EComponentMobility::Movable);
    Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    Component->SetGenerateOverlapEvents(false);
    Component->SetCanEverAffectNavigation(false);
    Component->bAllowCullDistanceVolume = false;
    Component->SetBoundsScale(1.15f);
    Component->SetStaticMesh(Mesh);
    if (UWorldSurfaceSubsystem* Surfaces = UWorldSurfaceSubsystem::Get(this))
        Surfaces->ApplyToStaticMesh(Component);
    if (bEnableNearCameraFade)
    {
        ApplyNearCameraFadeToComponent(MeshKey, Component);
    }
    V3DMeshRendering::ConfigureWorldMesh(Component);
    // Dynamic actors always use CustomDepthStencilValue 0 (static actors use 1),
    // allowing .decal.static materials to mask out dynamic actors cleanly.
    Component->SetCustomDepthStencilValue(0);
    // Moving dynamic instances must never act as HZB occluders (self-occlusion on motion).
    Component->bUseAsOccluder = false;
    if (UMaterialInterface* DecalMat = V3DMeshRendering::FindDecalMaterial(Mesh))
    {
        DecalMaterials.Add(MeshKey, DecalMat);
    }
    const int32 SafeStartCull = FMath::Max(0, StartCullDistance);
    Component->SetCullDistances(SafeStartCull, FMath::Max(SafeStartCull, EndCullDistance));
    Component->RegisterComponent();

    MeshComponents.Add(MeshKey, Component);
    CachedWorldTransforms.FindOrAdd(MeshKey);
    ActiveInstanceSlots.FindOrAdd(MeshKey);
    FreeInstanceIndices.FindOrAdd(MeshKey);
    ActiveInstanceCounts.FindOrAdd(MeshKey) = 0;
    return Component;
}

int32 AInstancedEntityRenderActor::AddMeshInstance(
    int32 MeshKey,
    UStaticMesh* Mesh,
    const FTransform& WorldTransform,
    int32 StartCullDistance,
    int32 EndCullDistance,
    bool bEnableNearCameraFade)
{
    if (WorldTransform.ContainsNaN())
    {
        return INDEX_NONE;
    }

    UInstancedStaticMeshComponent* Component = FindOrCreateMeshComponent(
        MeshKey,
        Mesh,
        StartCullDistance,
        EndCullDistance,
        bEnableNearCameraFade);
    if (!IsValid(Component))
    {
        return INDEX_NONE;
    }

    TArray<FTransform>& Transforms = CachedWorldTransforms.FindOrAdd(MeshKey);
    TArray<bool>& ActiveSlots = ActiveInstanceSlots.FindOrAdd(MeshKey);
    TArray<int32>& FreeSlots = FreeInstanceIndices.FindOrAdd(MeshKey);

    int32 InstanceIndex = INDEX_NONE;
    while (FreeSlots.Num() > 0 && InstanceIndex == INDEX_NONE)
    {
        const int32 CandidateIndex = FreeSlots.Pop(EAllowShrinking::No);
        if (Transforms.IsValidIndex(CandidateIndex)
            && ActiveSlots.IsValidIndex(CandidateIndex)
            && !ActiveSlots[CandidateIndex])
        {
            InstanceIndex = CandidateIndex;
        }
    }

    if (InstanceIndex != INDEX_NONE)
    {
        Transforms[InstanceIndex] = WorldTransform;
        ActiveSlots[InstanceIndex] = true;
        DirtyMeshKeys.Add(MeshKey);
    }
    else
    {
        InstanceIndex = Component->AddInstance(WorldTransform, true);
        if (InstanceIndex == INDEX_NONE)
        {
            return INDEX_NONE;
        }

        if (InstanceIndex != Transforms.Num())
        {
            // AddInstance is expected to append. Reject an unexpected index rather than corrupting
            // the entity-to-instance mapping used by the shared renderer.
            Component->RemoveInstance(InstanceIndex);
            return INDEX_NONE;
        }
        Transforms.Add(WorldTransform);
        ActiveSlots.Add(true);
        Component->UpdateBounds();
        Component->MarkRenderTransformDirty();
    }

    if (UMaterialInterface* DecalMat = DecalMaterials.FindRef(MeshKey).Get(); IsValid(DecalMat))
    {
        TArray<TWeakObjectPtr<UDecalComponent>>& Decals = DecalComponents.FindOrAdd(MeshKey);
        if (Decals.Num() <= InstanceIndex)
        {
            Decals.SetNum(InstanceIndex + 1);
        }
        if (UDecalComponent* ExistingDecal = Decals[InstanceIndex].Get(); IsValid(ExistingDecal))
        {
            V3DMeshRendering::UpdateManagedDecalTransform(ExistingDecal, Mesh, WorldTransform);
            ExistingDecal->SetVisibility(true);
        }
        else
        {
            Decals[InstanceIndex] = V3DMeshRendering::SpawnManagedDecal(
                this,
                Root,
                DecalMat,
                Mesh,
                WorldTransform,
                *FString::Printf(TEXT("EntityDecal_%d_%d"), MeshKey, InstanceIndex));
        }
    }

    ActiveInstanceCounts.FindOrAdd(MeshKey) += 1;
    return InstanceIndex;
}


bool AInstancedEntityRenderActor::RemoveMeshInstance(int32 MeshKey, int32 InstanceIndex)
{
    TObjectPtr<UInstancedStaticMeshComponent>* ComponentPtr = MeshComponents.Find(MeshKey);
    TArray<FTransform>* Transforms = CachedWorldTransforms.Find(MeshKey);
    TArray<bool>* ActiveSlots = ActiveInstanceSlots.Find(MeshKey);
    if (!ComponentPtr || !IsValid(ComponentPtr->Get()) || !Transforms || !ActiveSlots
        || !Transforms->IsValidIndex(InstanceIndex) || !ActiveSlots->IsValidIndex(InstanceIndex)
        || !(*ActiveSlots)[InstanceIndex])
    {
        return false;
    }

    // Keep ISM indices stable. Removing an Unreal instance can compact or swap storage depending
    // on engine settings, which would invalidate every other entity binding. A zero-scale free slot
    // is invisible and is reused by the next entity that needs this mesh.
    (*ActiveSlots)[InstanceIndex] = false;
    FTransform HiddenTransform = (*Transforms)[InstanceIndex];
    HiddenTransform.SetScale3D(FVector::ZeroVector);
    (*Transforms)[InstanceIndex] = HiddenTransform;
    FreeInstanceIndices.FindOrAdd(MeshKey).Add(InstanceIndex);
    ActiveInstanceCounts.FindOrAdd(MeshKey) = FMath::Max(0, ActiveInstanceCounts.FindRef(MeshKey) - 1);

    if (ActiveInstanceCounts.FindRef(MeshKey) == 0)
    {
        // No entity can hold an index for this mesh now, so release the entire instance buffer safely.
        ComponentPtr->Get()->ClearInstances();
        Transforms->Empty();
        ActiveSlots->Empty();
        FreeInstanceIndices.FindOrAdd(MeshKey).Empty();
        if (TArray<TWeakObjectPtr<UDecalComponent>>* Decals = DecalComponents.Find(MeshKey))
        {
            for (TWeakObjectPtr<UDecalComponent>& DecalPtr : *Decals)
            {
                if (UDecalComponent* Decal = DecalPtr.Get(); IsValid(Decal))
                {
                    RemoveInstanceComponent(Decal);
                    Decal->DestroyComponent();
                }
            }
            Decals->Empty();
        }
        DirtyMeshKeys.Remove(MeshKey);
    }
    else
    {
        if (TArray<TWeakObjectPtr<UDecalComponent>>* Decals = DecalComponents.Find(MeshKey))
        {
            if (Decals->IsValidIndex(InstanceIndex))
            {
                if (UDecalComponent* Decal = (*Decals)[InstanceIndex].Get(); IsValid(Decal))
                {
                    Decal->SetVisibility(false);
                }
            }
        }
        // Removing only inactive tail indices never changes any live entity binding.
        TrimInactiveTail(MeshKey, ComponentPtr->Get());
        DirtyMeshKeys.Add(MeshKey);
    }
    return true;
}

void AInstancedEntityRenderActor::TrimInactiveTail(
    int32 MeshKey,
    UInstancedStaticMeshComponent* Component)
{
    if (!IsValid(Component))
    {
        return;
    }

    TArray<FTransform>* Transforms = CachedWorldTransforms.Find(MeshKey);
    TArray<bool>* ActiveSlots = ActiveInstanceSlots.Find(MeshKey);
    TArray<int32>* FreeSlots = FreeInstanceIndices.Find(MeshKey);
    if (!Transforms || !ActiveSlots || !FreeSlots || Transforms->Num() != ActiveSlots->Num())
    {
        return;
    }

    while (Transforms->Num() > 0)
    {
        const int32 TailIndex = Transforms->Num() - 1;
        if ((*ActiveSlots)[TailIndex])
        {
            break;
        }

        // Tail removal cannot swap a live instance into another index. Abort if the component and
        // our mirrored arrays ever disagree instead of attempting to repair with unsafe remapping.
        if (!Component->RemoveInstance(TailIndex))
        {
            break;
        }

        Transforms->Pop(EAllowShrinking::No);
        ActiveSlots->Pop(EAllowShrinking::No);
        if (TArray<TWeakObjectPtr<UDecalComponent>>* Decals = DecalComponents.Find(MeshKey))
        {
            if (Decals->IsValidIndex(TailIndex))
            {
                if (UDecalComponent* Decal = (*Decals)[TailIndex].Get(); IsValid(Decal))
                {
                    RemoveInstanceComponent(Decal);
                    Decal->DestroyComponent();
                }
                Decals->Pop(EAllowShrinking::No);
            }
        }
    }

    const int32 NewCount = Transforms->Num();
    FreeSlots->RemoveAllSwap(
        [NewCount](const int32 Index)
        {
            return Index < 0 || Index >= NewCount;
        },
        EAllowShrinking::No);

    if (Transforms->Max() > FMath::Max(64, NewCount * 2))
    {
        Transforms->Shrink();
        ActiveSlots->Shrink();
        FreeSlots->Shrink();
    }
}


bool AInstancedEntityRenderActor::SetCachedInstanceTransform(
    int32 MeshKey,
    int32 InstanceIndex,
    const FTransform& WorldTransform)
{
    if (WorldTransform.ContainsNaN())
    {
        return false;
    }

    TArray<FTransform>* Transforms = CachedWorldTransforms.Find(MeshKey);
    const TArray<bool>* ActiveSlots = ActiveInstanceSlots.Find(MeshKey);
    if (!Transforms || !ActiveSlots || !Transforms->IsValidIndex(InstanceIndex)
        || !ActiveSlots->IsValidIndex(InstanceIndex) || !(*ActiveSlots)[InstanceIndex])
    {
        return false;
    }

    if (!(*Transforms)[InstanceIndex].Equals(WorldTransform, 1.e-3))
    {
        (*Transforms)[InstanceIndex] = WorldTransform;
        DirtyMeshKeys.Add(MeshKey);
    }
    return true;
}


void AInstancedEntityRenderActor::FlushDirtyTransforms()
{
    if (DirtyMeshKeys.Num() == 0)
    {
        return;
    }

    for (const int32 MeshKey : DirtyMeshKeys)
    {
        const TObjectPtr<UInstancedStaticMeshComponent>* ComponentPtr = MeshComponents.Find(MeshKey);
        UInstancedStaticMeshComponent* Component = ComponentPtr ? ComponentPtr->Get() : nullptr;
        const TArray<FTransform>* Transforms = CachedWorldTransforms.Find(MeshKey);
        if (!IsValid(Component) || !Transforms || Transforms->Num() == 0
            || Component->GetInstanceCount() != Transforms->Num())
        {
            continue;
        }

        Component->BatchUpdateInstancesTransforms(
            0,
            *Transforms,
            true,
            true,
            false);
        // Recompute ISM world bounds so moving dynamic objects never frustum-cull / pop out
        // when traveling away from their initial spawn location.
        Component->UpdateBounds();
        Component->MarkRenderTransformDirty();

        if (const TArray<TWeakObjectPtr<UDecalComponent>>* Decals = DecalComponents.Find(MeshKey))
        {
            const TArray<bool>* ActiveSlots = ActiveInstanceSlots.Find(MeshKey);
            const UStaticMesh* SourceMesh = Component->GetStaticMesh();
            const int32 Count = FMath::Min(Decals->Num(), Transforms->Num());
            for (int32 Idx = 0; Idx < Count; ++Idx)
            {
                if (ActiveSlots && ActiveSlots->IsValidIndex(Idx) && !(*ActiveSlots)[Idx]) continue;
                if (UDecalComponent* Decal = (*Decals)[Idx].Get(); IsValid(Decal))
                {
                    V3DMeshRendering::UpdateManagedDecalTransform(Decal, SourceMesh, (*Transforms)[Idx]);
                }
            }
        }
    }

    DirtyMeshKeys.Reset();
}

UStaticMesh* AInstancedEntityRenderActor::FindMesh(int32 MeshKey) const
{
    const TObjectPtr<UInstancedStaticMeshComponent>* ComponentPtr = MeshComponents.Find(MeshKey);
    return ComponentPtr && IsValid(ComponentPtr->Get()) ? ComponentPtr->Get()->GetStaticMesh() : nullptr;
}

int32 AInstancedEntityRenderActor::GetInstanceCount(int32 MeshKey) const
{
    return ActiveInstanceCounts.FindRef(MeshKey);
}


int32 AInstancedEntityRenderActor::GetTotalInstanceCount() const
{
    int32 Total = 0;
    for (const TPair<int32, int32>& Pair : ActiveInstanceCounts)
    {
        Total += Pair.Value;
    }
    return Total;
}


void AInstancedEntityRenderActor::ReleaseRuntimeResources()
{
    for (TPair<int32, TObjectPtr<UInstancedStaticMeshComponent>>& Pair : MeshComponents)
    {
        UInstancedStaticMeshComponent* Component = Pair.Value.Get();
        if (!IsValid(Component))
        {
            continue;
        }

        if (UStaticMesh* Mesh = Component->GetStaticMesh())
        {
            Component->SetStaticMesh(nullptr);
            Component->EmptyOverrideMaterials();
            Component->SetPhysMaterialOverride(nullptr);
            if (!Mesh->IsAsset())
            {
                Mesh->ClearFlags(RF_Public | RF_Standalone);
            }
        }

        Component->ClearInstances();
        RemoveInstanceComponent(Component);
        Component->DestroyComponent();
    }

    for (TPair<int32, TArray<TWeakObjectPtr<UDecalComponent>>>& Pair : DecalComponents)
    {
        for (TWeakObjectPtr<UDecalComponent>& DecalPtr : Pair.Value)
        {
            if (UDecalComponent* Decal = DecalPtr.Get(); IsValid(Decal))
            {
                RemoveInstanceComponent(Decal);
                Decal->DestroyComponent();
            }
        }
    }
    DecalComponents.Empty();
    DecalMaterials.Empty();

    MeshComponents.Empty();
    CachedWorldTransforms.Empty();
    ActiveInstanceSlots.Empty();
    FreeInstanceIndices.Empty();
    ActiveInstanceCounts.Empty();
    DirtyMeshKeys.Empty();
    NearCameraFadeAppliedKeys.Empty();
}

void AInstancedEntityRenderActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    ReleaseRuntimeResources();
    Super::EndPlay(EndPlayReason);
}
