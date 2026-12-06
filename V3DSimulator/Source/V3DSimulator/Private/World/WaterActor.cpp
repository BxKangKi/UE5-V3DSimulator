// Copyright © 2025 BxKangKi. Licensed under the MIT License.
// Copyright © 2025 Epic Games, Inc. All rights reserved.

/**
 * @file WaterActor.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "World/WaterActor.h"
#include "Engine/Texture.h"
#include "World/PhysicalMaterialProfile.h"
#include "Materials/Material.h"
#include "World/WaterExclusionBoxComponent.h"
#include "World/WaterQuerySubsystem.h"
#include "World/BuoyancyComponent.h"
#include "System/V3DSimulatorGameInstance.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/V3DStreamingPolicy.h"
#include "Character/CharacterController.h"
#include "Interface/WaterInteract.h"
#include "Components/BoxComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Components/DecalComponent.h"
#include "Engine/Texture2D.h"
#include "System/GameManagerSubSystem.h"
#include "Setting/GameSettings.h"
#include "Components/PostProcessComponent.h"
#include "World/UnderwaterShaftOcclusionComponent.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "Weather/WeatherSubsystem.h"
#include "Components/ActorComponent.h"
#include "Engine/World.h"

namespace WaterActorParamNames
{
    FORCEINLINE const FName& Param_DistortionIntensity() { static const FName Name(TEXT("DistortionIntensity")); return Name; }
    FORCEINLINE const FName& Param_ShaftColor() { static const FName Name(TEXT("ShaftColor")); return Name; }
    FORCEINLINE const FName& Param_UWShadowFar() { static const FName Name(TEXT("UWShadowFar")); return Name; }
    FORCEINLINE const FName& Param_UWShadowNear() { static const FName Name(TEXT("UWShadowNear")); return Name; }
    FORCEINLINE const FName& Param_UWShadowNearOrigin() { static const FName Name(TEXT("UWShadowNearOrigin")); return Name; }
    FORCEINLINE const FName& Param_WaterExclusionCount() { static const FName Name(TEXT("WaterExclusionCount")); return Name; }
    FORCEINLINE const FName& Param_WaterLevel() { static const FName Name(TEXT("WaterLevel")); return Name; }
    FORCEINLINE const FName& Param_WeatherFeatureFlags() { static const FName Name(TEXT("WeatherFeatureFlags")); return Name; }
    FORCEINLINE const FName& Param_WeatherRainIntensity() { static const FName Name(TEXT("WeatherRainIntensity")); return Name; }
    FORCEINLINE const FName& Param_WeatherRainRipplesEnabled() { static const FName Name(TEXT("WeatherRainRipplesEnabled")); return Name; }
    FORCEINLINE const FName& Param_WeatherSurfaceParams() { static const FName Name(TEXT("WeatherSurfaceParams")); return Name; }
}


namespace
{
    constexpr int32 MaxWaterRenderExclusionBoxes = 8;

    FName MakeIndexedWaterParameterName(const TCHAR* Prefix, const int32 Index)
    {
        return FName(*FString::Printf(TEXT("%s_%d"), Prefix, Index));
    }

    void ApplyPhysicalWaterSurfaceParameters(UMaterialInstanceDynamic* MID)
    {
        if (!IsValid(MID)) return;
        const bool bSingleLayer = MID->GetShadingModels().HasShadingModel(MSM_SingleLayerWater);
        for (const auto& Parameter : V3DPhysicalMaterial::WaterScalars)
        {
            float Current = 0.0f;
            const FName Name(Parameter.Name);
            if (!MID->GetScalarParameterValue(Name, Current)) continue;
            const bool bOpacity = Name == TEXT("Opacity") || Name == TEXT("Water Opacity");
            // Zero opacity is correct for SingleLayerWater's surface/volume mix, but would
            // erase an ordinary translucent custom water material entirely.
            const float Value = bOpacity && !bSingleLayer ? 0.68f : Parameter.Value;
            if (!FMath::IsNearlyEqual(Current, Value, 1.e-7f)) MID->SetScalarParameterValue(Name, Value);
        }
        for (const auto& Parameter : V3DPhysicalMaterial::WaterVectors)
        {
            FLinearColor Current;
            const FName Name(Parameter.Name);
            if (MID->GetVectorParameterValue(Name, Current) && !Current.Equals(Parameter.Value, 1.e-8f))
                MID->SetVectorParameterValue(Name, Parameter.Value);
        }
        // Keep wave motion strictly in smooth pixel-shader normals (WaterSurface.ush),
        // preventing coarse-triangle vertex WPO shaking on large scaled water planes.
        MID->SetScalarParameterValue(TEXT("Far Displacement"), 0.0f);
    }

    void ApplyPhysicalLocalUnderwaterParameters(UMaterialInstanceDynamic* PostProcessMID)
    {
        if (!IsValid(PostProcessMID))
        {
            return;
        }
        PostProcessMID->SetVectorParameterValue(TEXT("Fog Ambient Color"), FLinearColor(0.012f, 0.036f, 0.082f, 1.0f));
        PostProcessMID->SetVectorParameterValue(TEXT("Fog Scatter Color"), FLinearColor(0.012f, 0.036f, 0.082f, 1.0f));
        PostProcessMID->SetVectorParameterValue(TEXT("Band Color"), FLinearColor(0.010f, 0.028f, 0.064f, 1.0f));
        PostProcessMID->SetVectorParameterValue(WaterActorParamNames::Param_ShaftColor(), FLinearColor(0.06f, 0.14f, 0.24f, 1.0f));
        PostProcessMID->SetScalarParameterValue(TEXT("Scattering Aniso"), 0.0f);
        PostProcessMID->SetScalarParameterValue(WaterActorParamNames::Param_DistortionIntensity(), 0.12f);
    }

}

AWaterActor::AWaterActor()
{
    Tags.AddUnique(TEXT("WeatherIgnoreRoof"));
    RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
    Collision = CreateDefaultSubobject<UBoxComponent>(TEXT("Collision"));
    Collision->SetupAttachment(RootComponent);
    Collision->SetRelativeLocation(FVector(0.0f, 0.0f, -1.0f));
    Collision->SetBoxExtent(FVector(1.0f, 1.0f, 1.0f));
    Collision->SetEnableGravity(false);
    Collision->SetVisibility(false);
    // Water containment is evaluated by UWaterQuerySubsystem's parallel OBB/convex detector,
    // avoiding Chaos broadphase/narrowphase overlap overhead on water volumes.
    Collision->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    Collision->SetCollisionResponseToAllChannels(ECR_Ignore);
    Collision->SetGenerateOverlapEvents(false);
    Collision->SetCanEverAffectNavigation(false);

    // Dedicated QueryOnly/ECR_Ignore trigger bounds for local underwater PostProcessComponent.
    // Ignores all physics/overlap channels (zero overlap cost) while letting UE's PostProcess
    // volume containment query work natively from below the water floor up to render distance.
    PostProcessBounds = CreateDefaultSubobject<UBoxComponent>(TEXT("PostProcessBounds"));
    PostProcessBounds->SetupAttachment(RootComponent);
    PostProcessBounds->SetRelativeLocation(FVector(0.0f, 0.0f, -0.5f));
    PostProcessBounds->SetBoxExtent(FVector(1.0f, 1.0f, 1.5f));
    PostProcessBounds->SetEnableGravity(false);
    PostProcessBounds->SetVisibility(false);
    PostProcessBounds->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
    PostProcessBounds->SetCollisionResponseToAllChannels(ECR_Ignore);
    PostProcessBounds->SetGenerateOverlapEvents(false);
    PostProcessBounds->SetCanEverAffectNavigation(false);

    PostProcess = CreateDefaultSubobject<UPostProcessComponent>(TEXT("PostProces"));
    PostProcess->SetupAttachment(PostProcessBounds);
    PostProcess->bUnbound = false;
    PostProcess->bEnabled = true;
    PostProcess->Priority = 10.0f;
    PostProcess->BlendRadius = 5.0f;
    StaticMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("WaterStaticMesh"));
    StaticMesh->SetupAttachment(RootComponent);
    StaticMesh->SetEnableGravity(false);
    StaticMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    StaticMesh->SetGenerateOverlapEvents(false);
    StaticMesh->SetCastShadow(false);
    StaticMesh->SetReceivesDecals(false);
    StaticMesh->bEvaluateWorldPositionOffset = false;
    StaticMesh->SetVisibleInRayTracing(false); // Prevent SingleLayerWater RT self-intersection blocking Lumen reflections.
    StaticMesh->SetRenderCustomDepth(false); // Shaft occlusion uses solid geometry only.
    StaticMesh->SetVisibility(true, true);
    StaticMesh->SetHiddenInGame(false, true);

    // Deferred decal aligned with the water column below Level so caustics are visible from
    // both above water (through translucent M_Water) and underwater, locked to shaft shadows.
    CausticsDecal = CreateDefaultSubobject<UDecalComponent>(TEXT("CausticsDecal"));
    CausticsDecal->SetupAttachment(RootComponent);
    CausticsDecal->SetRelativeRotation(FRotator(-90.0f, 0.0f, 0.0f));
    CausticsDecal->DecalSize = FVector(250.0f, 100.0f, 100.0f);
    CausticsDecal->SortOrder = 2;
    // Disable screen-size culling so large/shallow water volumes never drop caustics at grazing angles;
    // EvaluateCausticsDecal applies its own smooth camera-distance fade.
    CausticsDecal->FadeScreenSize = 0.0f;
    CausticsDecal->DetailMode = DM_Low;
}

void AWaterActor::OnConstruction(const FTransform& Transform)
{
    Super::OnConstruction(Transform);
    if (IsValid(CausticsDecal.Get()) && IsValid(CausticsMaterial.Get())
        && CausticsDecal->GetDecalMaterial() != CausticsMaterial.Get())
    {
        CausticsDecal->SetDecalMaterial(CausticsMaterial);
    }
    SetCurrentLevel();
}

void AWaterActor::BeginPlay()
{
    Super::BeginPlay();

    // Re-assert non-colliding water boxes at runtime as Blueprint subclasses may carry older
    // serialized presets. UWaterQuerySubsystem owns exact OBB/convex enter/exit detection.
    if (IsValid(Collision.Get()))
    {
        Collision->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Collision->SetCollisionResponseToAllChannels(ECR_Ignore);
        Collision->SetGenerateOverlapEvents(false);
        Collision->SetCanEverAffectNavigation(false);
    }
    if (IsValid(PostProcessBounds.Get()))
    {
        PostProcessBounds->SetCollisionEnabled(bGlobalOcean ? ECollisionEnabled::NoCollision : ECollisionEnabled::QueryOnly);
        PostProcessBounds->SetCollisionResponseToAllChannels(ECR_Ignore);
        PostProcessBounds->SetGenerateOverlapEvents(false);
        PostProcessBounds->SetCanEverAffectNavigation(false);
        if (IsValid(PostProcess.Get()) && PostProcess->GetAttachParent() != PostProcessBounds.Get())
        {
            PostProcess->AttachToComponent(PostProcessBounds.Get(), FAttachmentTransformRules::SnapToTargetNotIncludingScale);
        }
    }
    if (IsValid(StaticMesh.Get()))
    {
        StaticMesh->SetRenderCustomDepth(false);
        StaticMesh->SetReceivesDecals(false);
        StaticMesh->bEvaluateWorldPositionOffset = false;
        StaticMesh->SetVisibleInRayTracing(false);
        StaticMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        StaticMesh->SetGenerateOverlapEvents(false);
        StaticMesh->SetVisibility(true, true);
        StaticMesh->SetHiddenInGame(false, true);
    }

    if (UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
    {
        // Empty registry entries must not erase values authored on BP_Water or another derived class.
        if (!bGlobalOcean && !Registry->UnderWaterMaterial.IsNull())
        {
            if (UMaterialInterface* RegistryUnderWater = Registry->UnderWaterMaterial.LoadSynchronous())
            {
                UnderWaterMaterial = RegistryUnderWater;
            }
        }
        if (IsValid(StaticMesh) && !Registry->WaterMesh.IsNull())
        {
            if (UStaticMesh* RegistryWaterMesh = Registry->WaterMesh.LoadSynchronous())
            {
                StaticMesh->SetStaticMesh(RegistryWaterMesh);
            }
        }
        if (!Registry->WaterDecalMaterial.IsNull())
        {
            if (UMaterialInterface* RegistryCaustics = Registry->ResolveWaterDecalMaterial())
            {
                CausticsMaterial = RegistryCaustics;
            }
        }
    }

    if (!IsValid(StaticMesh.Get()) || !IsValid(StaticMesh->GetStaticMesh()))
    {
        UE_LOG(LogTemp, Warning,
            TEXT("Water actor has no render mesh. Configure AssetRegistry.WaterMesh or a derived WaterActor class."));
    }

    if (UWaterQuerySubsystem* WaterQuery = UWaterQuerySubsystem::Get(this))
    {
        WaterQuery->RegisterWaterActor(this);
    }
    SetCurrentLevel();
    if (!bGlobalOcean)
    {
        bAuthoredPostProcessEnabled = true;
        if (IsValid(PostProcess.Get()))
        {
            PostProcess->bUnbound = false;
            PostProcess->Priority = 10.0f;
            PostProcess->bEnabled = true;
        }
    }
    EnsureWaterMaterialInstances();
    ApplyWaterExclusionRenderParameters();
    // The global ocean no longer owns an underwater PP material. WorldEnvManager's single
    // unbound underwater MID receives WaterLevel from the current ocean data.
    LocalPostProcessMaterial = !bGlobalOcean && IsValid(UnderWaterMaterial)
        ? UMaterialInstanceDynamic::Create(UnderWaterMaterial, this)
        : nullptr;
    if (IsValid(LocalPostProcessMaterial) && IsValid(PostProcess.Get()))
    {
        PostProcess->AddOrUpdateBlendable(LocalPostProcessMaterial, 1.0f);
        LocalPostProcessMaterial->SetScalarParameterValue(FName("WaterLevel"), Level);
        ApplyPhysicalLocalUnderwaterParameters(LocalPostProcessMaterial);
        if (UUnderwaterShaftOcclusionComponent* ShaftComp = UUnderwaterShaftOcclusionComponent::FindInWorld(this))
        {
            ShaftComp->RegisterExtraTargetMaterial(LocalPostProcessMaterial);
        }
    }

    // Ensure water raindrop ripples start at 0 unless rain is actively falling (MPC asset default is 1.0).
    if (UWorld* World = GetWorld())
    {
        bool bActivelyRaining = false;
        if (const UGameInstance* GI = World->GetGameInstance())
        {
            if (const UWeatherSubsystem* WeatherSub = GI->GetSubsystem<UWeatherSubsystem>())
            {
                bActivelyRaining = WeatherSub->IsWeatherActive()
                    && WeatherSub->GetCurrentWeatherPreset().Equals(TEXT("rain"), ESearchCase::IgnoreCase)
                    && WeatherSub->GetCurrentWeatherIntensity() > 0.001f;
            }
        }
        if (!bActivelyRaining)
        {
            const UV3DSimulatorAssetRegistry* MPCRegistry =
                UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
            if (UMaterialParameterCollection* MPC = MPCRegistry ? MPCRegistry->ResolveShaderLibraryMPC() : nullptr)
            {
                if (UMaterialParameterCollectionInstance* MPCInst = World->GetParameterCollectionInstance(MPC))
                {
                    FLinearColor SurfaceParams(0.f, 0.f, 0.f, 0.f);
                    if (MPCInst->GetVectorParameterValue(WaterActorParamNames::Param_WeatherSurfaceParams(), SurfaceParams))
                    {
                        SurfaceParams.A = 0.0f;
                        MPCInst->SetVectorParameterValue(WaterActorParamNames::Param_WeatherSurfaceParams(), SurfaceParams);
                    }
                    FLinearColor FeatureFlags(1.f, 0.f, 0.f, 0.f);
                    if (MPCInst->GetVectorParameterValue(WaterActorParamNames::Param_WeatherFeatureFlags(), FeatureFlags))
                    {
                        FeatureFlags.G = 0.0f;
                        MPCInst->SetVectorParameterValue(WaterActorParamNames::Param_WeatherFeatureFlags(), FeatureFlags);
                    }
                    MPCInst->SetScalarParameterValue(WaterActorParamNames::Param_WeatherRainRipplesEnabled(), 0.0f);
                    MPCInst->SetScalarParameterValue(WaterActorParamNames::Param_WeatherRainIntensity(), 0.0f);
                }
            }
        }
    }

    EnsureCausticsDecalMaterial();
    SyncCausticsDecalBounds();
}

void AWaterActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    if (UUnderwaterShaftOcclusionComponent* ShaftComp = UUnderwaterShaftOcclusionComponent::FindInWorld(this))
    {
        if (IsValid(CausticsDecalMaterial))
        {
            ShaftComp->UnregisterExtraTargetMaterial(CausticsDecalMaterial);
        }
        if (IsValid(LocalPostProcessMaterial))
        {
            ShaftComp->UnregisterExtraTargetMaterial(LocalPostProcessMaterial);
        }
    }
    CausticsDecalMaterial = nullptr;
    LocalPostProcessMaterial = nullptr;
    if (UWaterQuerySubsystem* WaterQuery = UWaterQuerySubsystem::Get(this))
    {
        WaterQuery->UnregisterWaterActor(this);
    }
    WaterMaterialInstances.Empty();
    Super::EndPlay(EndPlayReason);
}

void AWaterActor::SetGlobalOcean(const bool bInGlobalOcean)
{
    bGlobalOcean = bInGlobalOcean;
    SetCurrentLevel();

    if (UWaterQuerySubsystem* WaterQuery = UWaterQuerySubsystem::Get(this))
    {
        WaterQuery->SetGlobalOceanActor(this, bGlobalOcean);
    }

    // The global ocean is an infinite XY half-space below Level. Its collision box is rendering
    // scaffolding only and must never determine water presence. Local/streamed water actors retain
    // their normal overlap volume behaviour.
    if (IsValid(Collision.Get()))
    {
        Collision->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Collision->SetCollisionResponseToAllChannels(ECR_Ignore);
        Collision->SetGenerateOverlapEvents(false);
    }

    if (IsValid(PostProcessBounds.Get()))
    {
        PostProcessBounds->SetCollisionEnabled(bGlobalOcean ? ECollisionEnabled::NoCollision : ECollisionEnabled::QueryOnly);
        PostProcessBounds->SetCollisionResponseToAllChannels(ECR_Ignore);
        PostProcessBounds->SetGenerateOverlapEvents(false);
    }
    if (IsValid(PostProcess.Get()))
    {
        // Global-ocean underwater rendering is owned exclusively by WorldEnvManager's unbound
        // post process. Local water uses PostProcessBounds (bottom -> +MaxRenderDistanceCm).
        PostProcess->bUnbound = false;
        PostProcess->Priority = 10.0f;
        PostProcess->bEnabled = bGlobalOcean ? false : bAuthoredPostProcessEnabled;
    }

    if (bGlobalOcean && IsValid(CausticsDecalMaterial))
    {
        if (UUnderwaterShaftOcclusionComponent* ShaftComp = UUnderwaterShaftOcclusionComponent::FindInWorld(this))
        {
            ShaftComp->UnregisterExtraTargetMaterial(CausticsDecalMaterial);
        }
        CausticsDecalMaterial = nullptr;
        if (IsValid(CausticsDecal.Get()))
        {
            CausticsDecal->SetDecalMaterial(nullptr);
        }
    }
    EnsureCausticsDecalMaterial();
    SyncCausticsDecalBounds();
}

void AWaterActor::SetGlobalOceanRenderRadius(const float RadiusCm)
{
    if (!bGlobalOcean || !FMath::IsFinite(RadiusCm) || RadiusCm <= KINDA_SMALL_NUMBER)
    {
        return;
    }

    // This radius is visual only. Global-ocean water presence remains an infinite XY half-space
    // resolved from OceanHeightCm, so reducing the mesh footprint never changes buoyancy/swimming.
    const float SafeRadiusCm = FMath::Max(100.0f, RadiusCm);
    if (FMath::IsNearlyEqual(GlobalOceanRenderRadiusCm, SafeRadiusCm, 1.0f))
    {
        return;
    }

    if (!IsValid(StaticMesh.Get()) || !IsValid(StaticMesh->GetStaticMesh()))
    {
        return;
    }

    const FBoxSphereBounds LocalBounds = StaticMesh->GetStaticMesh()->GetBounds();
    const FVector RelativeScale = StaticMesh->GetRelativeScale3D().GetAbs();
    const double BaseHalfExtentX = static_cast<double>(LocalBounds.BoxExtent.X)
        * static_cast<double>(FMath::Max(RelativeScale.X, UE_SMALL_NUMBER));
    const double BaseHalfExtentY = static_cast<double>(LocalBounds.BoxExtent.Y)
        * static_cast<double>(FMath::Max(RelativeScale.Y, UE_SMALL_NUMBER));
    const double BaseHalfExtent = FMath::Min(BaseHalfExtentX, BaseHalfExtentY);
    if (!FMath::IsFinite(BaseHalfExtent) || BaseHalfExtent <= UE_SMALL_NUMBER)
    {
        UE_LOG(LogTemp, Warning,
            TEXT("Global ocean mesh has invalid XY bounds; render-radius sizing skipped. Mesh=%s Bounds=%s"),
            *GetNameSafe(StaticMesh->GetStaticMesh()),
            *LocalBounds.BoxExtent.ToCompactString());
        return;
    }

    // Use one uniform actor scale so the camera-following water surface covers the requested
    // circular view radius and the attached underwater decal also receives a sufficiently deep
    // projection volume. Global-ocean collision/underwater detection are height-based and do not
    // depend on this actor scale, so enlarging Z is visual-only for the global ocean.
    const double RequiredScale = static_cast<double>(SafeRadiusCm) / BaseHalfExtent;
    if (!FMath::IsFinite(RequiredScale) || RequiredScale <= UE_SMALL_NUMBER)
    {
        return;
    }

    FVector NewActorScale = GetActorScale3D();
    NewActorScale.X = RequiredScale;
    NewActorScale.Y = RequiredScale;
    NewActorScale.Z = RequiredScale;

    if (!NewActorScale.Equals(GetActorScale3D(), 0.001))
    {
        SetActorScale3D(NewActorScale);
    }
    GlobalOceanRenderRadiusCm = SafeRadiusCm;

    UE_LOG(LogTemp, Display,
        TEXT("Global ocean visual radius configured. Radius=%.1f m Mesh=%s ActorScaleXYZ=%.3f"),
        SafeRadiusCm / 100.0f,
        *GetNameSafe(StaticMesh->GetStaticMesh()),
        NewActorScale.X);
}

void AWaterActor::WaterTrigger(AActor *OtherActor, bool InWater)
{
    if (!IsValid(this) || IsActorBeingDestroyed() || !IsValid(OtherActor) || OtherActor->IsActorBeingDestroyed())
    {
        return;
    }

    const TWeakObjectPtr<AWaterActor> WeakSelf(this);
    const TWeakObjectPtr<AActor> WeakOther(OtherActor);
    const auto StillAlive = [WeakSelf, WeakOther]()
    {
        const AWaterActor* Self = WeakSelf.Get();
        const AActor* Other = WeakOther.Get();
        return Self && Other && !Self->IsActorBeingDestroyed() && !Other->IsActorBeingDestroyed();
    };

    // WaterInteraction and Buoyancy are intentionally independent switches. Generic swimming /
    // splash state sees an exclusion as dry, while UBuoyancyComponent keeps the underlying water
    // overlap latched and suppresses force per sample. Keeping that overlap latched is important:
    // an object can leave an exclusion box without ever leaving the large ocean overlap and must
    // resume buoyancy immediately without waiting for a new BeginOverlap event.
    const bool bInteractionExcluded = InWater && UWaterExclusionBoxComponent::IsLocationExcluded(
        this, OtherActor->GetActorLocation(), EWaterExclusionFeature::WaterInteraction);
    const bool bInteractionInWater = InWater && !bInteractionExcluded;

    if (IWaterInteract* ActorWaterInteract = Cast<IWaterInteract>(OtherActor))
    {
        if (bInteractionInWater)
        {
            ActorWaterInteract->EnterWater(Level);
        }
        else
        {
            ActorWaterInteract->ExitWater(Level);
        }
    }

    // An interface callback may destroy either actor, or remove sibling components.
    if (!StillAlive()) return;
    TInlineComponentArray<UActorComponent*, 16> Components;
    OtherActor->GetComponents(Components);
    TArray<TWeakObjectPtr<UActorComponent>, TInlineAllocator<16>> Snapshot;
    for (UActorComponent* Component : Components) Snapshot.Add(Component);
    for (const auto& WeakComponent : Snapshot)
    {
        if (!StillAlive()) return;
        UActorComponent* Component = WeakComponent.Get();
        if (!Component || Component->IsBeingDestroyed()) continue;
        if (IWaterInteract* ComponentWaterInteract = Cast<IWaterInteract>(Component))
        {
            // Global-ocean buoyancy is height-driven inside UBuoyancyComponent and must never be
            // latched by a synthetic overlap. Local water keeps overlap state, while exclusions are
            // still applied per buoyancy sample.
            if (bGlobalOcean && Cast<UBuoyancyComponent>(Component))
            {
                continue;
            }

            const bool bComponentInWater = Cast<UBuoyancyComponent>(Component)
                ? InWater
                : bInteractionInWater;
            if (bComponentInWater)
            {
                ComponentWaterInteract->EnterWater(Level);
            }
            else
            {
                ComponentWaterInteract->ExitWater(Level);
            }
        }
    }
}

void AWaterActor::NotifyActorBeginOverlap(AActor* OtherActor)
{
    if (!bGlobalOcean)
    {
        WaterTrigger(OtherActor, true);
    }
}

void AWaterActor::NotifyActorEndOverlap(AActor* OtherActor)
{
    if (!bGlobalOcean)
    {
        WaterTrigger(OtherActor, false);
    }
}

void AWaterActor::SetCurrentLevel()
{
    FVector Location = GetActorLocation();
    Level = Location.Z;
    SyncPostProcessBounds();
    SyncCausticsDecalBounds();
}

void AWaterActor::EnsureCausticsDecalMaterial()
{
    if (!IsValid(CausticsDecal.Get())) return;
    if (bGlobalOcean)
    {
        // Global ocean caustics are managed by AWorldEnvManager's camera-snapped OceanCausticsDecal.
        CausticsDecal->SetVisibility(false, true);
        CausticsDecal->SetHiddenInGame(true, true);
        return;
    }

    const UV3DSimulatorAssetRegistry* Registry =
        UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    UMaterialInterface* RegistryCaustics = Registry ? Registry->ResolveWaterDecalMaterial() : nullptr;
    UMaterialInterface* DesiredBase = IsValid(RegistryCaustics) ? RegistryCaustics : CausticsMaterial.Get();
    if (IsValid(DesiredBase))
    {
        CausticsMaterial = DesiredBase;
    }

    if (IsValid(DesiredBase) && (!IsValid(CausticsDecalMaterial) || CausticsDecalMaterial->Parent != DesiredBase))
    {
        if (IsValid(CausticsDecalMaterial))
        {
            if (UUnderwaterShaftOcclusionComponent* ShaftComp = UUnderwaterShaftOcclusionComponent::FindInWorld(this))
            {
                ShaftComp->UnregisterExtraTargetMaterial(CausticsDecalMaterial);
            }
        }
        CausticsDecalMaterial = UMaterialInstanceDynamic::Create(DesiredBase, this);
        if (IsValid(CausticsDecalMaterial))
        {
            // Default shadow validity to 0 until UnderwaterShaftOcclusion binds live depth cascades,
            // so EvaluateCausticsDecal renders cleanly even before WorldEnvManager finishes spawning.
            CausticsDecalMaterial->SetVectorParameterValue(WaterActorParamNames::Param_UWShadowNearOrigin(), FLinearColor::Transparent);
            if (UTexture2D* FallbackTex = Registry ? Registry->ResolveFallbackWhiteTexture() : nullptr)
            {
                CausticsDecalMaterial->SetTextureParameterValue(WaterActorParamNames::Param_UWShadowNear(), FallbackTex);
                CausticsDecalMaterial->SetTextureParameterValue(WaterActorParamNames::Param_UWShadowFar(), FallbackTex);
            }
        }
    }

    if (const UGameManagerSubSystem* GM = UGameManagerSubSystem::GetSubSystem(this))
    {
        if (const UGameSettings* Settings = GM->GetGameSettings())
        {
            bCausticsAllowedBySettings = Settings->bUnderwaterShafts;
        }
    }
    if (IsValid(CausticsDecalMaterial))
    {
        CausticsDecal->SetDecalMaterial(CausticsDecalMaterial);
        CausticsDecal->FadeScreenSize = 0.0f;
        const bool bShow = bCausticsAllowedBySettings;
        CausticsDecal->SetVisibility(bShow, true);
        CausticsDecal->SetHiddenInGame(!bShow, true);
        CausticsDecalMaterial->SetScalarParameterValue(WaterActorParamNames::Param_WaterLevel(), Level);
        if (UUnderwaterShaftOcclusionComponent* ShaftComp = UUnderwaterShaftOcclusionComponent::FindInWorld(this))
        {
            ShaftComp->RegisterExtraTargetMaterial(CausticsDecalMaterial);
        }
        CausticsDecal->MarkRenderStateDirty();
    }
}

void AWaterActor::SetCausticsEnabled(const bool bInEnabled)
{
    bCausticsAllowedBySettings = bInEnabled;
    if (!IsValid(CausticsDecal.Get())) return;
    const bool bShow = !bGlobalOcean && bCausticsAllowedBySettings && IsValid(CausticsDecalMaterial);
    CausticsDecal->SetVisibility(bShow, true);
    CausticsDecal->SetHiddenInGame(!bShow, true);
}

void AWaterActor::SyncCausticsDecalBounds()
{
    if (!IsValid(CausticsDecal.Get()) || !IsValid(Collision.Get())) return;
    if (bGlobalOcean || !bCausticsAllowedBySettings)
    {
        CausticsDecal->SetVisibility(false, true);
        CausticsDecal->SetHiddenInGame(true, true);
        return;
    }
    // Project downward from slightly above the waterline through the entire water column so
    // caustics reach the pool/river bed even when the water mesh/collision box is thin.
    // Rotated -90 deg pitch maps local +X (DecalSize.X) to world -Z, local +Y to world +Y, local +Z to world +X.
    const FVector ScaledExtent = Collision->GetScaledBoxExtent();
    const FVector ColLoc = Collision->GetComponentLocation();
    const float HalfDepth = FMath::Max(ScaledExtent.Z + 100.0f, 250.0f);
    CausticsDecal->DecalSize = FVector(
        HalfDepth,
        FMath::Max(ScaledExtent.Y, 50.0f),
        FMath::Max(ScaledExtent.X, 50.0f));
    CausticsDecal->FadeScreenSize = 0.0f;
    CausticsDecal->SetWorldLocation(FVector(ColLoc.X, ColLoc.Y, Level - HalfDepth + 50.0));
    CausticsDecal->SetWorldRotation(FRotator(-90.0f, Collision->GetComponentRotation().Yaw, 0.0f));
    CausticsDecal->SetWorldScale3D(FVector::OneVector);
    CausticsDecal->UpdateBounds();
    CausticsDecal->MarkRenderStateDirty();
    if (IsValid(CausticsDecalMaterial))
    {
        CausticsDecalMaterial->SetScalarParameterValue(WaterActorParamNames::Param_WaterLevel(), Level);
    }
}

void AWaterActor::SyncPostProcessBounds()
{
    if (!IsValid(PostProcessBounds.Get()) || !IsValid(Collision.Get()))
    {
        return;
    }

    // Span from below the water bottom up to MaxRenderDistanceCm above the water surface so
    // local underwater PP & above-water caustics stay active across the waterline and at view range.
    const FVector ColRelLoc = Collision->GetRelativeLocation();
    const FRotator ColRelRot = Collision->GetRelativeRotation();
    const FVector ColRelScale = Collision->GetRelativeScale3D();
    const FVector ColExtent = Collision->GetUnscaledBoxExtent();

    const double WorldScaleZ = FMath::Max(
        static_cast<double>(FMath::Abs(Collision->GetComponentScale().Z)),
        0.01);
    const double RenderDistCm = FMath::Clamp(
        static_cast<double>(V3DStreamingPolicy::GetMaxRenderDistanceCm(this)),
        10000.0, 3276800.0);
    constexpr double BelowFloorMarginCm = 100.0;
    const double ExtraTopLocalZ = RenderDistCm / WorldScaleZ;
    const double ExtraBottomLocalZ = BelowFloorMarginCm / WorldScaleZ;

    const FVector PpExtent(
        ColExtent.X,
        ColExtent.Y,
        ColExtent.Z + static_cast<float>((ExtraTopLocalZ + ExtraBottomLocalZ) * 0.5));
    const FVector PpRelLoc(
        ColRelLoc.X,
        ColRelLoc.Y,
        ColRelLoc.Z + static_cast<float>((ExtraTopLocalZ - ExtraBottomLocalZ) * 0.5 * FMath::Max(FMath::Abs(ColRelScale.Z), UE_SMALL_NUMBER)));

    if (!PostProcessBounds->GetRelativeLocation().Equals(PpRelLoc, 1.0e-3f)
        || !PostProcessBounds->GetRelativeRotation().Equals(ColRelRot, 1.0e-3f)
        || !PostProcessBounds->GetRelativeScale3D().Equals(ColRelScale, 1.0e-3f))
    {
        PostProcessBounds->SetRelativeTransform(FTransform(ColRelRot, PpRelLoc, ColRelScale));
    }
    if (!PostProcessBounds->GetUnscaledBoxExtent().Equals(PpExtent, 1.0e-3f))
    {
        PostProcessBounds->SetBoxExtent(PpExtent, false);
    }
}

void AWaterActor::CheckOverlappingWater(AActor *Target)
{
    if (!IsValid(Target) || Target->IsActorBeingDestroyed())
    {
        return;
    }

    // Resolve both local oriented water volumes and the global ocean via the unified OBB/convex query service.
    if (UWaterQuerySubsystem* WaterQuery = UWaterQuerySubsystem::Get(Target))
    {
        FWaterQueryResult Result;
        if (WaterQuery->QueryActorLocation(
                Target,
                EWaterQueryMode::Strict,
                EWaterQueryPurpose::Interaction,
                Result)
            && IsValid(Result.WaterActor))
        {
            Result.WaterActor->WaterTrigger(Target, true);
        }
    }
}

bool AWaterActor::FindGlobalOceanLevel(const UObject* WorldContextObject, float& OutLevel)
{
    if (UWaterQuerySubsystem* WaterQuery = UWaterQuerySubsystem::Get(WorldContextObject))
    {
        return WaterQuery->GetGlobalOceanLevel(OutLevel);
    }
    return false;
}

bool AWaterActor::FindWaterLevelAtLocationStrict(const UObject *WorldContextObject, const FVector &WorldLocation, float &OutLevel)
{
    if (UWaterQuerySubsystem* WaterQuery = UWaterQuerySubsystem::Get(WorldContextObject))
    {
        FWaterQueryResult Result;
        if (WaterQuery->QueryWaterAtLocation(
                WorldLocation,
                EWaterQueryMode::Strict,
                EWaterQueryPurpose::Interaction,
                Result))
        {
            OutLevel = Result.SurfaceZ;
            return true;
        }
    }
    return false;
}

bool AWaterActor::FindWaterLevelAtLocation(const UObject *WorldContextObject, const FVector &WorldLocation, float &OutLevel)
{
    if (UWaterQuerySubsystem* WaterQuery = UWaterQuerySubsystem::Get(WorldContextObject))
    {
        FWaterQueryResult Result;
        if (WaterQuery->QueryWaterAtLocation(
                WorldLocation,
                EWaterQueryMode::Relaxed,
                EWaterQueryPurpose::Interaction,
                Result))
        {
            OutLevel = Result.SurfaceZ;
            return true;
        }
    }
    return false;
}

void AWaterActor::EnsureWaterMaterialInstances()
{
    if (!IsValid(StaticMesh.Get()))
    {
        return;
    }

    const int32 MaterialCount = StaticMesh->GetNumMaterials();
    if (MaterialCount <= 0)
    {
        WaterMaterialInstances.Reset();
        return;
    }

    WaterMaterialInstances.SetNum(MaterialCount);
    for (int32 MaterialIndex = 0; MaterialIndex < MaterialCount; ++MaterialIndex)
    {
        UMaterialInterface* SlotMaterial = StaticMesh->GetMaterial(MaterialIndex);
        UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(SlotMaterial);
        if (IsValid(MID) && WaterMaterialInstances[MaterialIndex] == MID) continue;
        // A mesh asset/BP can share a MID between actors. Own a copy before assigning
        // actor-specific water/exclusion parameters; never mutate another water body's MID.
        auto* SourceMID = Cast<UMaterialInstanceDynamic>(SlotMaterial);
        UMaterialInterface* Parent = SourceMID ? SourceMID->Parent.Get() : SlotMaterial;
        MID = IsValid(Parent) ? UMaterialInstanceDynamic::Create(Parent, this) : nullptr;
        if (IsValid(MID))
        {
            if (SourceMID) MID->CopyParameterOverrides(SourceMID);
            ApplyPhysicalWaterSurfaceParameters(MID);
            StaticMesh->SetMaterial(MaterialIndex, MID);
            if (UTexture* CachedRoofTex = LastBoundRoofDepthTex.Get(); IsValid(CachedRoofTex))
            {
                static const FName RoofParamName(TEXT("WeatherRoofDepth"));
                static const FName ShortRoofParamName(TEXT("Roof"));
                MID->SetTextureParameterValue(RoofParamName, CachedRoofTex);
                MID->SetTextureParameterValue(ShortRoofParamName, CachedRoofTex);
            }
        }
        WaterMaterialInstances[MaterialIndex] = MID;
    }
}

void AWaterActor::ApplyWaterExclusionRenderParameters()
{
    EnsureWaterMaterialInstances();

    TArray<FWaterExclusionNativeBox> Boxes;
    UWaterExclusionBoxComponent::GatherNativeBoxes(
        this,
        EWaterExclusionFeature::Rendering,
        Boxes,
        MaxWaterRenderExclusionBoxes);

    for (UMaterialInstanceDynamic* MID : WaterMaterialInstances)
    {
        if (!IsValid(MID))
        {
            continue;
        }

        MID->SetScalarParameterValue(WaterActorParamNames::Param_WaterExclusionCount(), static_cast<float>(Boxes.Num()));
        for (int32 Index = 0; Index < Boxes.Num(); ++Index)
        {
            const FWaterExclusionNativeBox& Box = Boxes[Index];
            const FTransform& Transform = Box.WorldTransform;
            const FVector Scale = Transform.GetScale3D().GetAbs();
            const FVector WorldExtent = Box.LocalExtent * Scale;
            const FQuat Rotation = Transform.GetRotation().GetNormalized();

            MID->SetVectorParameterValue(
                MakeIndexedWaterParameterName(TEXT("WaterExclusionCenter"), Index),
                FLinearColor(Transform.GetLocation().X, Transform.GetLocation().Y, Transform.GetLocation().Z, 1.0f));
            MID->SetVectorParameterValue(
                MakeIndexedWaterParameterName(TEXT("WaterExclusionExtent"), Index),
                FLinearColor(WorldExtent.X, WorldExtent.Y, WorldExtent.Z, 0.0f));
            MID->SetVectorParameterValue(
                MakeIndexedWaterParameterName(TEXT("WaterExclusionRotation"), Index),
                FLinearColor(Rotation.X, Rotation.Y, Rotation.Z, Rotation.W));
        }
    }
}

void AWaterActor::SetDistanceLoadedState(const bool bShouldBeLoaded)
{
    if (bGlobalOcean || bDistanceLoaded == bShouldBeLoaded)
    {
        return;
    }
    bDistanceLoaded = bShouldBeLoaded;

    if (!bDistanceLoaded)
    {
        // Unload visual components and transient MIDs when outside render distance to save GPU/RAM.
        if (IsValid(StaticMesh.Get()))
        {
            StaticMesh->SetVisibility(false, true);
            StaticMesh->SetHiddenInGame(true, true);
        }
        if (IsValid(PostProcess.Get()))
        {
            PostProcess->bEnabled = false;
        }
        if (IsValid(CausticsDecalMaterial))
        {
            if (UUnderwaterShaftOcclusionComponent* ShaftComp = UUnderwaterShaftOcclusionComponent::FindInWorld(this))
            {
                ShaftComp->UnregisterExtraTargetMaterial(CausticsDecalMaterial);
            }
            CausticsDecalMaterial = nullptr;
        }
        if (IsValid(CausticsDecal.Get()))
        {
            CausticsDecal->SetDecalMaterial(nullptr);
            CausticsDecal->SetVisibility(false, true);
            CausticsDecal->SetHiddenInGame(true, true);
        }
        WaterMaterialInstances.Empty();
    }
    else
    {
        // Reload surface mesh, MIDs, exclusion boxes, and caustics decal when entering render range.
        if (IsValid(StaticMesh.Get()))
        {
            StaticMesh->SetVisibility(true, true);
            StaticMesh->SetHiddenInGame(false, true);
        }
        EnsureWaterMaterialInstances();
        ApplyWaterExclusionRenderParameters();
        EnsureCausticsDecalMaterial();
        SyncPostProcessBounds();
        SyncCausticsDecalBounds();
    }
}

void AWaterActor::UpdateUnderwaterPostProcessForView(const FVector& ViewLocation, const bool bExcluded)
{
    if (!IsValid(PostProcess.Get()))
    {
        return;
    }

    if (bGlobalOcean)
    {
        // Global-ocean PP is evaluated by the unified WorldEnvManager material through MPC values.
        PostProcess->bEnabled = false;
        return;
    }

    // Distance-based load/unload with 10% unload hysteresis for non-ocean water actors.
    const double MaxRenderDistCm = FMath::Clamp(
        static_cast<double>(V3DStreamingPolicy::GetMaxRenderDistanceCm(this)),
        10000.0, 3276800.0);
    const double ThresholdCm = bDistanceLoaded ? (MaxRenderDistCm * 1.10) : MaxRenderDistCm;
    const double DistSq = IsValid(Collision.Get())
        ? Collision->Bounds.GetBox().ComputeSquaredDistanceToPoint(ViewLocation)
        : FVector::DistSquared(GetActorLocation(), ViewLocation);
    const bool bShouldLoad = FMath::IsFinite(DistSq) && DistSq <= FMath::Square(ThresholdCm);
    SetDistanceLoadedState(bShouldLoad);

    if (!bDistanceLoaded)
    {
        return;
    }

    SyncPostProcessBounds();
    PostProcess->bUnbound = false;
    PostProcess->Priority = 10.0f;
    PostProcess->bEnabled = bAuthoredPostProcessEnabled && !bExcluded;
}

void AWaterActor::RefreshWaterExclusionRendering(const UObject* WorldContextObject)
{
    UWaterQuerySubsystem* WaterQuery = UWaterQuerySubsystem::Get(WorldContextObject);
    if (!WaterQuery)
    {
        return;
    }

    WaterQuery->RequestExclusionRenderRefresh();
}

void AWaterActor::UpdateLocalViewWaterEffects(const UObject* WorldContextObject, const FVector& ViewLocation)
{
    UWaterQuerySubsystem* WaterQuery = UWaterQuerySubsystem::Get(WorldContextObject);
    if (!WaterQuery || !WaterQuery->HasLocalWaterActors())
    {
        return;
    }

    const bool bSuppressPostProcess = UWaterExclusionBoxComponent::IsLocationExcluded(
        WorldContextObject,
        ViewLocation,
        EWaterExclusionFeature::UnderwaterPostProcess);

    TArray<AWaterActor*> WaterActors;
    WaterQuery->GetRegisteredWaterActors(WaterActors);
    for (AWaterActor* WaterActor : WaterActors)
    {
        if (IsValid(WaterActor) && !WaterActor->IsGlobalOcean())
        {
            WaterActor->UpdateUnderwaterPostProcessForView(ViewLocation, bSuppressPostProcess);
        }
    }
}


void AWaterActor::ApplyWaterInteractorParameters(const FLinearColor PosSlots[4], const FLinearColor VelSlots[4])
{
    EnsureWaterMaterialInstances();
    if (WaterMaterialInstances.IsEmpty()) return;

    static const FName PosNames[4] = {
        TEXT("WaterInteractorPos0"), TEXT("WaterInteractorPos1"),
        TEXT("WaterInteractorPos2"), TEXT("WaterInteractorPos3")
    };
    static const FName VelNames[4] = {
        TEXT("WaterInteractorVel0"), TEXT("WaterInteractorVel1"),
        TEXT("WaterInteractorVel2"), TEXT("WaterInteractorVel3")
    };

    for (UMaterialInstanceDynamic* MID : WaterMaterialInstances)
    {
        if (!IsValid(MID)) continue;
        for (int32 i = 0; i < 4; ++i)
        {
            MID->SetVectorParameterValue(PosNames[i], PosSlots[i]);
            MID->SetVectorParameterValue(VelNames[i], VelSlots[i]);
        }
    }
}

void AWaterActor::ApplyWeatherRoofDepthTexture(UTexture* RoofDepthTex)
{
    UTexture* SafeTex = IsValid(RoofDepthTex) ? RoofDepthTex : nullptr;
    if (LastBoundRoofDepthTex.Get() == SafeTex && !WaterMaterialInstances.IsEmpty())
    {
        return;
    }
    LastBoundRoofDepthTex = SafeTex;
    EnsureWaterMaterialInstances();
    if (WaterMaterialInstances.IsEmpty()) return;

    static const FName RoofParamName(TEXT("WeatherRoofDepth"));
    static const FName ShortRoofParamName(TEXT("Roof"));
    for (UMaterialInstanceDynamic* MID : WaterMaterialInstances)
    {
        if (!IsValid(MID)) continue;
        MID->SetTextureParameterValue(RoofParamName, SafeTex);
        MID->SetTextureParameterValue(ShortRoofParamName, SafeTex);
    }
}
