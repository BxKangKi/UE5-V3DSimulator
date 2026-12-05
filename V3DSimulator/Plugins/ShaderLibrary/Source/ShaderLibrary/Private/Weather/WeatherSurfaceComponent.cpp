// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#include "Weather/WeatherSurfaceComponent.h"
#include "Weather/WeatherCapturePolicy.h"
#include "CollisionQueryParams.h"
#include "Containers/BitArray.h"
#include "Components/DecalComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Engine/EngineTypes.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Volume.h"
#include "HAL/PlatformTime.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "NiagaraComponent.h"
#include "ProceduralMeshComponent.h"
#include "UObject/ConstructorHelpers.h"

namespace WeatherSurfaceRealtime
{
    // Real-time GPU orthographic depth capture: 512x512 over 64 m -> 12.5 cm/texel (4x finer than 25 cm).
    constexpr int32 DepthRes = 512;
    constexpr float OrthoWidthCm = 6400.0f;
    constexpr double TexelCm = static_cast<double>(OrthoWidthCm) / static_cast<double>(DepthRes);
    constexpr double CaptureHeightCm = 4500.0;
    constexpr double CaptureZSnapCm = 200.0;
    constexpr double DepthExtentCm = 9000.0;
    constexpr double PeriodCm = 262144.0;

    // Compact 64x64 (16 KiB) toroidal height cache exclusively for CPU rain-sprite indoor blocking.
    constexpr int32 CacheSide = 64;
    constexpr int32 CacheMask = CacheSide - 1;
    constexpr int32 CacheHalf = CacheSide / 2;
    constexpr int32 CacheCells = CacheSide * CacheSide;
    constexpr double CacheCellCm = 100.0;
    constexpr double CacheTraceBudgetIdle = 0.00010;
    constexpr double CacheTraceBudgetActive = 0.00018;
    constexpr float OpenSkyHeight = -1.e9f;

    const FName RoofName(TEXT("WeatherRoofDepth"));
    const FName StocksName(TEXT("WeatherStoredSurface"));
    const FName IgnoreTag(TEXT("WeatherIgnoreRoof"));

    using EWeatherKind = WeatherCapturePolicy::EWeather;

    static FLinearColor ToLinearVec(const FVector& V)
    {
        return FLinearColor(static_cast<float>(V.X), static_cast<float>(V.Y), static_cast<float>(V.Z), 0.f);
    }

    static FORCEINLINE int32 FloorCell(double CoordCm)
    {
        return static_cast<int32>(FMath::FloorToDouble(CoordCm / CacheCellCm));
    }

    static FORCEINLINE int32 WrapCell(int32 Cell)
    {
        return Cell & CacheMask;
    }
}

using namespace WeatherSurfaceRealtime;

struct FWeatherSurfaceState
{
    // Compact 64x64 world-Z roof height cache for particle rain blocking (16 KiB total).
    TArray<float> RoofHeights;
    TArray<int32> DirtyQueue;
    TBitArray<> QueuedSlots;
    FIntPoint CenterCell = FIntPoint(0, 0);
    bool bHasCache = false;
    uint32 RefreshCursor = 0;

    double ElapsedTime = 0.0;
    WeatherCapturePolicy::FSoil Open{0.f, 0.f, 1.f};
    WeatherCapturePolicy::FRates Rates{0.34f, 0.34f, 0.34f, 0.34f};
    EWeatherKind WeatherKind = EWeatherKind::Clear;
    float Intensity = 0.f;

    FVector LastCaptureOrigin = FVector::ZeroVector;
    double LastCaptureTime = -1.0;
    int32 CapturedFrames = 0;
    bool bWaterMeshDirty = false;
    double NextHiddenActorScanTime = -1.0;

    TArray<FWeatherWaterBox> WaterBoxes;
    TArray<TWeakObjectPtr<AActor>> CachedHiddenSkyActors;
    mutable TArray<FHitResult> ScratchHits;

    FWeatherSurfaceState()
    {
        RoofHeights.Init(OpenSkyHeight, CacheCells);
        QueuedSlots.Init(false, CacheCells);
        DirtyQueue.Reserve(CacheCells);
    }

    void QueueCell(const FIntPoint& Cell)
    {
        const int32 Slot = WrapCell(Cell.Y) * CacheSide + WrapCell(Cell.X);
        if (!QueuedSlots[Slot])
        {
            QueuedSlots[Slot] = true;
            DirtyQueue.Add(Slot);
        }
    }

