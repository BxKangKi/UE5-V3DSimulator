#include "World/UnderwaterShaftOcclusionComponent.h"
#include "World/WaterActor.h"
#include "World/WaterQuerySubsystem.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/V3DSimulatorGameInstance.h"
#include "EngineUtils.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "Kismet/GameplayStatics.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Math/OrthoMatrix.h"

namespace
{
    // Resolutions are queried dynamically via Texture2D.GetDimensions in Underwater.ush.
    // 1024+1024 R32F uses 8 MiB VRAM (60% less than 20 MiB); mobile 512+512 uses 2 MiB (60% less than 5 MiB).
#if PLATFORM_ANDROID || PLATFORM_IOS
    constexpr int32 Resolutions[] = {512, 512};
#else
    constexpr int32 Resolutions[] = {1024, 1024};
#endif
    constexpr float Widths[] = {6400.0f, 25600.0f};
    // Offset the orthographic depth capture sunward of the camera so every receiver and
    // occluder has strictly positive SceneDepth (avoids negative-depth / 0-clear diagonal
    // split at dot(Ray, Sun) == 0 on Metal/DX12 SCS_SceneDepth) while staying close enough
    // that occluders retain full silhouette detail.
    constexpr double CaptureSunOffset = 25000.0; // 250 m sunward along ToLight (covers 240 m shafts)
    constexpr double CaptureFarDepth = 60000.0;  // 0 .. 600 m strictly positive ortho depth
    constexpr uint32 FarCascadeCaptureInterval = 240; // Slow periodic refresh; movement/sun rotation recapture immediately.
    const FName TextureNames[] = {TEXT("UWShadowNear"), TEXT("UWShadowFar")};
    const FName OriginNames[] = {TEXT("UWShadowNearOrigin"), TEXT("UWShadowFarOrigin")};
    const FName RightParamName(TEXT("UWShadowRight"));
    const FName ForwardParamName(TEXT("UWShadowForward"));

    void SetShadowTextureParam(UMaterialInstanceDynamic* Material, int32 Index, UTexture* Tex)
    {
        if (!IsValid(Material)) return;
        Material->SetTextureParameterValue(TextureNames[Index], Tex);
    }

    void SetShadowOriginParam(UMaterialInstanceDynamic* Material, int32 Index, const FLinearColor& Value)
    {
        if (!IsValid(Material)) return;
        Material->SetVectorParameterValue(OriginNames[Index], Value);
    }

    void SetShadowBasisParams(UMaterialInstanceDynamic* Material, const FLinearColor& RightVal, const FLinearColor& ForwardVal)
    {
        if (!IsValid(Material)) return;
        Material->SetVectorParameterValue(RightParamName, RightVal);
        Material->SetVectorParameterValue(ForwardParamName, ForwardVal);
    }

    FLinearColor VectorParameter(const FVector& V, float W = 0.0f)
    {
        return FLinearColor(static_cast<float>(V.X), static_cast<float>(V.Y), static_cast<float>(V.Z), W);
    }
}

UUnderwaterShaftOcclusionComponent::UUnderwaterShaftOcclusionComponent()
{
    PrimaryComponentTick.bCanEverTick = true;
    PrimaryComponentTick.bStartWithTickEnabled = false;
    // Camera and skeletal poses must be final before requesting the capture for this view.
    PrimaryComponentTick.TickGroup = TG_PostUpdateWork;
}

void UUnderwaterShaftOcclusionComponent::ResetCachedParameters()
{
    bHasCachedLightBasis = false;
    bHasCachedOrigins[0] = false;
    bHasCachedOrigins[1] = false;
    bHasCapturedOnce[0] = false;
    bHasCapturedOnce[1] = false;
    CaptureFrameCounter = 0;
}

template<typename FnType>
void UUnderwaterShaftOcclusionComponent::ForEachBoundMaterial(FnType&& Fn)
{
    if (IsValid(TargetMaterial))
    {
        Fn(TargetMaterial.Get());
    }
    for (int32 Index = ExtraTargetMaterials.Num() - 1; Index >= 0; --Index)
    {
        if (UMaterialInstanceDynamic* Extra = ExtraTargetMaterials[Index].Get())
        {
            Fn(Extra);
        }
        else
        {
            ExtraTargetMaterials.RemoveAtSwap(Index, 1, EAllowShrinking::No);
        }
    }
}

