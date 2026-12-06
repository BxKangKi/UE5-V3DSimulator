// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#include "System/WorldSurfaceSubsystem.h"
#include "System/SoundEventSubsystem.h"
#include "Components/AudioComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/MeshComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/V3DSimulatorGameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Kismet/GameplayStatics.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Model/StaticActor.h"
#include "Model/V3DMaterialAssetReferences.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "Rendering/ColorVertexBuffer.h"
#include "Rendering/PositionVertexBuffer.h"
#include "Simulator/ModelDatabaseSubsystem.h"
#include "Sound/SoundAttenuation.h"
#include "Sound/SoundBase.h"
#include "Sound/SoundWaveProcedural.h"
#include "StaticMeshResources.h"
#include "System/V3DTerrain.h"
#include "System/V3DTagSubsystem.h"
#include "System/WorldArchive.h"
#include "System/WorldBakedModelAsset.h"
#include "World/WorldEnvironmentSubsystem.h"
#include "Weather/WeatherSubsystem.h"
#include "TimerManager.h"

namespace WorldSurfaceTerrainPrivate
{
    static bool SampleTerrainVertexWeights(
        const FHitResult& Hit,
        UStaticMeshComponent* StaticComp,
        float OutWeights[4])
    {
        OutWeights[0] = OutWeights[1] = OutWeights[2] = OutWeights[3] = 0.0f;
        if (!IsValid(StaticComp))
        {
            return false;
        }
        UStaticMesh* StaticMesh = StaticComp->GetStaticMesh();
        if (!IsValid(StaticMesh))
        {
            return false;
        }

        FVector LocalPoint = FVector::ZeroVector;
        bool bHasLocalPoint = false;
        if (UInstancedStaticMeshComponent* ISM = Cast<UInstancedStaticMeshComponent>(StaticComp);
            IsValid(ISM) && Hit.Item != INDEX_NONE)
        {
            FTransform InstanceWorld;
            if (ISM->GetInstanceTransform(Hit.Item, InstanceWorld, /*bWorldSpace=*/true))
            {
                LocalPoint = InstanceWorld.InverseTransformPosition(Hit.ImpactPoint);
                bHasLocalPoint = true;
            }
        }
        if (!bHasLocalPoint)
        {
            LocalPoint = StaticComp->GetComponentTransform().InverseTransformPosition(Hit.ImpactPoint);
        }

        // Primary path: exact spatial barycentric sampling against the baked terrain's retained linear
        // RGBA vertex weights (immune to Chaos BVH FaceRemap and discarded GPU ColorVertexBuffer CPU copies).
        if (V3DTerrain::SampleTerrainWeightMesh(StaticMesh, LocalPoint, OutWeights))
        {
            return true;
        }

        if (Hit.FaceIndex < 0)
        {
            return false;
        }
        const FStaticMeshRenderData* RenderData = StaticMesh->GetRenderData();
        if (!RenderData || RenderData->LODResources.IsEmpty())
        {
            return false;
        }
        const FStaticMeshLODResources& LOD0 = RenderData->LODResources[0];
        const FPositionVertexBuffer& PosBuf = LOD0.VertexBuffers.PositionVertexBuffer;
        const FColorVertexBuffer& ColorBuf = LOD0.VertexBuffers.ColorVertexBuffer;
        if (!LOD0.IndexBuffer.GetAllowCPUAccess()
            || !PosBuf.GetAllowCPUAccess() || !ColorBuf.GetAllowCPUAccess()
            || !PosBuf.GetVertexData() || !ColorBuf.GetVertexData())
        {
            return false;
        }
        const FIndexArrayView Indices = LOD0.IndexBuffer.GetArrayView();
        if (Hit.FaceIndex >= Indices.Num() / 3)
        {
            return false;
        }
        const int32 BaseIdx = Hit.FaceIndex * 3;
        const uint32 I0 = Indices[BaseIdx];
        const uint32 I1 = Indices[BaseIdx + 1];
        const uint32 I2 = Indices[BaseIdx + 2];
        const uint32 MaxIdx = FMath::Max3(I0, I1, I2);
        if (PosBuf.GetNumVertices() <= MaxIdx || ColorBuf.GetNumVertices() <= MaxIdx)
        {
            return false;
        }

        const FVector P0(PosBuf.VertexPosition(I0));
        const FVector P1(PosBuf.VertexPosition(I1));
        const FVector P2(PosBuf.VertexPosition(I2));
        const FVector Bary = FMath::ComputeBaryCentric2D(LocalPoint, P0, P1, P2);

        float U = 1.0f / 3.0f;
        float V = 1.0f / 3.0f;
        float W = 1.0f / 3.0f;
        if (!Bary.ContainsNaN())
        {
            const float RawU = FMath::Clamp(static_cast<float>(Bary.X), 0.0f, 1.0f);
            const float RawV = FMath::Clamp(static_cast<float>(Bary.Y), 0.0f, 1.0f);
            const float RawW = FMath::Clamp(static_cast<float>(Bary.Z), 0.0f, 1.0f);
            const float BarySum = RawU + RawV + RawW;
            if (BarySum > KINDA_SMALL_NUMBER)
            {
                U = RawU / BarySum;
                V = RawV / BarySum;
                W = RawW / BarySum;
            }
        }

        const FColor& C0 = ColorBuf.VertexColor(I0);
        const FColor& C1 = ColorBuf.VertexColor(I1);
        const FColor& C2 = ColorBuf.VertexColor(I2);
        constexpr float Inv255 = 1.0f / 255.0f;

        OutWeights[0] = (U * C0.R + V * C1.R + W * C2.R) * Inv255;
        OutWeights[1] = (U * C0.G + V * C1.G + W * C2.G) * Inv255;
        OutWeights[2] = (U * C0.B + V * C1.B + W * C2.B) * Inv255;
        OutWeights[3] = (U * C0.A + V * C1.A + W * C2.A) * Inv255;

        const float WeightSum = OutWeights[0] + OutWeights[1] + OutWeights[2] + OutWeights[3];
        if (WeightSum <= KINDA_SMALL_NUMBER)
        {
            return false;
        }
        for (int32 Layer = 0; Layer < 4; ++Layer)
        {
            OutWeights[Layer] /= WeightSum;
        }
        return true;
    }

    static bool IsTerrainPaletteMaterial(UMaterialInterface* Material)
    {
        if (!IsValid(Material)) return false;
        float Flag = 0.0f;
        return Material->GetScalarParameterValue(FMaterialParameterInfo(TEXT("V3D_Terrain")), Flag) && Flag > 0.5f;
    }
}

UWorldSurfaceSubsystem* UWorldSurfaceSubsystem::Get(const UObject* Context)
{
    UWorld* World = IsValid(Context) ? Context->GetWorld() : nullptr;
    return World ? World->GetSubsystem<UWorldSurfaceSubsystem>() : nullptr;
}

void UWorldSurfaceSubsystem::Reset()
{
    check(IsInGameThread());
    if (UWorld* World = GetWorld())
        if (auto* Events = World->GetSubsystem<USoundEventSubsystem>()) Events->Reset();
    ++Generation;
    if (UWorld* World = GetWorld()) World->GetTimerManager().ClearAllTimersForObject(this);
    for (UAudioComponent* Sound : ActiveSounds) if (IsValid(Sound)) Sound->Stop();
    ActiveSounds.Empty();
    PendingSounds.Empty();
    PcmCache.Empty();
    for (const auto& Pair : UniformComponents)
        if (UPrimitiveComponent* Component = Pair.Key.Get(); IsValid(Component)
            && Component->GetPhysicsMaterialOverride() == Pair.Value.Get())
            Component->SetPhysMaterialOverride(nullptr);
    UniformComponents.Empty();
    TerrainLayersByAsset.Empty();
    TerrainAssetByComponent.Empty();
    for (const auto& Source : MaterialCache)
        for (const auto& Entry : Source.Value)
            if (auto* Material = Entry.Value.Get()) { Material->PhysMaterial = nullptr; Material->bOverridePhysMaterial = false; }
    MaterialCache.Empty();
    SurfaceByMaterial.Empty();
    PhysicalMaterials.Empty();
    DefaultPhysicalMaterial = nullptr;
    LastSoundIndex.Empty(); FootstepLoops.Empty();
    Attenuation = nullptr;
    Config = FV3DWorldSurfaceConfig();
    InFlight = 0;
    CachedBytes = 0;
    MaterialApplications = 0;
}