    FIntPoint PopCell()
    {
        const int32 Slot = DirtyQueue.Pop(EAllowShrinking::No);
        QueuedSlots[Slot] = false;
        const FIntPoint Min = CenterCell - FIntPoint(CacheHalf, CacheHalf);
        return Min + FIntPoint(WrapCell(Slot % CacheSide - WrapCell(Min.X)),
                               WrapCell(Slot / CacheSide - WrapCell(Min.Y)));
    }

    void ResetCache(const FIntPoint& NewCenter)
    {
        CenterCell = NewCenter;
        bHasCache = true;
        for (float& H : RoofHeights) H = OpenSkyHeight;
        DirtyQueue.Reset();
        QueuedSlots.Init(false, CacheCells);
        for (int32 Ring = CacheHalf - 1; Ring >= 0; --Ring)
        {
            if (Ring == 0) { QueueCell(NewCenter); continue; }
            for (int32 Dx = -Ring; Dx <= Ring; ++Dx)
            {
                QueueCell(FIntPoint(NewCenter.X + Dx, NewCenter.Y - Ring));
                QueueCell(FIntPoint(NewCenter.X + Dx, NewCenter.Y + Ring));
            }
            for (int32 Dy = -Ring + 1; Dy <= Ring - 1; ++Dy)
            {
                QueueCell(FIntPoint(NewCenter.X - Ring, NewCenter.Y + Dy));
                QueueCell(FIntPoint(NewCenter.X + Ring, NewCenter.Y + Dy));
            }
        }
    }

    void ShiftCache(const FIntPoint& NewCenter)
    {
        const int32 DX = NewCenter.X - CenterCell.X;
        const int32 DY = NewCenter.Y - CenterCell.Y;
        if (DX == 0 && DY == 0) return;
        if (FMath::Abs(DX) >= CacheHalf || FMath::Abs(DY) >= CacheHalf)
        {
            ResetCache(NewCenter);
            return;
        }
        if (DX != 0)
        {
            const int32 StartX = DX > 0 ? (CenterCell.X + CacheHalf) : (NewCenter.X - CacheHalf);
            const int32 EndX = DX > 0 ? (NewCenter.X + CacheHalf - 1) : (CenterCell.X - CacheHalf - 1);
            for (int32 X = StartX; X <= EndX; ++X)
                for (int32 Y = NewCenter.Y - CacheHalf; Y < NewCenter.Y + CacheHalf; ++Y)
                {
                    RoofHeights[WrapCell(Y) * CacheSide + WrapCell(X)] = OpenSkyHeight;
                    QueueCell(FIntPoint(X, Y));
                }
        }
        if (DY != 0)
        {
            const int32 StartY = DY > 0 ? (CenterCell.Y + CacheHalf) : (NewCenter.Y - CacheHalf);
            const int32 EndY = DY > 0 ? (NewCenter.Y + CacheHalf - 1) : (CenterCell.Y - CacheHalf - 1);
            for (int32 Y = StartY; Y <= EndY; ++Y)
                for (int32 X = NewCenter.X - CacheHalf; X < NewCenter.X + CacheHalf; ++X)
                {
                    RoofHeights[WrapCell(Y) * CacheSide + WrapCell(X)] = OpenSkyHeight;
                    QueueCell(FIntPoint(X, Y));
                }
        }
        CenterCell = NewCenter;
    }

    static bool IsIgnoredCeilingHit(const FHitResult& Hit)
    {
        if (!Hit.bBlockingHit || Hit.bStartPenetrating || Hit.ImpactNormal.Z > -0.10f) return true;
        const UPrimitiveComponent* Comp = Hit.GetComponent();
        if (!IsValid(Comp) || !Comp->IsVisible() || Comp->bHiddenInGame || Comp->ComponentHasTag(IgnoreTag)) return true;
        if (const AActor* Actor = Hit.GetActor(); IsValid(Actor))
        {
            if (Actor->IsHidden() || Actor->ActorHasTag(IgnoreTag) || Actor->IsA<AVolume>()) return true;
            const FString Name = Actor->GetName();
            if (Name.Contains(TEXT("Sky"), ESearchCase::IgnoreCase)
                || Name.Contains(TEXT("WorldEnv"), ESearchCase::IgnoreCase)
                || Name.Contains(TEXT("Weather"), ESearchCase::IgnoreCase)
                || Name.Contains(TEXT("Water"), ESearchCase::IgnoreCase)
                || Name.Contains(TEXT("Cloud"), ESearchCase::IgnoreCase))
            {
                return true;
            }
        }
        return false;
    }