bool UUnderwaterShaftOcclusionComponent::HasAnyBoundMaterial() const
{
    if (IsValid(TargetMaterial)) return true;
    for (const TWeakObjectPtr<UMaterialInstanceDynamic>& WeakExtra : ExtraTargetMaterials)
    {
        if (WeakExtra.IsValid()) return true;
    }
    return false;
}

void UUnderwaterShaftOcclusionComponent::ApplyFallbackTextures(UMaterialInstanceDynamic* Material)
{
    if (!IsValid(Material)) return;
    if (UTexture2D* SafeFallback = GetFallbackTexture())
    {
        SetShadowTextureParam(Material, 0, SafeFallback);
        SetShadowTextureParam(Material, 1, SafeFallback);
    }
    SetShadowOriginParam(Material, 0, FLinearColor::Transparent);
}

void UUnderwaterShaftOcclusionComponent::RegisterExtraTargetMaterial(UMaterialInstanceDynamic* Material)
{
    check(IsInGameThread());
    if (!IsValid(Material)) return;
    for (const TWeakObjectPtr<UMaterialInstanceDynamic>& Existing : ExtraTargetMaterials)
    {
        if (Existing.Get() == Material) return;
    }
    ExtraTargetMaterials.Add(Material);
    // Immediately push current shadow bindings so newly spawned caustics decals / local water MIDs never sample unbound textures.
    if (bTexturesBound && DepthTargets.Num() == 2 && IsValid(DepthTargets[0]) && IsValid(DepthTargets[1]))
    {
        SetShadowTextureParam(Material, 0, DepthTargets[0]);
        SetShadowTextureParam(Material, 1, DepthTargets[1]);
        if (bHasCachedOrigins[0]) SetShadowOriginParam(Material, 0, LastWrittenOrigins[0]);
        if (bHasCachedOrigins[1]) SetShadowOriginParam(Material, 1, LastWrittenOrigins[1]);
        if (bHasCachedLightBasis)
        {
            SetShadowBasisParams(Material, VectorParameter(LastWrittenRight), VectorParameter(LastWrittenForward));
        }
    }
    else
    {
        ApplyFallbackTextures(Material);
    }
    if (!IsComponentTickEnabled() && IsValid(SunLight) && GetWorld() && GetWorld()->GetNetMode() != NM_DedicatedServer)
    {
        SetComponentTickEnabled(true);
    }
}

void UUnderwaterShaftOcclusionComponent::UnregisterExtraTargetMaterial(UMaterialInstanceDynamic* Material)
{
    check(IsInGameThread());
    if (!Material) return;
    ApplyFallbackTextures(Material);
    ExtraTargetMaterials.RemoveAllSwap([Material](const TWeakObjectPtr<UMaterialInstanceDynamic>& Entry)
    {
        return !Entry.IsValid() || Entry.Get() == Material;
    });
}

UUnderwaterShaftOcclusionComponent* UUnderwaterShaftOcclusionComponent::FindInWorld(const UObject* WorldContextObject)
{
    UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
    if (!IsValid(World)) return nullptr;
    static TWeakObjectPtr<UUnderwaterShaftOcclusionComponent> CachedComp;
    if (UUnderwaterShaftOcclusionComponent* Existing = CachedComp.Get();
        IsValid(Existing) && Existing->GetWorld() == World)
    {
        return Existing;
    }
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        if (UUnderwaterShaftOcclusionComponent* Comp = It->FindComponentByClass<UUnderwaterShaftOcclusionComponent>())
        {
            CachedComp = Comp;
            return Comp;
        }
    }
    return nullptr;
}

void UUnderwaterShaftOcclusionComponent::SetReady(bool bReady)
{
    if (bReady == bLastReadyState && HasAnyBoundMaterial())
    {
        return;
    }
    bLastReadyState = bReady;
    if (!bReady)
    {
        const FLinearColor ZeroParam(0.f, 0.f, 0.f, 0.f);
        ForEachBoundMaterial([&](UMaterialInstanceDynamic* Mat)
        {
            SetShadowOriginParam(Mat, 0, ZeroParam);
            SetShadowOriginParam(Mat, 1, ZeroParam);
            SetShadowBasisParams(Mat, ZeroParam, ZeroParam);
        });
        LastWrittenOrigins[0] = ZeroParam;
        LastWrittenOrigins[1] = ZeroParam;
        bHasCachedOrigins[0] = true;
        bHasCachedOrigins[1] = true;
        bHasCachedLightBasis = false;
    }
}