void UWorldSurfaceSubsystem::Deinitialize()
{
    Reset();
    Super::Deinitialize();
}

void UWorldSurfaceSubsystem::RegisterTerrainLayers(const UObject* BakedAsset, const TArray<FString>& LayerNames)
{
    check(IsInGameThread());
    if (!IsValid(BakedAsset) || LayerNames.IsEmpty()) return;
    TerrainLayersByAsset.Add(BakedAsset, LayerNames);
}

bool UWorldSurfaceSubsystem::Configure(const TSharedPtr<FJsonObject>& Json, FString& Error)
{
    check(IsInGameThread());
    FV3DWorldSurfaceConfig Parsed;
    if (!FV3DWorldSurfaceConfig::Parse(Json, Parsed, Error)) return false;
    return Configure(MoveTemp(Parsed), Error);
}

bool UWorldSurfaceSubsystem::Configure(FV3DWorldSurfaceConfig Parsed, FString& Error)
{
    check(IsInGameThread());
    UWorld* World = GetWorld();
    if (!IsValid(World) || World->bIsTearingDown)
    { Error = TEXT("Surface configuration requires an active world."); return false; }
    UGameInstance* Instance = World->GetGameInstance();
    UModelDatabaseSubsystem* Database = Instance ? Instance->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    TArray<FSoundDefinition> Sounds;
    if (Database) Database->GetSoundDefinitions(Sounds);
    TSet<FGuid> Available;
    for (const auto& Sound : Sounds) Available.Add(Sound.UUID);
    if (!Parsed.ValidateSounds(Available, Error)) return false;
    Reset();
    Config = MoveTemp(Parsed);
    if (const auto* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
    {
        DefaultPhysicalMaterial = Registry->ResolveDefaultPhysicalMaterial();
        if (!Registry->DefaultPhysicalMaterial.IsNull() && !IsValid(DefaultPhysicalMaterial))
            UE_LOG(LogTemp, Warning, TEXT("AssetRegistry.DefaultPhysicalMaterial could not be loaded: %s"),
                *Registry->DefaultPhysicalMaterial.ToSoftObjectPath().ToString());
        for (const auto& BuiltinPair : Registry->BuiltinPhysicalMaterials)
        {
            const FString Trimmed = BuiltinPair.Key.TrimStartAndEnd();
            if (Trimmed.IsEmpty() || BuiltinPair.Value.IsNull()) continue;
            if (UPhysicalMaterial* BuiltinMat = BuiltinPair.Value.LoadSynchronous(); IsValid(BuiltinMat))
            {
                PhysicalMaterials.Add(FName(*Trimmed), BuiltinMat);
            }
        }
    }
    if (auto* Events = World->GetSubsystem<USoundEventSubsystem>()) Events->Configure(Config);
    for (const auto& Pair : Config.PhysicalMaterials)
    {
        UPhysicalMaterial* Material = NewObject<UPhysicalMaterial>(this, NAME_None, RF_Transient);
        const FV3DSurfaceDefinition& Definition = Pair.Value;
        Material->Friction = Definition.Friction;
        Material->StaticFriction = Definition.StaticFriction;
        Material->Restitution = Definition.Restitution;
        Material->Density = Definition.Density;
        Material->bOverrideFrictionCombineMode = true;
        Material->bOverrideRestitutionCombineMode = true;
        Material->FrictionCombineMode = static_cast<EFrictionCombineMode::Type>(Definition.FrictionCombine);
        Material->RestitutionCombineMode = static_cast<EFrictionCombineMode::Type>(Definition.RestitutionCombine);
        PhysicalMaterials.Add(Pair.Key, Material);
    }
    for (const auto& Pair : Config.FootstepMappings)
    {
        for (const FString& Reference : Pair.Value.Sounds) PendingSounds.AddUnique(Reference);
        for (const auto& OverridePair : Pair.Value.WeatherOverrides)
            for (const FString& Reference : OverridePair.Value.Sounds) PendingSounds.AddUnique(Reference);
    }
    if (PendingSounds.IsEmpty()) return true;
    PendingSounds.Sort();
    Attenuation = NewObject<USoundAttenuation>(this, NAME_None, RF_Transient);
    Attenuation->Attenuation.bAttenuate = true;
    Attenuation->Attenuation.bSpatialize = true;
    Attenuation->Attenuation.AttenuationShape = EAttenuationShape::Sphere;
    Attenuation->Attenuation.AttenuationShapeExtents = FVector(100.0);
    Attenuation->Attenuation.FalloffDistance = 1800.0f;
    if (IsValid(World) && World->GetNetMode() != NM_DedicatedServer) PumpSoundLoads();
    // Re-apply configured physical materials to any world meshes already spawned before Configure().
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        AActor* Actor = *It;
        if (!IsValid(Actor)) continue;
        TInlineComponentArray<UMeshComponent*, 4> MeshComps;
        Actor->GetComponents(MeshComps);
        for (UMeshComponent* MeshComp : MeshComps)
        {
            if (IsValid(MeshComp))
            {
                ApplyToMesh(MeshComp);
            }
        }
    }
    return true;
}

void UWorldSurfaceSubsystem::ApplyToStaticMesh(UStaticMeshComponent* Component)
{
    ApplyToMesh(Component);
}