    float TraceRoofAbsZ(UWorld* World, const FIntPoint& Cell, const FVector& Shift, double CameraZ,
        const FCollisionObjectQueryParams& ObjectParams, const FCollisionQueryParams& Params) const
    {
        const double WorldX = (static_cast<double>(Cell.X) + 0.5) * CacheCellCm - Shift.X;
        const double WorldY = (static_cast<double>(Cell.Y) + 0.5) * CacheCellCm - Shift.Y;
        ScratchHits.Reset();
        float MaxZ = OpenSkyHeight;
        if (World->LineTraceMultiByObjectType(ScratchHits, FVector(WorldX, WorldY, CameraZ - 600.0),
                FVector(WorldX, WorldY, CameraZ + CaptureHeightCm), ObjectParams, Params))
        {
            for (const FHitResult& Hit : ScratchHits)
            {
                if (!IsIgnoredCeilingHit(Hit))
                {
                    MaxZ = FMath::Max(MaxZ, static_cast<float>(Hit.ImpactPoint.Z + Shift.Z));
                }
            }
        }
        return MaxZ;
    }
};

UWeatherSurfaceComponent::UWeatherSurfaceComponent()
{
    PrimaryComponentTick.bCanEverTick = false;
    static ConstructorHelpers::FObjectFinder<UMaterialInterface> Default(
        TEXT("/ShaderLibrary/Decals/M_WeatherDecal.M_WeatherDecal"));
    DefaultDecalMaterial = Default.Object;
    static ConstructorHelpers::FObjectFinder<UMaterialParameterCollection> MpcFinder(
        TEXT("/ShaderLibrary/MPC_ShaderLibrary.MPC_ShaderLibrary"));
    ShaderLibraryMPC = MpcFinder.Object;
}

UWeatherSurfaceComponent::~UWeatherSurfaceComponent() = default;

void UWeatherSurfaceComponent::Bind(USceneCaptureComponent2D* InCapture, UNiagaraComponent* InParticles, UDecalComponent* InDecal)
{
    Capture = InCapture;
    if (IsValid(Capture))
    {
        Capture->bCaptureEveryFrame = false;
        Capture->bCaptureOnMovement = false;
        Capture->bAutoActivate = false;
        Capture->SetComponentTickEnabled(false);
    }
    Particles = InParticles;
    Decal = InDecal;
    if (IsValid(Decal))
    {
        Decal->SetVisibility(false);
        Decal->SetHiddenInGame(true);
    }
    if (!State) State = MakeShared<FWeatherSurfaceState>();
    if (IsValid(Decal) && Decal->GetDecalMaterial() != SurfaceMID)
        AuthoredDecalMaterial = Decal->GetDecalMaterial();

    UMaterialInterface* Pending = SurfaceParent;
    SurfaceParent = nullptr;
    SetMaterial(Pending);
}

void UWeatherSurfaceComponent::SetRadius(float Cm)
{
    if (FMath::IsFinite(Cm) && Cm > 0.f) Radius = FMath::Min(Cm, 3276800.f);
}

void UWeatherSurfaceComponent::InitializeMaterialParameters()
{
    if (!IsValid(SurfaceMID)) return;
    // Zero all stock/mode parameters immediately so a newly created MID never flashes opaque gray.
    SurfaceMID->SetVectorParameterValue(TEXT("WeatherStocks"), FLinearColor(0.f, 0.f, Radius, 0.f));
    SurfaceMID->SetVectorParameterValue(TEXT("WeatherPatternOffset"), FLinearColor(0.f, -1.e9f, 0.f, 0.f));
    SurfaceMID->SetVectorParameterValue(TEXT("WeatherCombinedGrid"), FLinearColor(0.f, 0.f, 0.f, 0.f));
    if (IsValid(RealtimeDepthRT))
    {
        SurfaceMID->SetTextureParameterValue(RoofName, RealtimeDepthRT);
        SurfaceMID->SetTextureParameterValue(StocksName, RealtimeDepthRT);
    }
}