void UUnderwaterShaftOcclusionComponent::Configure(UMaterialInstanceDynamic* Material,
    UDirectionalLightComponent* Sun, bool bOceanEnabled, float WaterHeight)
{
    check(IsInGameThread());
    if (TargetMaterial != Material)
    {
        bLastReadyState = true; // Force write of Ready=0.0 on the old material if valid.
        SetReady(false);
        ApplyFallbackTextures(TargetMaterial.Get());
        bMaterialBindingsAvailable = false;
        bTexturesBound = false;
        ResetCachedParameters();
        if (IsValid(Material))
        {
            TArray<FMaterialParameterInfo> VectorInfos;
            TArray<FGuid> Ids;
            Material->GetAllVectorParameterInfo(VectorInfos, Ids);
            bMaterialBindingsAvailable = VectorInfos.ContainsByPredicate(
                [](const FMaterialParameterInfo& Info) { return Info.Name == OriginNames[0]; });
            if (!bMaterialBindingsAvailable)
            {
                UE_LOG(LogTemp, Error,
                    TEXT("Underwater shafts: %s has no light-space shadow bindings (UWShadowNearOrigin)."),
                    *GetNameSafe(Material));
            }
        }
    }
    TargetMaterial = Material;
    SunLight = Sun;
    WaterLevel = WaterHeight;
    bOceanCaptureEnabled = bOceanEnabled;
    const bool bHasExtraTargets = ExtraTargetMaterials.ContainsByPredicate(
        [](const TWeakObjectPtr<UMaterialInstanceDynamic>& E) { return E.IsValid(); });
    const bool bEnabled = ((bOceanEnabled && bMaterialBindingsAvailable && IsValid(Material)) || bHasExtraTargets)
        && IsValid(Sun) && FMath::IsFinite(WaterHeight)
        && GetWorld() && GetWorld()->GetNetMode() != NM_DedicatedServer;
    SetComponentTickEnabled(bEnabled);
    if (!bEnabled)
    {
        // Keep DepthTargets rooted in UPROPERTY(Transient) for the component lifetime so
        // in-flight RenderThread/RDG material uniform expressions can never see a GC'd texture
        // (UE-23902 / EXCEPTION_ACCESS_VIOLATION). Simply mark Ready=0 and stop capturing.
        SetReady(false);
    }
}