void UWorldSurfaceSubsystem::ApplyToMesh(UMeshComponent* Component)
{
    check(IsInGameThread());
    if (!IsValid(Component) || (PhysicalMaterials.IsEmpty() && !IsValid(DefaultPhysicalMaterial))) return;
    // Weak cached wrappers share unchanged shader/texture parameters without editing a shared
    // facade material (facades can be shared across worlds, including multiple PIE sessions).
    if ((++MaterialApplications % 64) == 0)
    {
        for (auto It = UniformComponents.CreateIterator(); It; ++It)
            if (!It.Key().IsValid() || !It.Value().IsValid()) It.RemoveCurrent();
        for (auto It = TerrainAssetByComponent.CreateIterator(); It; ++It)
            if (!It.Key().IsValid() || !It.Value().IsValid()) It.RemoveCurrent();
        for (auto It = TerrainLayersByAsset.CreateIterator(); It; ++It)
            if (!It.Key().IsValid()) It.RemoveCurrent();
        for (auto It = MaterialCache.CreateIterator(); It; ++It)
        {
            if (!It.Key().IsValid()) { It.RemoveCurrent(); continue; }
            for (auto Surface = It.Value().CreateIterator(); Surface; ++Surface)
                if (!Surface.Value().IsValid()) Surface.RemoveCurrent();
            if (It.Value().IsEmpty()) It.RemoveCurrent();
        }
        UniformComponents.Compact();
        MaterialCache.Compact();
    }
    const TArray<FName> Slots = Component->GetMaterialSlotNames();
    UPhysicalMaterial* Uniform = nullptr;
    bool bUniform = Component->GetNumMaterials() > 0;
    TArray<FString> DiscoveredComponentTags;
    for (int32 Index = 0; Index < Component->GetNumMaterials(); ++Index)
    {
        UMaterialInterface* Base = Component->GetMaterial(Index);
        const FString SlotStr = Slots.IsValidIndex(Index) ? Slots[Index].ToString() : FString();
        const FString SourceMatName = FV3DWorldSurfaceConfig::SourceMaterialName(SlotStr);

        UPhysicalMaterial* PreCheckAuthored = IsValid(Base) ? Base->GetPhysicalMaterial() : nullptr;
        const bool bIsTerrainPaletteOrPM = IsValid(Base)
            && (WorldSurfaceTerrainPrivate::IsTerrainPaletteMaterial(Base)
                || SourceMatName.Equals(TEXT("V3D.TerrainPalette"), ESearchCase::IgnoreCase)
                || (IsValid(PreCheckAuthored) && PreCheckAuthored->GetName().Contains(TEXT("Terrain"), ESearchCase::IgnoreCase)));
        if (bIsTerrainPaletteOrPM)
        {
            if (const UObject* AssetOuter = Base->GetOuter(); IsValid(AssetOuter) && AssetOuter != this)
            {
                TerrainAssetByComponent.Add(Component, AssetOuter);
            }
            if (IsValid(PreCheckAuthored) && PreCheckAuthored->GetName().Contains(TEXT("Terrain"), ESearchCase::IgnoreCase))
            {
                if (Index == 0) Uniform = PreCheckAuthored;
                else bUniform &= (Uniform == PreCheckAuthored);
                continue;
            }
        }

        FName Surface = Config.ResolveMaterial(SlotStr);
        if (bIsTerrainPaletteOrPM && (Surface == Config.DefaultPhysicalMaterial || Surface.IsNone()))
        {
            if (PhysicalMaterials.Contains(FName(TEXT("Terrain"))))
            {
                Surface = FName(TEXT("Terrain"));
            }
        }
        if (Surface == Config.DefaultPhysicalMaterial || Surface.IsNone())
        {
            const FString NormalizedName = FV3DMaterialAssetReferences::NormalizeMaterialName(SourceMatName);
            if (!NormalizedName.IsEmpty() && !NormalizedName.Equals(SourceMatName, ESearchCase::IgnoreCase))
            {
                const FName NormalizedSurface = Config.ResolveMaterial(NormalizedName);
                if (!NormalizedSurface.IsNone() && NormalizedSurface != Config.DefaultPhysicalMaterial)
                {
                    Surface = NormalizedSurface;
                }
            }
            if ((Surface == Config.DefaultPhysicalMaterial || Surface.IsNone())
                && (NormalizedName == TEXT("foliage") || NormalizedName.EndsWith(TEXT(".foliage"))))
            {
                const FName FoliageSurface = Config.ResolveMaterial(TEXT("foliage"));
                if (!FoliageSurface.IsNone())
                {
                    Surface = FoliageSurface;
                }
            }
            if ((Surface == Config.DefaultPhysicalMaterial || Surface.IsNone()) && IsValid(Base))
            {
                const FName BaseSurface = Config.ResolveMaterial(Base->GetName());
                if (!BaseSurface.IsNone() && BaseSurface != Config.DefaultPhysicalMaterial)
                {
                    Surface = BaseSurface;
                }
            }
        }

        UPhysicalMaterial* Authored = IsValid(Base) ? Base->GetPhysicalMaterial() : nullptr;
        const bool bHasSpecificAuthoredPM = IsValid(Authored)
            && (!GEngine || Authored != GEngine->DefaultPhysMaterial)
            && Authored != DefaultPhysicalMaterial;
        if (bHasSpecificAuthoredPM && (Surface == Config.DefaultPhysicalMaterial || Surface.IsNone()))
        {
            FString AuthoredLookup = Authored->GetName();
            if (AuthoredLookup.StartsWith(TEXT("PM_"), ESearchCase::IgnoreCase))
            {
                AuthoredLookup.RightChopInline(3);
            }
            if (!AuthoredLookup.IsEmpty())
            {
                Surface = FName(*AuthoredLookup);
            }
        }
        UPhysicalMaterial* Physical = PhysicalMaterials.FindRef(Surface);
        if (!IsValid(Physical) && bHasSpecificAuthoredPM)
        {
            Physical = Authored;
        }
        // JSON mappings/defaults win. A specifically authored material (e.g. PM_Glass) keeps its own surface;
        // only an unassigned/engine-default slot receives the registry fallback.
        if (!IsValid(Physical) && IsValid(DefaultPhysicalMaterial) && !bHasSpecificAuthoredPM)
            Physical = DefaultPhysicalMaterial;
        if (IsValid(Base) && IsValid(Physical))
        {
            // Applying a surface again must preserve the existing wrapper. Keying another
            // wrapper by that MID would create one more material on every refresh, defeat
            // sharing between components and retain redundant parameter/texture references.
            if (Base->GetPhysicalMaterial() != Physical)
            {
                auto& Cache = MaterialCache.FindOrAdd(TWeakObjectPtr<UMaterialInterface>(Base));
                UMaterialInstanceDynamic* Material = Cache.FindRef(Surface).Get();
                if (!IsValid(Material))
                {
                    UMaterialInterface* Parent = Base;
                    while (UMaterialInstanceDynamic* Dynamic = Cast<UMaterialInstanceDynamic>(Parent))
                    {
                        Parent = Dynamic->Parent;
                    }
                    if (!IsValid(Parent)) continue;
                    Material = UMaterialInstanceDynamic::Create(Parent, this,
                        MakeUniqueObjectName(this, UMaterialInstanceDynamic::StaticClass(), FName(TEXT("V3D_Surface"))));
                    Material->CopyMaterialUniformParameters(Base);
                    Material->PhysMaterial = Physical;
                    Material->bOverridePhysMaterial = true; // UE 5.8
                    Cache.Add(Surface, Material);
                }
                Component->SetMaterial(Index, Material);
                if (!Surface.IsNone())
                {
                    SurfaceByMaterial.Add(TWeakObjectPtr<const UMaterialInterface>(Material), Surface);
                }
            }
            else if (!Surface.IsNone())
            {
                SurfaceByMaterial.Add(TWeakObjectPtr<const UMaterialInterface>(Base), Surface);
            }
        }
        else if (!IsValid(Physical)) Physical = Authored;
        if (const UV3DTagSubsystem* TagSubLookup = Component->GetWorld() ? Component->GetWorld()->GetSubsystem<UV3DTagSubsystem>() : nullptr)
        {
            TagSubLookup->GetGlobalMaterialTags(SlotStr, DiscoveredComponentTags);
            if (!SourceMatName.IsEmpty() && SourceMatName != SlotStr)
            {
                TagSubLookup->GetGlobalMaterialTags(SourceMatName, DiscoveredComponentTags);
            }
            if (IsValid(Base))
            {
                TagSubLookup->GetGlobalMaterialTags(Base->GetName(), DiscoveredComponentTags);
            }
        }
        if (!Surface.IsNone())
        {
            if (const FV3DSurfaceDefinition* SurfaceDef = Config.PhysicalMaterials.Find(Surface))
            {
                for (const FString& Tag : SurfaceDef->Tags)
                {
                    if (!Tag.IsEmpty())
                    {
                        DiscoveredComponentTags.AddUnique(Tag);
                    }
                }
            }
        }
        if (Index == 0) Uniform = Physical;
        else bUniform &= Uniform == Physical;
    }
    if (!DiscoveredComponentTags.IsEmpty())
    {
        if (UWorld* CompWorld = Component->GetWorld())
        {
            if (UV3DTagSubsystem* TagSub = CompWorld->GetSubsystem<UV3DTagSubsystem>())
            {
                for (const FString& Tag : DiscoveredComponentTags)
                {
                    TagSub->RegisterGlobalComponentTag(Component, Tag);
                }
            }
        }
    }
    // A component override would erase all per-triangle materials on a mixed-material mesh.
    const TWeakObjectPtr<UPrimitiveComponent> ComponentKey(Component);
    if (Component->GetNumMaterials() == 0)
    {
        Uniform = PhysicalMaterials.FindRef(Config.DefaultPhysicalMaterial);
        if (!IsValid(Uniform)) Uniform = DefaultPhysicalMaterial;
        bUniform = IsValid(Uniform);
    }
    // Preserve a deliberate component override (for example vehicle low-friction bodies).
    UPhysicalMaterial* ExistingOverride = Component->GetPhysicsMaterialOverride();
    const auto* OwnedOverride = UniformComponents.Find(ComponentKey);
    const bool bOwnsOverride = OwnedOverride && OwnedOverride->Get() == ExistingOverride;
    if (IsValid(ExistingOverride) && !bOwnsOverride)
    {
        UniformComponents.Remove(ComponentKey);
        return;
    }
    if (bUniform && IsValid(Uniform)
        && (Uniform == DefaultPhysicalMaterial || !FindSurface(Uniform).IsNone()))
    {
        if (ExistingOverride != Uniform) Component->SetPhysMaterialOverride(Uniform);
        UniformComponents.Add(ComponentKey, Uniform);
    }
    else if (UniformComponents.Remove(ComponentKey)) Component->SetPhysMaterialOverride(nullptr);

    // Ensure Chaos complex/simple shape materials reflect per-slot Material->PhysMaterial overrides.
    if (Component->IsPhysicsStateCreated())
    {
        Component->BodyInstance.UpdatePhysicalMaterials();
    }
}