void UWeatherSurfaceComponent::SetMaterial(UMaterialInterface* Parent)
{
    if (!IsValid(Decal)) { SurfaceParent = Parent; return; }
    const auto IsDecal = [](UMaterialInterface* M) { return IsValid(M) && M->GetMaterial() && M->GetMaterial()->MaterialDomain == MD_DeferredDecal; };
    if (IsValid(SurfaceMID) && SurfaceParent == Parent)
    {
        if (Decal->GetDecalMaterial() != SurfaceMID) Decal->SetDecalMaterial(SurfaceMID);
        return;
    }
    SurfaceParent = Parent;
    UMaterialInterface* EffectiveParent = IsDecal(Parent) ? Parent : IsDecal(AuthoredDecalMaterial) ? AuthoredDecalMaterial.Get() : DefaultDecalMaterial.Get();
    SurfaceMID = IsDecal(EffectiveParent) ? UMaterialInstanceDynamic::Create(EffectiveParent, this) : nullptr;
    Decal->SetVisibility(false);
    Decal->SetHiddenInGame(true);
    InitializeMaterialParameters();
    Decal->SetDecalMaterial(SurfaceMID);
}

void UWeatherSurfaceComponent::SetRates(float Wet, float Dry, float Accumulate, float Melt)
{
    if (!State) return;
    State->Rates.Wet = FMath::IsFinite(Wet) ? FMath::Max(0.f, Wet) : 0.34f;
    State->Rates.Dry = FMath::IsFinite(Dry) ? FMath::Max(0.f, Dry) : 0.34f;
    State->Rates.Accumulate = FMath::IsFinite(Accumulate) ? FMath::Max(0.f, Accumulate) : 0.34f;
    State->Rates.Melt = FMath::IsFinite(Melt) ? FMath::Max(0.f, Melt) : 0.34f;
}

void UWeatherSurfaceComponent::SetPrecipitation(bool Snow, float InIntensity)
{
    if (!State) return;
    const float SafeLevel = FMath::IsFinite(InIntensity) ? FMath::Clamp(InIntensity, 0.f, 1.f) : 0.f;
    State->Intensity = SafeLevel;
    State->WeatherKind = SafeLevel <= 0.f ? EWeatherKind::Clear : (Snow ? EWeatherKind::Snow : EWeatherKind::Rain);
}

void UWeatherSurfaceComponent::SetWaterBounds(const TArray<FWeatherWaterBox>& InBounds)
{
    if (!State) return;
    bool bChanged = State->WaterBoxes.Num() != InBounds.Num();
    if (!bChanged)
    {
        for (int32 I = 0; I < InBounds.Num(); ++I)
        {
            if (!State->WaterBoxes[I].Equals(InBounds[I])) { bChanged = true; break; }
        }
    }
    if (!bChanged) return;
    State->WaterBoxes = InBounds;
    State->bWaterMeshDirty = true;
    State->LastCaptureTime = -1.0;
}

float UWeatherSurfaceComponent::GetCoverage() const
{
    return State ? FMath::Max(State->Open.Water, State->Open.Snow) : 0.f;
}

bool UWeatherSurfaceComponent::HasDeposits() const
{
    return State && GetCoverage() > 0.0005f;
}

bool UWeatherSurfaceComponent::HasRainImage() const
{
    return State && IsValid(RealtimeDepthRT) && State->CapturedFrames >= 2;
}

bool UWeatherSurfaceComponent::BlocksPrecipitation(double X, double Y, double Z) const
{
    if (!State || !State->bHasCache) return false;
    const int32 CX = FloorCell(X);
    const int32 CY = FloorCell(Y);
    const int32 DX = CX - State->CenterCell.X;
    const int32 DY = CY - State->CenterCell.Y;
    if (DX < -CacheHalf || DX >= CacheHalf || DY < -CacheHalf || DY >= CacheHalf) return false;
    const float RoofZ = State->RoofHeights[WrapCell(CY) * CacheSide + WrapCell(CX)];
    return (RoofZ > OpenSkyHeight * 0.5f) && (Z + 1.0 < static_cast<double>(RoofZ));
}