bool UUnderwaterShaftOcclusionComponent::EnsureResources()
{
    if (Captures.Num() == 2 && DepthTargets.Num() == 2
        && IsValid(Captures[0]) && IsValid(Captures[1])
        && IsValid(DepthTargets[0]) && IsValid(DepthTargets[1]))
    {
        return true;
    }
    ReleaseResources();
    if (!GetOwner() || !GetWorld() || !GetWorld()->Scene) return false;

    Captures.Reserve(2);
    DepthTargets.Reserve(2);

    for (int32 Index = 0; Index < 2; ++Index)
    {
        auto* Target = NewObject<UTextureRenderTarget2D>(this);
        if (!IsValid(Target))
        {
            ReleaseResources();
            return false;
        }
        Target->RenderTargetFormat = RTF_R16f; // Linear cm orthographic depth (R16F matches WeatherSurfaceComponent on Metal/DX12).
        Target->bAutoGenerateMips = false;
        Target->Filter = TF_Nearest; // Compare depths BEFORE interpolation (manual PCF).
        Target->AddressX = TA_Clamp;
        Target->AddressY = TA_Clamp;
        Target->ClearColor = FLinearColor(static_cast<float>(CaptureFarDepth), 0.f, 0.f, 0.f);
        Target->InitCustomFormat(Resolutions[Index], Resolutions[Index], PF_R16F, true);
        Target->UpdateResourceImmediate(true);
        DepthTargets.Add(Target);

        auto* Capture = NewObject<USceneCaptureComponent2D>(GetOwner());
        if (!IsValid(Capture))
        {
            ReleaseResources();
            return false;
        }
        if (AActor* OwnerActor = GetOwner())
        {
            OwnerActor->AddInstanceComponent(Capture);
            if (USceneComponent* Root = OwnerActor->GetRootComponent())
            {
                Capture->SetupAttachment(Root);
            }
        }
        Capture->SetAbsolute(true, true, true);
        Capture->SetVisibility(true);
        Capture->SetHiddenInGame(false);
        Capture->bCaptureEveryFrame = false;
        Capture->bCaptureOnMovement = false;
        Capture->bAlwaysPersistRenderingState = false;
        Capture->ProjectionType = ECameraProjectionMode::Orthographic;
        Capture->OrthoWidth = Widths[Index];
        Capture->bAutoCalculateOrthoPlanes = false;
        Capture->bUpdateOrthoPlanes = false;
        Capture->CustomNearClippingPlane = -1.0f;
        Capture->bUseCustomProjectionMatrix = true;
        // Strictly positive [0, CaptureFarDepth] reversed-Z orthographic frustum anchored
        // CaptureSunOffset sunward of the camera so SCS_SceneDepth never clips or zero-clamps
        // negative depths along the dot(Ray, Sun) == 0 plane.
        Capture->CustomProjectionMatrix = FReversedZOrthoMatrix(
            Widths[Index] * 0.5, Widths[Index] * 0.5, 1.0 / CaptureFarDepth, 0.0);
        Capture->CaptureSource = SCS_SceneDepth;
        // Use independent depth capture (matching WeatherSurfaceComponent) so custom ortho
        // projection + SCS_SceneDepth always rasterizes cleanly across Metal/DX12/Vulkan.
        Capture->bRenderInMainRenderer = false;
        Capture->bMainViewCamera = false;
        Capture->bMainViewResolution = false;
        // DM_Low is mandatory so Unreal never skips this capture component on Low/Medium quality presets.
        Capture->DetailMode = DM_Low;
        Capture->MaxViewDistanceOverride = 0.0f;
        Capture->LODDistanceFactor = 0.001f;
        Capture->PrimitiveRenderMode = ESceneCapturePrimitiveRenderMode::PRM_RenderScenePrimitives;
        Capture->TextureTarget = Target;
        Capture->ShowFlags.SetStaticMeshes(true);
        Capture->ShowFlags.SetInstancedStaticMeshes(true);
        Capture->ShowFlags.SetNaniteMeshes(true);
        Capture->ShowFlags.SetLandscape(true);
        Capture->ShowFlags.SetSkeletalMeshes(true);
        Capture->ShowFlags.SetBSP(true);
        Capture->ShowFlags.SetLOD(false);
        Capture->ShowFlags.SetPostProcessing(false);
        Capture->ShowFlags.SetLighting(false);
        Capture->ShowFlags.SetDynamicShadows(false);
        Capture->ShowFlags.SetLumenGlobalIllumination(false);
        Capture->ShowFlags.SetLumenReflections(false);
        Capture->ShowFlags.SetSkyLighting(false);
        Capture->ShowFlags.SetFog(false);
        Capture->ShowFlags.SetAtmosphere(false);
        Capture->ShowFlags.SetVolumetricFog(false);
        Capture->ShowFlags.SetCloud(false);
        Capture->ShowFlags.SetTranslucency(false);
        Capture->ShowFlags.SetAntiAliasing(false);
        Capture->ShowFlags.SetMotionBlur(false);
        Capture->ShowFlags.SetDecals(false);
        Capture->ShowFlags.SetParticles(false);
        Capture->ShowFlags.SetBloom(false);
        Capture->ShowFlags.SetEyeAdaptation(false);
        Capture->ShowFlags.SetTemporalAA(false);
        Capture->RegisterComponent();
        Capture->Activate(true);
        Capture->MarkRenderStateDirty();
        Captures.Add(Capture);
    }
    bTexturesBound = false;
    ResetCachedParameters();
    return true;
}