void UWorldSurfaceSubsystem::ApplyToPrimitive(UPrimitiveComponent* Component)
{
    check(IsInGameThread());
    if (!IsValid(Component)) return;
    if (UMeshComponent* Mesh = Cast<UMeshComponent>(Component)) { ApplyToMesh(Mesh); return; }
    const TWeakObjectPtr<UPrimitiveComponent> Key(Component);
    UPhysicalMaterial* Existing = Component->GetPhysicsMaterialOverride();
    const auto* Owned = UniformComponents.Find(Key);
    if (IsValid(Existing) && (!Owned || Owned->Get() != Existing)) return;
    UPhysicalMaterial* Physical = PhysicalMaterials.FindRef(Config.DefaultPhysicalMaterial);
    if (!IsValid(Physical)) Physical = DefaultPhysicalMaterial;
    if (!IsValid(Physical)) return;
    if (Existing != Physical) Component->SetPhysMaterialOverride(Physical);
    UniformComponents.Add(Key, Physical);
}

UPhysicalMaterial* UWorldSurfaceSubsystem::GetSimplePhysicalMaterial(UPrimitiveComponent* Component) const
{
    // A primitive collider has one material. Use an explicit override/slot before defaults.
    if (IsValid(Component))
    {
        if (UPhysicalMaterial* Override = Component->GetPhysicsMaterialOverride()) return Override;
        if (UMaterialInterface* Material = Component->GetMaterial(0))
            if (UPhysicalMaterial* Physical = Material->GetPhysicalMaterial(); IsValid(Physical)
                && (!GEngine || Physical != GEngine->DefaultPhysMaterial)) return Physical;
    }
    if (UPhysicalMaterial* Physical = PhysicalMaterials.FindRef(Config.DefaultPhysicalMaterial)) return Physical;
    return DefaultPhysicalMaterial;
}

FName UWorldSurfaceSubsystem::FindSurface(const UPhysicalMaterial* Material) const
{
    if (Material)
        for (const auto& Pair : PhysicalMaterials) if (Pair.Value.Get() == Material) return Pair.Key;
    return NAME_None;
}

FName UWorldSurfaceSubsystem::ResolveTerrainLayerSurface(const FString& LayerName) const
{
    if (LayerName.IsEmpty()) return Config.DefaultPhysicalMaterial;

    const FName Direct = Config.ResolveMaterial(LayerName);
    if (!Direct.IsNone() && Direct != Config.DefaultPhysicalMaterial)
    {
        return Direct;
    }

    if (V3DTerrain::IsTerrainName(LayerName))
    {
        const FString Stripped = LayerName.LeftChop(8); // strip ".terrain"
        if (!Stripped.IsEmpty())
        {
            const FName StrippedSurface = Config.ResolveMaterial(Stripped);
            if (!StrippedSurface.IsNone() && StrippedSurface != Config.DefaultPhysicalMaterial)
            {
                return StrippedSurface;
            }
            const FName DirectFootstepName(*Stripped);
            if (Config.FootstepMappings.Contains(DirectFootstepName))
            {
                return DirectFootstepName;
            }
        }
    }

    const FName LayerAsSurface(*LayerName);
    if (Config.FootstepMappings.Contains(LayerAsSurface))
    {
        return LayerAsSurface;
    }

    return Direct;
}

const TArray<FString>* UWorldSurfaceSubsystem::FindTerrainLayersForHit(
    const FHitResult& Hit,
    UMeshComponent* MeshComp,
    UMaterialInterface* HitMaterial) const
{
    if (IsValid(MeshComp))
    {
        if (const TWeakObjectPtr<const UObject>* AssetPtr = TerrainAssetByComponent.Find(MeshComp))
        {
            if (const UObject* Asset = AssetPtr->Get(); IsValid(Asset))
            {
                if (const TArray<FString>* Found = TerrainLayersByAsset.Find(Asset))
                {
                    return Found;
                }
            }
        }
    }

    if (IsValid(HitMaterial))
    {
        if (const UObject* Outer = HitMaterial->GetOuter(); IsValid(Outer))
        {
            if (const TArray<FString>* Found = TerrainLayersByAsset.Find(Outer))
            {
                return Found;
            }
        }
    }

    // Attachment links are a tree, but gameplay ownership links need not be. Bound mixed
    // traversal so a malformed multi-actor ownership cycle cannot hang the game thread.
    constexpr int32 MaxSurfaceOwnerDepth = 64;
    int32 OwnerDepth = 0;
    for (AActor* Actor = Hit.GetActor(); IsValid(Actor) && OwnerDepth++ < MaxSurfaceOwnerDepth; )
    {
        if (const AStaticActor* StaticOwner = Cast<AStaticActor>(Actor))
        {
            if (const UWorldBakedModelAsset* Baked = StaticOwner->GetBakedAsset(); IsValid(Baked))
            {
                if (const TArray<FString>* Found = TerrainLayersByAsset.Find(Baked))
                {
                    return Found;
                }
            }
            break;
        }
        AActor* Next = Actor->GetAttachParentActor();
        if (!IsValid(Next)) Next = Actor->GetOwner();
        if (Next == Actor) break;
        Actor = Next;
    }

    if (TerrainLayersByAsset.Num() == 1)
    {
        for (const auto& Pair : TerrainLayersByAsset)
        {
            if (Pair.Key.IsValid() && !Pair.Value.IsEmpty())
            {
                return &Pair.Value;
            }
        }
    }

    return nullptr;
}