void UWeatherSurfaceComponent::EnsureRealtimeDepthCapture()
{
    if (!IsValid(Capture) || !GetWorld() || !GetWorld()->Scene) return;
    if (IsValid(RealtimeDepthRT)) return;

    RealtimeDepthRT = NewObject<UTextureRenderTarget2D>(this);
    if (!IsValid(RealtimeDepthRT)) return;
    RealtimeDepthRT->RenderTargetFormat = RTF_R32f;
    RealtimeDepthRT->bAutoGenerateMips = false;
    RealtimeDepthRT->Filter = TF_Nearest;
    RealtimeDepthRT->AddressX = TA_Clamp;
    RealtimeDepthRT->AddressY = TA_Clamp;
    RealtimeDepthRT->ClearColor = FLinearColor(100000.f, 0.f, 0.f, 0.f);
    RealtimeDepthRT->InitAutoFormat(DepthRes, DepthRes);
    RealtimeDepthRT->UpdateResourceImmediate(true);

    Capture->bCaptureEveryFrame = false;
    Capture->bCaptureOnMovement = false;
    Capture->bAlwaysPersistRenderingState = false;
    Capture->ProjectionType = ECameraProjectionMode::Orthographic;
    Capture->OrthoWidth = OrthoWidthCm;
    Capture->bAutoCalculateOrthoPlanes = false;
    Capture->bUpdateOrthoPlanes = false;
    Capture->bUseCustomProjectionMatrix = true;
    Capture->CustomProjectionMatrix = FReversedZOrthoMatrix(
        OrthoWidthCm * 0.5, OrthoWidthCm * 0.5, 1.0 / DepthExtentCm, 0.0);
    Capture->CaptureSource = SCS_SceneDepth;
    Capture->bRenderInMainRenderer = true;
    Capture->bMainViewCamera = false;
    Capture->bMainViewResolution = false;
    // Keep High detail and zero view-distance override so small awnings/overhangs never pop or cull.
    Capture->DetailMode = DM_High;
    Capture->MaxViewDistanceOverride = 0.0f;
    Capture->PrimitiveRenderMode = ESceneCapturePrimitiveRenderMode::PRM_RenderScenePrimitives;
    Capture->TextureTarget = RealtimeDepthRT;
    Capture->ShowFlags.SetPostProcessing(false);
    Capture->ShowFlags.SetLighting(false);
    Capture->ShowFlags.SetDynamicShadows(false);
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

    if (IsValid(SurfaceMID))
    {
        SurfaceMID->SetTextureParameterValue(RoofName, RealtimeDepthRT);
        SurfaceMID->SetTextureParameterValue(StocksName, RealtimeDepthRT);
    }
}

void UWeatherSurfaceComponent::RebuildWaterOccluderMesh()
{
    if (!State || !State->bWaterMeshDirty) return;
    State->bWaterMeshDirty = false;
    if (State->WaterBoxes.IsEmpty())
    {
        if (IsValid(WaterOccluderMesh))
        {
            WaterOccluderMesh->ClearAllMeshSections();
            WaterOccluderMesh->SetVisibility(false);
        }
        return;
    }
    if (!IsValid(WaterOccluderMesh))
    {
        AActor* OwnerActor = GetOwner();
        if (!IsValid(OwnerActor)) return;
        WaterOccluderMesh = NewObject<UProceduralMeshComponent>(OwnerActor, TEXT("WeatherWaterOccluderMesh"));
        if (!IsValid(WaterOccluderMesh)) return;
        WaterOccluderMesh->SetMobility(EComponentMobility::Movable);
        WaterOccluderMesh->SetAbsolute(true, true, true);
        WaterOccluderMesh->SetWorldLocationAndRotation(FVector::ZeroVector, FRotator::ZeroRotator);
        WaterOccluderMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        WaterOccluderMesh->SetGenerateOverlapEvents(false);
        WaterOccluderMesh->SetCanEverAffectNavigation(false);
        WaterOccluderMesh->SetCastShadow(false);
        WaterOccluderMesh->SetReceivesDecals(false);
        WaterOccluderMesh->SetVisibleInSceneCaptureOnly(true);
        OwnerActor->AddInstanceComponent(WaterOccluderMesh);
        WaterOccluderMesh->SetupAttachment(OwnerActor->GetRootComponent());
        WaterOccluderMesh->RegisterComponent();
    }
    TArray<FVector> Verts;
    TArray<int32> Tris;
    Verts.Reserve(State->WaterBoxes.Num() * 4);
    Tris.Reserve(State->WaterBoxes.Num() * 12);
    for (const FWeatherWaterBox& Box : State->WaterBoxes)
    {
        const FVector E = Box.HalfExtent;
        const double SurfaceZ = Box.TopZ + 8.0;
        FVector C0 = Box.LocalToWorld.TransformPosition(FVector(-E.X, -E.Y, E.Z)); C0.Z = SurfaceZ;
        FVector C1 = Box.LocalToWorld.TransformPosition(FVector( E.X, -E.Y, E.Z)); C1.Z = SurfaceZ;
        FVector C2 = Box.LocalToWorld.TransformPosition(FVector( E.X,  E.Y, E.Z)); C2.Z = SurfaceZ;
        FVector C3 = Box.LocalToWorld.TransformPosition(FVector(-E.X,  E.Y, E.Z)); C3.Z = SurfaceZ;
        const int32 Base = Verts.Num();
        Verts.Append({C0, C1, C2, C3});
        Tris.Append({Base, Base + 1, Base + 2, Base, Base + 2, Base + 3,
                     Base, Base + 2, Base + 1, Base, Base + 3, Base + 2});
    }
    WaterOccluderMesh->CreateMeshSection_LinearColor(0, Verts, Tris, {}, {}, {}, {}, false, false);
    WaterOccluderMesh->SetVisibility(true);
}