void UUnderwaterShaftOcclusionComponent::TickComponent(float DeltaTime, ELevelTick TickType,
    FActorComponentTickFunction* ThisTickFunction)
{
    Super::TickComponent(DeltaTime, TickType, ThisTickFunction);
    const APlayerCameraManager* Camera = UGameplayStatics::GetPlayerCameraManager(this, 0);
    if (!HasAnyBoundMaterial() || !IsValid(SunLight) || !IsValid(Camera)) { SetReady(false); return; }

    const FVector CameraLocation = Camera->GetCameraLocation();
    const FVector ToSun = (-SunLight->GetForwardVector()).GetSafeNormal();

    TArray<AWaterActor*> ActiveWaterActors;
    if (UWaterQuerySubsystem* Water = UWaterQuerySubsystem::Get(this))
    {
        Water->GetRegisteredWaterActors(ActiveWaterActors);
    }

    double EffectiveMaxWaterLevel = bOceanCaptureEnabled ? static_cast<double>(WaterLevel) : -BIG_NUMBER;
    for (AWaterActor* Water : ActiveWaterActors)
    {
        if (IsValid(Water))
        {
            EffectiveMaxWaterLevel = FMath::Max(EffectiveMaxWaterLevel, static_cast<double>(Water->Level));
        }
    }

    if (CameraLocation.ContainsNaN() || ToSun.ContainsNaN() || ToSun.IsNearlyZero()
        || EffectiveMaxWaterLevel <= -0.5 * BIG_NUMBER
        || CameraLocation.Z >= EffectiveMaxWaterLevel + 3000.0 || ToSun.Z <= 0.001f)
    {
        // Stay idle at zero GPU cost without destroying/GC'ing DepthTargets mid-session,
        // preventing UE-23902 / render-thread use-after-free on UWShadowNear.
        SetReady(false);
        return;
    }

    if (!EnsureResources()) { SetReady(false); return; }

    // Align underwater light shafts directly with the actual sun direction in the sky.
    const FVector ToLight = ToSun;
    if (ToLight.ContainsNaN() || ToLight.IsNearlyZero()) { SetReady(false); return; }

    const FQuat Rotation = (-ToLight).ToOrientationQuat();
    const FVector Right = Rotation.GetRightVector();
    const FVector Up = Rotation.GetUpVector();
    const FVector Forward = Rotation.GetForwardVector();
    if (Right.ContainsNaN() || Up.ContainsNaN() || Forward.ContainsNaN()) { SetReady(false); return; }

    ++CaptureFrameCounter;
    if (!bOwnerPrimitivesCached)
    {
        CachedOwnerPrimitives.Reset();
        if (AActor* OwnerActor = GetOwner())
        {
            for (UActorComponent* Comp : OwnerActor->GetComponents())
            {
                if (auto* Prim = Cast<UPrimitiveComponent>(Comp))
                {
                    CachedOwnerPrimitives.Add(Prim);
                }
            }
        }
        bOwnerPrimitivesCached = true;
    }

    constexpr uint32 NearPeriodicInterval = 120;
    bool bCapturedNearThisFrame = false;
    for (int32 Index = 0; Index < 2; ++Index)
    {
        auto* Capture = Captures[Index].Get();
        if (!IsValid(Capture)) continue;
        const double Texel = Widths[Index] / static_cast<double>(Resolutions[Index]);
        // Snap in light space, never to screen pixels. Moving the camera by a fraction of a
        // texel cannot crawl the terrain silhouette across the shadow map.
        const double X = FVector::DotProduct(CameraLocation, Right);
        const double Y = FVector::DotProduct(CameraLocation, Up);
        const FVector Origin = CameraLocation + Right * (FMath::GridSnap(X, Texel) - X)
            + Up * (FMath::GridSnap(Y, Texel) - Y) + ToLight * CaptureSunOffset;

        if (!bTexturesBound && DepthTargets.IsValidIndex(Index) && IsValid(DepthTargets[Index]))
        {
            UTextureRenderTarget2D* TargetRT = DepthTargets[Index].Get();
            ForEachBoundMaterial([&](UMaterialInstanceDynamic* Mat)
            {
                SetShadowTextureParam(Mat, Index, TargetRT);
            });
        }

        // Small camera-relative offsets retain centimetre precision; NearOrigin.A packs ShadowReady=1.0.
        const FLinearColor PackedOrigin = VectorParameter(Origin - CameraLocation, Index == 0 ? 1.0f : 0.0f);
        if (!bHasCachedOrigins[Index] || !PackedOrigin.Equals(LastWrittenOrigins[Index], 1.0e-3f))
        {
            ForEachBoundMaterial([&](UMaterialInstanceDynamic* Mat)
            {
                SetShadowOriginParam(Mat, Index, PackedOrigin);
            });
            LastWrittenOrigins[Index] = PackedOrigin;
            bHasCachedOrigins[Index] = true;
        }

        // Recapture only on warmup, snapped origin movement, sun rotation, or a slow periodic refresh.
        // Stagger steady-state Far recaptures onto frames where Near did not recapture to keep frame times smooth.
        const bool bWarmup = !bHasCapturedOnce[Index];
        const bool bMoved = !Origin.Equals(LastCapturedOrigins[Index], 1.0);
        const bool bRotated = !Rotation.Equals(LastCapturedRotations[Index], 1.0e-4);
        const bool bPeriodic = (Index == 0)
            ? ((CaptureFrameCounter % NearPeriodicInterval) == 0)
            : ((CaptureFrameCounter % FarCascadeCaptureInterval) == 0);
        const bool bCanCaptureThisFrame = (Index == 0) || bWarmup || !bCapturedNearThisFrame;
        const bool bShouldCapture = bCanCaptureThisFrame && (bWarmup || bMoved || bRotated || bPeriodic);

        if (bShouldCapture)
        {
            Capture->SetWorldLocationAndRotation(Origin, Rotation);
            Capture->HiddenActors.Reset();
            Capture->HiddenComponents.Reset();
            for (const TWeakObjectPtr<UPrimitiveComponent>& WeakPrim : CachedOwnerPrimitives)
            {
                if (UPrimitiveComponent* Prim = WeakPrim.Get(); IsValid(Prim))
                {
                    Capture->HiddenComponents.Add(Prim);
                }
            }
            for (AWaterActor* Water : ActiveWaterActors)
            {
                if (IsValid(Water)) Capture->HiddenActors.Add(Water);
            }
            // Immediate depth capture so UWShadowNear/Far match this frame's exact light basis and origin.
            Capture->CaptureScene();
            LastCapturedOrigins[Index] = Origin;
            LastCapturedRotations[Index] = Rotation;
            bHasCapturedOnce[Index] = true;
            if (Index == 0) bCapturedNearThisFrame = true;
        }
    }
    bTexturesBound = true;

    // Only write light basis vectors when sun direction actually changed.
    // Note: UWShadowUp is derived in Underwater.ush via cross(Forward, Right) to minimize parameters.
    if (!bHasCachedLightBasis
        || !Right.Equals(LastWrittenRight, 1.0e-4)
        || !Forward.Equals(LastWrittenForward, 1.0e-4))
    {
        const FLinearColor RightParam = VectorParameter(Right);
        const FLinearColor ForwardParam = VectorParameter(Forward);
        ForEachBoundMaterial([&](UMaterialInstanceDynamic* Mat)
        {
            SetShadowBasisParams(Mat, RightParam, ForwardParam);
        });
        LastWrittenRight = Right;
        LastWrittenForward = Forward;
        bHasCachedLightBasis = true;
    }
    SetReady(true);
}