void UWorldSurfaceSubsystem::PumpSoundLoads()
{
    constexpr int64 MaxCacheBytes = 8ll * 1024ll * 1024ll;
    constexpr int64 MaxClipBytes = 256ll * 1024ll;
    URuntimeSoundSubsystem* Loader = URuntimeSoundSubsystem::Get(this);
    if (!Loader) return;
    while (InFlight < 2 && !PendingSounds.IsEmpty())
    {
        const FString Reference = PendingSounds.Pop(EAllowShrinking::No);
        const uint64 RequestGeneration = Generation;
        const TWeakObjectPtr<UWorldSurfaceSubsystem> WeakThis(this);
        ++InFlight;
        Loader->LoadPcmAsync(Reference, [WeakThis, RequestGeneration, Reference](FV3DPcmPtr Pcm, const FString& Error)
        {
            UWorldSurfaceSubsystem* Self = WeakThis.Get();
            if (!IsValid(Self) || Self->Generation != RequestGeneration) return;
            --Self->InFlight;
            if (Pcm.IsValid() && Pcm->NumChannels == 1 && Pcm->NumFrames <= Pcm->SampleRate * 2
                && Self->CachedBytes + Pcm->Bytes.Num() <= MaxCacheBytes)
            {
                Self->CachedBytes += Pcm->Bytes.Num();
                Self->PcmCache.Add(Reference, MoveTemp(Pcm));
            }
            else UE_LOG(LogTemp, Warning, TEXT("Footstep preload skipped (mono, <=2 s, bounded PCM required): %s %s"), *Reference, *Error);
            // Deferral also avoids recursive completions when a reference is rejected immediately.
            if (UWorld* World = Self->GetWorld()) World->GetTimerManager().SetTimerForNextTick(
                FTimerDelegate::CreateWeakLambda(Self, [WeakThis]() { if (auto* Current = WeakThis.Get()) Current->PumpSoundLoads(); }));
        }, MaxClipBytes);
    }
}