void UWeatherSurfaceComponent::ReleaseMaps()
{
    if (IsValid(Capture))
    {
        Capture->TextureTarget = nullptr;
        Capture->HiddenActors.Reset();
        Capture->HiddenComponents.Reset();
    }
    if (IsValid(Decal))
    {
        Decal->SetVisibility(false);
        Decal->SetHiddenInGame(true);
    }
    if (IsValid(SurfaceMID))
    {
        SurfaceMID->SetTextureParameterValue(RoofName, nullptr);
        SurfaceMID->SetTextureParameterValue(StocksName, nullptr);
    }
    RealtimeDepthRT = nullptr;
    if (IsValid(WaterOccluderMesh))
    {
        WaterOccluderMesh->ClearAllMeshSections();
        WaterOccluderMesh->SetVisibility(false);
    }
    if (State)
    {
        State->bHasCache = false;
        State->CapturedFrames = 0;
        State->LastCaptureTime = -1.0;
        State->CachedHiddenSkyActors.Reset();
    }
}

void UWeatherSurfaceComponent::EndPlay(const EEndPlayReason::Type Reason)
{
    if (IsValid(Particles)) Particles->DeactivateImmediate();
    if (IsValid(Decal)) Decal->SetDecalMaterial(nullptr);
    ReleaseMaps();
    if (IsValid(WaterOccluderMesh))
    {
        if (AActor* OwnerActor = GetOwner()) OwnerActor->RemoveInstanceComponent(WaterOccluderMesh);
        WaterOccluderMesh->UnregisterComponent();
        WaterOccluderMesh->DestroyComponent();
        WaterOccluderMesh = nullptr;
    }
    SurfaceMID = nullptr;
    SurfaceParent = nullptr;
    AuthoredDecalMaterial = nullptr;
    State.Reset();
    Super::EndPlay(Reason);
}