UTexture2D* UUnderwaterShaftOcclusionComponent::GetFallbackTexture()
{
    if (!IsValid(FallbackTexture))
    {
        if (const UV3DSimulatorAssetRegistry* Registry =
            UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
        {
            FallbackTexture = Registry->ResolveFallbackWhiteTexture();
        }
        if (!IsValid(FallbackTexture))
        {
            if (const UV3DSimulatorAssetRegistry* DefaultRegistry = GetDefault<UV3DSimulatorAssetRegistry>())
            {
                FallbackTexture = DefaultRegistry->ResolveFallbackWhiteTexture();
            }
        }
    }
    return FallbackTexture.Get();
}

void UUnderwaterShaftOcclusionComponent::ReleaseResources()
{
    SetReady(false);
    bTexturesBound = false;
    ResetCachedParameters();
    for (const auto& CapturePtr : Captures)
    {
        auto* Capture = CapturePtr.Get();
        if (!IsValid(Capture)) continue;
        Capture->TextureTarget = nullptr;
        Capture->HiddenActors.Reset();
        Capture->HiddenComponents.Reset();
        if (GetOwner()) GetOwner()->RemoveInstanceComponent(Capture);
        Capture->DestroyComponent();
    }
    Captures.Empty();
    // Never bind nullptr to a material texture parameter (triggers UE-23902 ensure
    // and render-thread null dereference when in-flight frames evaluate uniform expressions).
    ForEachBoundMaterial([this](UMaterialInstanceDynamic* Mat)
    {
        ApplyFallbackTextures(Mat);
    });
    // Release our strong references and let UE GC tear down the render targets via
    // BeginDestroy()/FRenderCommandFence after all in-flight GPU/RenderThread frames finish.
    DepthTargets.Empty();
    CachedOwnerPrimitives.Empty();
    bOwnerPrimitivesCached = false;
}

void UUnderwaterShaftOcclusionComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    ReleaseResources();
    TargetMaterial = nullptr;
    SunLight = nullptr;
    Super::EndPlay(EndPlayReason);
}

void UUnderwaterShaftOcclusionComponent::OnUnregister()
{
    ReleaseResources();
    Super::OnUnregister();
}