bool UWorldSurfaceSubsystem::PlaySurfaceFootstep(
    FName Surface,
    const FVector& Location,
    UObject* Emitter,
    const float VolumeScale,
    const bool bAllowLoopTracking)
{
    const FV3DFootstepDefinition* Definition = Config.FootstepMappings.Find(Surface);
    if (!Definition)
    {
        // When physmats.json defines surfaces without custom JSON FootstepMappings,
        // resolve the logical surface name (e.g. "Asphalt", "Grass", "Wood", "Terrain")
        // against AssetRegistry->AudioDefaults.Footsteps (PM_Asphalt, PM_Grass, PM_Terrain, etc.).
        if (!Surface.IsNone())
        {
            if (UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
            {
                UWorld* World = GetWorld();
                UWorldEnvironmentSubsystem* Env = IsValid(World) ? World->GetSubsystem<UWorldEnvironmentSubsystem>() : nullptr;
                if (IsValid(Env))
                {
                    const FString SurfaceLower = Surface.ToString().ToLower();
                    const FString PmKey = SurfaceLower.StartsWith(TEXT("pm_")) ? SurfaceLower : (TEXT("pm_") + SurfaceLower);
                    const FString BareKey = SurfaceLower.StartsWith(TEXT("pm_")) ? SurfaceLower.Mid(3) : SurfaceLower;
                    const UPhysicalMaterial* MappedPM = PhysicalMaterials.FindRef(Surface);

                    const FV3DSimulatorFootstepBinding* Binding = Registry->AudioDefaults.Footsteps.FindByPredicate(
                        [&SurfaceLower, &PmKey, &BareKey, MappedPM](const FV3DSimulatorFootstepBinding& Candidate)
                        {
                            if (Candidate.PhysicalMaterial.IsNull()) return false;
                            if (IsValid(MappedPM) && Candidate.PhysicalMaterial.Get() == MappedPM) return true;
                            const FString AssetLower = Candidate.PhysicalMaterial.GetAssetName().ToLower();
                            return AssetLower == SurfaceLower
                                || AssetLower == PmKey
                                || AssetLower == BareKey
                                || AssetLower.EndsWith(TEXT("_") + BareKey);
                        });
                    if (Binding)
                    {
                        TArray<USoundBase*, TInlineAllocator<16>> ReadySounds;
                        for (const auto& Cand : Binding->Sounds)
                        {
                            if (Cand.IsNull()) continue;
                            USoundBase* Loaded = Cand.Get();
                            if (!IsValid(Loaded)) Loaded = Cand.LoadSynchronous();
                            if (IsValid(Loaded)) ReadySounds.AddUnique(Loaded);
                        }
                        if (!ReadySounds.IsEmpty())
                        {
                            int32 ChosenIdx = FMath::RandHelper(ReadySounds.Num());
                            if (ReadySounds.Num() > 1)
                            {
                                if (const int32* PrevIdx = LastSoundIndex.Find(Surface); PrevIdx && *PrevIdx == ChosenIdx)
                                {
                                    ChosenIdx = (ChosenIdx + 1) % ReadySounds.Num();
                                }
                            }
                            LastSoundIndex.Add(Surface, ChosenIdx);
                            UPhysicalMaterial* BindingPM = Binding->PhysicalMaterial.Get();
                            if (!IsValid(BindingPM) && !Binding->PhysicalMaterial.IsNull())
                            {
                                BindingPM = Binding->PhysicalMaterial.LoadSynchronous();
                            }
                            const float ClampedVol = FMath::Clamp(VolumeScale, 0.0f, 1.0f);
                            Env->PlayFootstepSound(ReadySounds[ChosenIdx], Location, ClampedVol, Binding->bLoop && bAllowLoopTracking, Emitter, BindingPM);
                            return true;
                        }
                    }
                }
            }
        }
        if (bAllowLoopTracking)
        {
            V3DSoundPlayback::RefreshFootstep(FootstepLoops, this, Emitter, FString(), Location);
        }
        return false;
    }

    // Resolve weather footstep override (Snow > Rain/Wet > Default).
    const TArray<FString>* ActiveSoundsList = &Definition->Sounds;
    float ActiveVolume = Definition->Volume;
    float ActivePitchMin = Definition->PitchMin;
    float ActivePitchMax = Definition->PitchMax;
    bool bActiveLoop = Definition->bLoop;
    FName VariantKey = Surface;

    if (!Definition->WeatherOverrides.IsEmpty())
    {
        const FV3DFootstepVariant* ChosenVariant = nullptr;
        FName ChosenEnvName = NAME_None;

        if (UWorld* World = GetWorld())
        {
            // Active weather preset (Rain / Snow / Custom weather preset name).
            if (!ChosenVariant)
            {
                if (UGameInstance* GI = World->GetGameInstance())
                {
                    if (const UWeatherSubsystem* WeatherSub = GI->GetSubsystem<UWeatherSubsystem>())
                    {
                        if (WeatherSub->IsWeatherActive() && WeatherSub->GetCurrentWeatherIntensity() > 0.05f)
                        {
                            const FString Preset = WeatherSub->GetCurrentWeatherPreset();
                            if (const FV3DFootstepVariant* ExactPreset = Definition->WeatherOverrides.Find(FName(*Preset)))
                            {
                                ChosenVariant = ExactPreset;
                                ChosenEnvName = FName(*Preset);
                            }
                            else if (Preset.Equals(TEXT("snow"), ESearchCase::IgnoreCase))
                            {
                                ChosenVariant = Definition->WeatherOverrides.Find(FName(TEXT("Snow")));
                                ChosenEnvName = FName(TEXT("Snow"));
                            }
                            else if (Preset.Equals(TEXT("rain"), ESearchCase::IgnoreCase)
                                || Preset.Equals(TEXT("storm"), ESearchCase::IgnoreCase)
                                || Preset.Equals(TEXT("drizzle"), ESearchCase::IgnoreCase))
                            {
                                ChosenVariant = Definition->WeatherOverrides.Find(FName(TEXT("Rain")));
                                if (!ChosenVariant) ChosenVariant = Definition->WeatherOverrides.Find(FName(TEXT("Wet")));
                                ChosenEnvName = FName(TEXT("Rain"));
                            }
                        }
                    }
                }
            }
        }

        if (ChosenVariant && !ChosenVariant->Sounds.IsEmpty())
        {
            ActiveSoundsList = &ChosenVariant->Sounds;
            ActiveVolume = ChosenVariant->Volume;
            ActivePitchMin = ChosenVariant->PitchMin;
            ActivePitchMax = ChosenVariant->PitchMax;
            bActiveLoop = ChosenVariant->bLoop;
            VariantKey = FName(*(Surface.ToString() + TEXT(".") + ChosenEnvName.ToString()));
        }
    }

    const float EffectiveVolume = ActiveVolume * FMath::Clamp(VolumeScale, 0.0f, 1.0f);
    if (bAllowLoopTracking)
    {
        const FString LoopKey = bActiveLoop && EffectiveVolume > 0.0f ? VariantKey.ToString() : FString();
        const uint64 PreviousGeneration = Generation;
        if (V3DSoundPlayback::RefreshFootstep(FootstepLoops, this, Emitter, LoopKey, Location)
            || PreviousGeneration != Generation) return true;
    }
    if (EffectiveVolume <= 0.01f) return true;

    TArray<int32, TInlineAllocator<16>> Ready;
    for (int32 Index = 0; Index < ActiveSoundsList->Num(); ++Index)
        if (PcmCache.Contains((*ActiveSoundsList)[Index])) Ready.Add(Index);
    if (Ready.IsEmpty()) return true; // Never replay a stale step after I/O finishes.

    const int32* Previous = LastSoundIndex.Find(VariantKey);
    if (Ready.Num() > 1 && Previous) Ready.Remove(*Previous);
    const int32 Index = Ready[FMath::RandHelper(Ready.Num())];
    LastSoundIndex.Add(VariantKey, Index);
    const FV3DPcmPtr Pcm = PcmCache.FindChecked((*ActiveSoundsList)[Index]);

    ActiveSounds.RemoveAll([](const TObjectPtr<UAudioComponent>& Component) { return !IsValid(Component.Get()) || !Component->IsPlaying(); });
#if PLATFORM_ANDROID || PLATFORM_IOS
    if (ActiveSounds.Num() >= 8) return true;
#else
    if (ActiveSounds.Num() >= 16) return true;
#endif

    const bool bShouldLoop = bActiveLoop && bAllowLoopTracking;
    USoundWaveProcedural* Sound = V3DSoundPlayback::CreatePcm(this, Pcm, bShouldLoop);
    if (!Sound) return true;

    const float Pitch = FMath::FRandRange(ActivePitchMin, ActivePitchMax);
    UAudioComponent* Audio = UGameplayStatics::SpawnSoundAtLocation(this, Sound, Location,
        FRotator::ZeroRotator, EffectiveVolume, Pitch, 0.0f, Attenuation, nullptr, true);
    if (IsValid(Audio))
    {
        ActiveSounds.Add(Audio);
        if (UWorld* AudioWorld = GetWorld(); IsValid(AudioWorld))
        {
            if (auto* Environment = AudioWorld->GetSubsystem<UWorldEnvironmentSubsystem>()) Environment->ApplySpatialAudio(Audio);
        }
        if (bShouldLoop)
        {
            V3DSoundPlayback::TrackFootstep(FootstepLoops, this, Emitter, VariantKey.ToString(), Audio, Location);
        }
        else
        {
            V3DSoundPlayback::StopOneShot(this, Audio, Sound->Duration, Pitch);
        }
    }
    return true;
}

bool UWorldSurfaceSubsystem::TryPlayTerrainFootstep(
    const FHitResult& Hit,
    UObject* Emitter,
    UMeshComponent* MeshComp,
    UMaterialInterface* HitMaterial)
{
    UStaticMeshComponent* StaticComp = Cast<UStaticMeshComponent>(MeshComp);
    const TArray<FString>* LayerNames = IsValid(StaticComp) ? FindTerrainLayersForHit(Hit, MeshComp, HitMaterial) : nullptr;

    TMap<FName, float> SurfaceWeights;
    TMap<FString, float> RegistryFallbackWeights;

    if (IsValid(StaticComp) && LayerNames && !LayerNames->IsEmpty())
    {
        float LayerWeights[4] = {0.f, 0.f, 0.f, 0.f};
        if (!WorldSurfaceTerrainPrivate::SampleTerrainVertexWeights(Hit, StaticComp, LayerWeights))
        {
            // Fallback to primary terrain layer when vertex color CPU buffers are not retained.
            LayerWeights[0] = 1.0f;
        }

        const int32 LayerCount = FMath::Min(LayerNames->Num(), 4);
        for (int32 LayerIdx = 0; LayerIdx < LayerCount; ++LayerIdx)
        {
            const float Weight = LayerWeights[LayerIdx];
            if (Weight <= 0.02f) continue;

            const FString& RawLayerName = (*LayerNames)[LayerIdx];
            const FName LayerSurface = ResolveTerrainLayerSurface(RawLayerName);
            if (!LayerSurface.IsNone() && Config.FootstepMappings.Contains(LayerSurface))
            {
                SurfaceWeights.FindOrAdd(LayerSurface) += Weight;
            }
            else
            {
                FString CleanKey = RawLayerName;
                if (V3DTerrain::IsTerrainName(CleanKey)) CleanKey = CleanKey.LeftChop(8);
                if (!CleanKey.IsEmpty())
                {
                    RegistryFallbackWeights.FindOrAdd(CleanKey.ToLower()) += Weight;
                }
            }
        }
    }

    // 1. JSON FootstepMappings path (linear volume lerp across active blended terrain textures)
    if (!SurfaceWeights.IsEmpty())
    {
        TArray<TPair<FName, float>> Ranked;
        Ranked.Reserve(SurfaceWeights.Num());
        float TotalWeight = 0.0f;
        for (const TPair<FName, float>& Pair : SurfaceWeights)
        {
            Ranked.Add(Pair);
            TotalWeight += Pair.Value;
        }
        Ranked.Sort([](const TPair<FName, float>& A, const TPair<FName, float>& B)
        {
            return A.Value > B.Value;
        });

        if (Ranked.Num() == 1 || TotalWeight <= KINDA_SMALL_NUMBER
            || Ranked[1].Value < 0.05f * TotalWeight)
        {
            return PlaySurfaceFootstep(Ranked[0].Key, Hit.ImpactPoint, Emitter, 1.0f, true);
        }

        float ActiveSum = 0.0f;
        int32 ActiveCount = 0;
        for (const TPair<FName, float>& Entry : Ranked)
        {
            if (ActiveCount > 0 && Entry.Value < 0.05f * TotalWeight) break;
            ActiveSum += Entry.Value;
            ++ActiveCount;
        }
        bool bAnyPlayed = false;
        for (int32 i = 0; i < ActiveCount; ++i)
        {
            const float LerpVol = FMath::Clamp(Ranked[i].Value / FMath::Max(ActiveSum, KINDA_SMALL_NUMBER), 0.0f, 1.0f);
            bAnyPlayed |= PlaySurfaceFootstep(Ranked[i].Key, Hit.ImpactPoint, Emitter, LerpVol, i == 0);
        }
        return bAnyPlayed;
    }

    // 2. AssetRegistry AudioDefaults.Footsteps fallback (built-in Terrain -> PM_Terrain and PM_<Layer> assets)
    UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    UWorld* World = GetWorld();
    UWorldEnvironmentSubsystem* Env = IsValid(World) ? World->GetSubsystem<UWorldEnvironmentSubsystem>() : nullptr;
    if (IsValid(Registry) && IsValid(Env))
    {
        struct FRegLayerMatch { const FV3DSimulatorFootstepBinding* Binding; float Weight; };
        TArray<FRegLayerMatch> Matches;
        float TotalWeight = 0.0f;

        auto PlayBindingList = [&](const TArray<FRegLayerMatch>& List, float SumWeight) -> bool
        {
            if (List.IsEmpty() || SumWeight <= KINDA_SMALL_NUMBER) return false;
            bool bAnyPlayed = false;
            for (int32 i = 0; i < List.Num(); ++i)
            {
                const float LerpVol = FMath::Clamp(List[i].Weight / SumWeight, 0.0f, 1.0f);
                if (i > 0 && LerpVol < 0.05f) break;
                TArray<USoundBase*, TInlineAllocator<16>> ReadySounds;
                for (const auto& Cand : List[i].Binding->Sounds)
                {
                    if (Cand.IsNull()) continue;
                    USoundBase* LoadedSound = Cand.Get();
                    if (!IsValid(LoadedSound)) LoadedSound = Cand.LoadSynchronous();
                    if (IsValid(LoadedSound)) ReadySounds.AddUnique(LoadedSound);
                }
                if (!ReadySounds.IsEmpty())
                {
                    USoundBase* Chosen = ReadySounds[FMath::RandHelper(ReadySounds.Num())];
                    UPhysicalMaterial* BindingPM = List[i].Binding->PhysicalMaterial.Get();
                    if (!IsValid(BindingPM) && !List[i].Binding->PhysicalMaterial.IsNull())
                    {
                        BindingPM = List[i].Binding->PhysicalMaterial.LoadSynchronous();
                    }
                    Env->PlayFootstepSound(Chosen, Hit.ImpactPoint, LerpVol, List[i].Binding->bLoop && (i == 0), Emitter, BindingPM);
                    bAnyPlayed = true;
                }
            }
            return bAnyPlayed;
        };

        for (const TPair<FString, float>& Pair : RegistryFallbackWeights)
        {
            const FString PmKey = TEXT("pm_") + Pair.Key;
            const FV3DSimulatorFootstepBinding* Found = Registry->AudioDefaults.Footsteps.FindByPredicate(
                [&Pair, &PmKey](const FV3DSimulatorFootstepBinding& Candidate)
                {
                    if (Candidate.PhysicalMaterial.IsNull()) return false;
                    const FString AssetName = Candidate.PhysicalMaterial.GetAssetName().ToLower();
                    return AssetName == Pair.Key || AssetName == PmKey || AssetName.EndsWith(TEXT("_") + Pair.Key);
                });
            if (Found)
            {
                Matches.Add({ Found, Pair.Value });
                TotalWeight += Pair.Value;
            }
        }
        if (!Matches.IsEmpty())
        {
            Matches.Sort([](const FRegLayerMatch& A, const FRegLayerMatch& B) { return A.Weight > B.Weight; });
            if (PlayBindingList(Matches, TotalWeight)) return true;
        }

        // Direct fallback for built-in "Terrain" physical material (Unreal asset "PM_Terrain")
        const UPhysicalMaterial* BuiltinTerrainPM = PhysicalMaterials.FindRef(FName(TEXT("Terrain")));
        const FV3DSimulatorFootstepBinding* TerrainBinding = Registry->AudioDefaults.Footsteps.FindByPredicate(
            [BuiltinTerrainPM](const FV3DSimulatorFootstepBinding& Candidate)
            {
                if (Candidate.PhysicalMaterial.IsNull()) return false;
                if (IsValid(BuiltinTerrainPM))
                {
                    if (Candidate.PhysicalMaterial.Get() == BuiltinTerrainPM) return true;
                    if (Candidate.PhysicalMaterial.GetAssetName().Equals(BuiltinTerrainPM->GetName(), ESearchCase::IgnoreCase)) return true;
                }
                const FString AssetName = Candidate.PhysicalMaterial.GetAssetName().ToLower();
                return AssetName == TEXT("pm_terrain") || AssetName == TEXT("terrain");
            });
        if (TerrainBinding)
        {
            TArray<FRegLayerMatch> Single;
            Single.Add({ TerrainBinding, 1.0f });
            if (PlayBindingList(Single, 1.0f)) return true;
        }
    }

    return false;
}

FName UWorldSurfaceSubsystem::ResolveHitSurface(
    const FHitResult& Hit,
    UMeshComponent*& OutMeshComp,
    UMaterialInterface*& OutHitMaterial,
    int32& OutHitSection) const
{
    OutMeshComp = nullptr;
    OutHitMaterial = nullptr;
    OutHitSection = INDEX_NONE;

    UPrimitiveComponent* Component = Hit.GetComponent();
    OutMeshComp = Cast<UMeshComponent>(Component);
    // Custom shape colliders (UBoxComponent / UCapsuleComponent / USphereComponent) on AStaticActor
    // have no materials of their own; resolve their sibling mesh component as fallback context.
    if (!IsValid(OutMeshComp) && IsValid(Component))
    {
        if (const AActor* HitOwner = Component->GetOwner(); IsValid(HitOwner))
        {
            OutMeshComp = HitOwner->FindComponentByClass<UMeshComponent>();
        }
    }
    int32 ResolvedMaterialSlotIndex = INDEX_NONE;
    if (IsValid(Component))
    {
        if (Hit.FaceIndex != INDEX_NONE)
        {
            int32 SectionIdx = INDEX_NONE;
            OutHitMaterial = Component->GetMaterialFromCollisionFaceIndex(Hit.FaceIndex, SectionIdx);
            if (SectionIdx != INDEX_NONE)
            {
                ResolvedMaterialSlotIndex = SectionIdx;
                if (const UStaticMeshComponent* StaticComp = Cast<UStaticMeshComponent>(Component))
                {
                    if (const UStaticMesh* StaticMesh = StaticComp->GetStaticMesh(); IsValid(StaticMesh))
                    {
                        if (const FStaticMeshRenderData* RD = StaticMesh->GetRenderData(); RD && !RD->LODResources.IsEmpty())
                        {
                            const FStaticMeshLODResources& LOD0 = RD->LODResources[0];
                            if (LOD0.Sections.IsValidIndex(SectionIdx))
                            {
                                ResolvedMaterialSlotIndex = LOD0.Sections[SectionIdx].MaterialIndex;
                            }
                        }
                    }
                }
            }
            OutHitSection = ResolvedMaterialSlotIndex;
        }
        if (!IsValid(OutHitMaterial) && IsValid(OutMeshComp) && OutMeshComp->GetNumMaterials() == 1)
        {
            OutHitMaterial = OutMeshComp->GetMaterial(0);
            OutHitSection = 0;
            ResolvedMaterialSlotIndex = 0;
        }
    }

    auto TryResolvePhysMatName = [this](const UPhysicalMaterial* PM) -> FName
    {
        if (!IsValid(PM) || (GEngine && PM == GEngine->DefaultPhysMaterial)) return NAME_None;
        const FName Direct = FindSurface(PM);
        if (!Direct.IsNone()) return Direct;
        FString Lookup = PM->GetName();
        if (Lookup.StartsWith(TEXT("PM_"), ESearchCase::IgnoreCase))
        {
            Lookup.RightChopInline(3);
        }
        const FName LookupName(*Lookup);
        if (Config.PhysicalMaterials.Contains(LookupName)
            || Config.FootstepMappings.Contains(LookupName)
            || PhysicalMaterials.Contains(LookupName))
        {
            return LookupName;
        }
        return Lookup.IsEmpty() ? NAME_None : LookupName;
    };

    auto TryResolveMaterialName = [this](const FString& RawName) -> FName
    {
        if (RawName.IsEmpty()) return NAME_None;
        FName Resolved = Config.ResolveMaterial(RawName);
        if (Resolved.IsNone() || Resolved == Config.DefaultPhysicalMaterial)
        {
            const FString SourceName = FV3DWorldSurfaceConfig::SourceMaterialName(RawName);
            const FString NormName = FV3DMaterialAssetReferences::NormalizeMaterialName(SourceName);
            if (!NormName.IsEmpty())
            {
                const FName NormResolved = Config.ResolveMaterial(NormName);
                if (!NormResolved.IsNone() && NormResolved != Config.DefaultPhysicalMaterial)
                {
                    Resolved = NormResolved;
                }
            }
        }
        return (Resolved != Config.DefaultPhysicalMaterial) ? Resolved : NAME_None;
    };

    FName Surface = NAME_None;
    // 1. Direct O(1) lookup for V3D_Surface MIDs / materials mapped in ApplyToMesh.
    if (IsValid(OutHitMaterial))
    {
        if (const FName* CachedSurface = SurfaceByMaterial.Find(TWeakObjectPtr<const UMaterialInterface>(OutHitMaterial)))
        {
            Surface = *CachedSurface;
        }
    }
    // 2. Hit face material's assigned UPhysicalMaterial.
    if (Surface.IsNone() && IsValid(OutHitMaterial))
    {
        Surface = TryResolvePhysMatName(OutHitMaterial->GetPhysicalMaterial());
    }
    // 3. Exact hit MaterialSlotName (using the true MaterialIndex resolved from LOD0 section).
    if (Surface.IsNone() && IsValid(OutMeshComp) && ResolvedMaterialSlotIndex != INDEX_NONE)
    {
        const TArray<FName> Slots = OutMeshComp->GetMaterialSlotNames();
        if (Slots.IsValidIndex(ResolvedMaterialSlotIndex))
        {
            Surface = TryResolveMaterialName(Slots[ResolvedMaterialSlotIndex].ToString());
        }
    }
    // 4. Chaos Hit.PhysMaterial (authoritative for simple/custom colliders and uniform meshes).
    if (Surface.IsNone())
    {
        Surface = TryResolvePhysMatName(Hit.PhysMaterial.Get());
    }
    // 5. Fallback to hit material name or slot 0 when FaceIndex was unavailable.
    if (Surface.IsNone() && IsValid(OutHitMaterial))
    {
        Surface = TryResolveMaterialName(OutHitMaterial->GetName());
    }
    if (Surface.IsNone() && !IsValid(OutHitMaterial) && IsValid(OutMeshComp) && OutMeshComp->GetNumMaterials() > 0)
    {
        OutHitMaterial = OutMeshComp->GetMaterial(0);
        OutHitSection = 0;
        if (IsValid(OutHitMaterial))
        {
            if (const FName* CachedSurface = SurfaceByMaterial.Find(TWeakObjectPtr<const UMaterialInterface>(OutHitMaterial)))
            {
                Surface = *CachedSurface;
            }
            if (Surface.IsNone()) Surface = TryResolvePhysMatName(OutHitMaterial->GetPhysicalMaterial());
            if (Surface.IsNone())
            {
                const TArray<FName> Slots = OutMeshComp->GetMaterialSlotNames();
                if (Slots.IsValidIndex(0)) Surface = TryResolveMaterialName(Slots[0].ToString());
            }
        }
    }
    return Surface;
}

void UWorldSurfaceSubsystem::ResolveHitPhysicalMaterial(
    const FHitResult& Hit,
    FString& OutPhysMatName,
    TArray<FString>& OutTags) const
{
    OutPhysMatName.Reset();
    OutTags.Reset();
    if (!Hit.bBlockingHit) return;

    UMeshComponent* MeshComp = nullptr;
    UMaterialInterface* HitMaterial = nullptr;
    int32 HitSection = INDEX_NONE;
    const FName Surface = ResolveHitSurface(Hit, MeshComp, HitMaterial, HitSection);

    if (!Surface.IsNone())
    {
        OutPhysMatName = Surface.ToString();
        if (const FV3DSurfaceDefinition* Def = Config.PhysicalMaterials.Find(Surface))
        {
            OutTags = Def->Tags;
        }
        return;
    }

    const UPhysicalMaterial* FallbackPM = Hit.PhysMaterial.Get();
    if (!IsValid(FallbackPM) && IsValid(HitMaterial))
    {
        FallbackPM = HitMaterial->GetPhysicalMaterial();
    }
    if (IsValid(FallbackPM))
    {
        OutPhysMatName = FallbackPM->GetName();
        FString Lookup = OutPhysMatName;
        if (Lookup.StartsWith(TEXT("PM_"), ESearchCase::IgnoreCase))
        {
            Lookup.RightChopInline(3);
        }
        if (const FV3DSurfaceDefinition* Def = Config.PhysicalMaterials.Find(FName(*Lookup)))
        {
            OutTags = Def->Tags;
        }
    }
}

bool UWorldSurfaceSubsystem::PlayFootstep(const FHitResult& Hit, UObject* Emitter)
{
    check(IsInGameThread());
    UWorld* World = GetWorld();
    if (!Hit.bBlockingHit || !IsValid(World) || World->bIsTearingDown || World->IsPaused()
        || World->GetNetMode() == NM_DedicatedServer) return false;

    UMeshComponent* MeshComp = nullptr;
    UMaterialInterface* HitMaterial = nullptr;
    int32 HitSection = INDEX_NONE;
    FName Surface = ResolveHitSurface(Hit, MeshComp, HitMaterial, HitSection);

    // Gate terrain footsteps strictly on the hit face's own material/slot/surface.
    // Never treat component-level TerrainAssetByComponent membership as a terrain hit,
    // because multi-material world chunks share one component across terrain and buildings/roads.
    bool bHitSlotIsTerrainPalette = false;
    if (IsValid(MeshComp) && HitSection != INDEX_NONE)
    {
        const TArray<FName> Slots = MeshComp->GetMaterialSlotNames();
        if (Slots.IsValidIndex(HitSection))
        {
            bHitSlotIsTerrainPalette = FV3DWorldSurfaceConfig::SourceMaterialName(Slots[HitSection].ToString())
                .Equals(TEXT("V3D.TerrainPalette"), ESearchCase::IgnoreCase);
        }
    }
    const UPhysicalMaterial* HitMatPhys = IsValid(HitMaterial) ? HitMaterial->GetPhysicalMaterial() : nullptr;
    const bool bSurfaceIsExplicitNonTerrain = !Surface.IsNone()
        && !Surface.ToString().Contains(TEXT("Terrain"), ESearchCase::IgnoreCase);
    const bool bIsTerrainHit = WorldSurfaceTerrainPrivate::IsTerrainPaletteMaterial(HitMaterial)
        || bHitSlotIsTerrainPalette
        || (!Surface.IsNone() && Surface.ToString().Contains(TEXT("Terrain"), ESearchCase::IgnoreCase))
        || (!bSurfaceIsExplicitNonTerrain
            && ((IsValid(HitMatPhys) && HitMatPhys->GetName().Contains(TEXT("Terrain"), ESearchCase::IgnoreCase))
                || (Hit.PhysMaterial.IsValid() && Hit.PhysMaterial->GetName().Contains(TEXT("Terrain"), ESearchCase::IgnoreCase))));

    if (bIsTerrainHit && TryPlayTerrainFootstep(Hit, Emitter, MeshComp, HitMaterial))
    {
        return true;
    }

    if (Surface.IsNone()) Surface = Config.DefaultPhysicalMaterial;
    return PlaySurfaceFootstep(Surface, Hit.ImpactPoint, Emitter, 1.0f, true);
}