void UWeatherSurfaceComponent::Update(const FVector& Camera, const FVector& Forward, float Dt)
{
    UWorld* World = GetWorld();
    if (!State || !World || World->GetNetMode() == NM_DedicatedServer
        || Camera.ContainsNaN() || !FMath::IsFinite(Dt) || Dt <= 0.f)
    {
        return;
    }

    FWeatherSurfaceState& S = *State;
    S.ElapsedTime += Dt;
    WeatherCapturePolicy::Advance(S.Open, S.WeatherKind, S.Intensity, true, Dt, 1.f, S.Rates);

    if (S.WeatherKind == EWeatherKind::Clear && !HasDeposits())
    {
        if (IsValid(RealtimeDepthRT)) ReleaseMaps();
        return;
    }

    EnsureRealtimeDepthCapture();
    RebuildWaterOccluderMesh();

    const FVector Shift(World->OriginLocation);
    if (IsValid(Capture) && IsValid(RealtimeDepthRT))
    {
        // Lock X/Y to exact 12.5 cm texel grid and Z to 200 cm bands to eliminate small-roof shimmer.
        const FVector SnappedCapture(
            FMath::FloorToDouble(Camera.X / TexelCm) * TexelCm,
            FMath::FloorToDouble(Camera.Y / TexelCm) * TexelCm,
            FMath::FloorToDouble(Camera.Z / CaptureZSnapCm) * CaptureZSnapCm + CaptureHeightCm);
        const bool bNeedsWarmup = S.CapturedFrames < 2;
        const bool bMoved = !SnappedCapture.Equals(S.LastCaptureOrigin, 0.5);
        const bool bPeriodic = (S.LastCaptureTime < 0.0) || (S.ElapsedTime - S.LastCaptureTime >= 0.033);
        if (bNeedsWarmup || bMoved || bPeriodic)
        {
            if (S.NextHiddenActorScanTime < 0.0 || S.ElapsedTime >= S.NextHiddenActorScanTime)
            {
                S.CachedHiddenSkyActors.Reset();
                for (TActorIterator<AActor> It(World); It; ++It)
                {
                    AActor* Actor = *It;
                    if (!IsValid(Actor) || Actor == GetOwner()) continue;
                    const FString Name = Actor->GetName();
                    if (Actor->ActorHasTag(IgnoreTag)
                        || Name.Contains(TEXT("Sky"), ESearchCase::IgnoreCase)
                        || Name.Contains(TEXT("WorldEnv"), ESearchCase::IgnoreCase)
                        || Name.Contains(TEXT("Cloud"), ESearchCase::IgnoreCase)
                        || Name.Contains(TEXT("Weather"), ESearchCase::IgnoreCase))
                    {
                        S.CachedHiddenSkyActors.Add(Actor);
                    }
                }
                S.NextHiddenActorScanTime = S.ElapsedTime + 2.0;
            }
            Capture->HiddenActors.Reset();
            for (const TWeakObjectPtr<AActor>& WeakSky : S.CachedHiddenSkyActors)
            {
                if (AActor* SkyActor = WeakSky.Get(); IsValid(SkyActor)) Capture->HiddenActors.Add(SkyActor);
            }
            if (AActor* OwnerActor = GetOwner())
            {
                Capture->HiddenComponents.Reset();
                for (UActorComponent* Comp : OwnerActor->GetComponents())
                {
                    if (auto* Prim = Cast<UPrimitiveComponent>(Comp); Prim && Prim != WaterOccluderMesh.Get())
                    {
                        Capture->HiddenComponents.Add(Prim);
                    }
                }
            }
            if (const auto* PC = World->GetFirstPlayerController())
            {
                if (APawn* CameraPawn = PC->GetPawn()) Capture->HiddenActors.Add(CameraPawn);
            }
            Capture->SetWorldLocationAndRotation(SnappedCapture, FRotator(-90.0f, 0.0f, 0.0f));
            Capture->CaptureSceneDeferred();
            S.LastCaptureOrigin = SnappedCapture;
            S.LastCaptureTime = S.ElapsedTime;
            S.CapturedFrames = FMath::Min(S.CapturedFrames + 1, 100);
        }
    }

    // Compact 64x64 background height cache solely for particle rain blocking (0.10-0.18 ms cap).
    const FVector Eye = Camera + Shift;
    const FIntPoint NewCenter(FloorCell(Eye.X), FloorCell(Eye.Y));
    if (!S.bHasCache) S.ResetCache(NewCenter);
    else if (NewCenter != S.CenterCell) S.ShiftCache(NewCenter);

    FCollisionObjectQueryParams ObjectParams;
    ObjectParams.AddObjectTypesToQuery(ECC_WorldStatic);
    ObjectParams.AddObjectTypesToQuery(ECC_WorldDynamic);
    ObjectParams.AddObjectTypesToQuery(ECC_PhysicsBody);
    ObjectParams.AddObjectTypesToQuery(ECC_Vehicle);
    FCollisionQueryParams Params(SCENE_QUERY_STAT(WeatherParticleRoofCache), false);
    Params.bTraceComplex = false;
    Params.bReturnPhysicalMaterial = false;
    Params.AddIgnoredActor(GetOwner());
    if (const auto* PC = World->GetFirstPlayerController())
        if (APawn* CameraPawn = PC->GetPawn()) Params.AddIgnoredActor(CameraPawn);

    const bool bDirty = !S.DirtyQueue.IsEmpty();
    const int32 Limit = bDirty ? FMath::Clamp(MaxTracesPerFrame, 8, 64) : 8;
    const double Deadline = FPlatformTime::Seconds() + (bDirty ? CacheTraceBudgetActive : CacheTraceBudgetIdle);
    int32 Checks = 0;
    while (Checks < Limit && (Checks == 0 || FPlatformTime::Seconds() < Deadline))
    {
        FIntPoint Cell;
        if (!S.DirtyQueue.IsEmpty()) Cell = S.PopCell();
        else
        {
            const uint32 N = S.RefreshCursor++;
            const uint32 J = (N * 131u) % uint32(16 * 16);
            Cell = S.CenterCell + FIntPoint(int32(J % 16u) - 8, int32(J / 16u) - 8);
        }
        const int32 Slot = WrapCell(Cell.Y) * CacheSide + WrapCell(Cell.X);
        S.RoofHeights[Slot] = S.TraceRoofAbsZ(World, Cell, Shift, Camera.Z, ObjectParams, Params);
        ++Checks;
    }

    PublishProjection(Camera, Shift, Radius);
}

void UWeatherSurfaceComponent::PublishProjection(const FVector& Camera, const FVector& Shift, float RenderRadius)
{
    if (!IsValid(SurfaceMID) || !IsValid(Decal) || !State) return;
    const FWeatherSurfaceState& S = *State;
    const bool bDepthReady = IsValid(RealtimeDepthRT) && S.CapturedFrames >= 2;
    const bool bShouldShow = bDepthReady && (S.Open.Water > 0.001f || S.Open.Snow > 0.001f);
    if (!bShouldShow)
    {
        Decal->SetVisibility(false);
        Decal->SetHiddenInGame(true);
        return;
    }

    const FVector High(
        FMath::FloorToDouble(Camera.X / PeriodCm) * PeriodCm,
        FMath::FloorToDouble(Camera.Y / PeriodCm) * PeriodCm,
        FMath::FloorToDouble(Camera.Z / PeriodCm) * PeriodCm);
    if (!Decal->DecalSize.Equals(FVector(RenderRadius)))
    {
        Decal->DecalSize = FVector(RenderRadius);
        Decal->MarkRenderStateDirty();
    }
    Decal->SetWorldLocationAndRotation(Camera, FRotator(-90.0f, 0.0f, 0.0f));

    float OceanEnabledVal = 0.f;
    float OceanHeightVal = 0.f;
    if (IsValid(ShaderLibraryMPC))
    {
        if (UWorld* World = GetWorld())
        {
            if (UMaterialParameterCollectionInstance* MPCInst = World->GetParameterCollectionInstance(ShaderLibraryMPC))
            {
                MPCInst->GetScalarParameterValue(TEXT("OceanEnabled"), OceanEnabledVal);
                MPCInst->GetScalarParameterValue(TEXT("OceanHeight"), OceanHeightVal);
            }
        }
    }
    const double WaterEnabledFlag = (OceanEnabledVal > 0.5f) ? 1.0 : 0.0;
    const double WaterLocalZ = (OceanEnabledVal > 0.5f) ? (static_cast<double>(OceanHeightVal) - High.Z) : -1.e9;
    const float ActiveRainIntensity = (S.WeatherKind == EWeatherKind::Rain) ? S.Intensity : 0.f;

    SurfaceMID->SetTextureParameterValue(RoofName, RealtimeDepthRT);
    SurfaceMID->SetTextureParameterValue(StocksName, RealtimeDepthRT);
    SurfaceMID->SetVectorParameterValue(TEXT("WeatherWorldOrigin"), ToLinearVec(High));
    SurfaceMID->SetVectorParameterValue(TEXT("WeatherObserver"), ToLinearVec(Camera - High));
    SurfaceMID->SetVectorParameterValue(TEXT("WeatherStocks"), FLinearColor(S.Open.Water, S.Open.Snow, RenderRadius, 0.f));
    SurfaceMID->SetVectorParameterValue(TEXT("WeatherPatternOffset"),
        ToLinearVec(FVector(WaterEnabledFlag, WaterLocalZ, FMath::Fmod(S.ElapsedTime, 1024.))));
    SurfaceMID->SetVectorParameterValue(TEXT("WeatherGrid"), ToLinearVec(S.LastCaptureOrigin - High));
    SurfaceMID->SetVectorParameterValue(TEXT("WeatherMap"),
        FLinearColor(static_cast<float>(DepthRes), OrthoWidthCm, 10.f, 0.f));
    SurfaceMID->SetVectorParameterValue(TEXT("WeatherHistoryGrid"),
        FLinearColor(static_cast<float>(DepthExtentCm * 0.95), 0.f, OrthoWidthCm * 0.5f, 0.f));
    SurfaceMID->SetVectorParameterValue(TEXT("WeatherCombinedGrid"),
        FLinearColor(static_cast<float>(DepthRes), ActiveRainIntensity, -2.f, 0.f));

    Decal->SetHiddenInGame(false);
    Decal->SetVisibility(true);
}
