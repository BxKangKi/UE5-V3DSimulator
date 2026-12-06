// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file WeatherSubsystem.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Weather/WeatherSubsystem.h"

#include "Components/SceneComponent.h"
#include "Containers/Ticker.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Engine/TextureRenderTarget2D.h"
#include "GameFramework/Actor.h"
#include "Misc/ScopeExit.h"
#include "Weather/WeatherEffectInterface.h"
#include "Weather/WeatherRuntimeActor.h"
#include "Weather/WeatherSurfaceComponent.h"
#include "Components/BoxComponent.h"
#include "World/WaterActor.h"
#include "World/WaterQuerySubsystem.h"
#include "System/GameManagerSubSystem.h"
#include "System/V3DStreamingPolicy.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/V3DSimulatorGameInstance.h"
#include "World/WorldData.h"
#include "System/V3DRuntimeSafety.h"

namespace WeatherSubsystemParamNames
{
    FORCEINLINE const FName& Param_WeatherFeatureFlags() { static const FName Name(TEXT("WeatherFeatureFlags")); return Name; }
    FORCEINLINE const FName& Param_WeatherRainIntensity() { static const FName Name(TEXT("WeatherRainIntensity")); return Name; }
    FORCEINLINE const FName& Param_WeatherRainRipplesEnabled() { static const FName Name(TEXT("WeatherRainRipplesEnabled")); return Name; }
    FORCEINLINE const FName& Param_WeatherSurfaceParams() { static const FName Name(TEXT("WeatherSurfaceParams")); return Name; }
}


namespace
{
    constexpr float MinWeatherTickIntervalSeconds = 0.05f;
    constexpr float MaxWeatherTickIntervalSeconds = 3600.0f;

    void SyncLocalWaterBoundsToWeather(UWorld* World, AWeatherRuntimeActor* Native)
    {
        if (!IsValid(World) || !IsValid(Native)) return;
        TArray<FWeatherWaterBox> Boxes;
        if (UWaterQuerySubsystem* WaterQuery = UWaterQuerySubsystem::Get(World))
        {
            TArray<AWaterActor*> WaterActors;
            WaterQuery->GetRegisteredWaterActors(WaterActors);
            Boxes.Reserve(WaterActors.Num());
            for (AWaterActor* Water : WaterActors)
            {
                if (!IsValid(Water) || Water->IsGlobalOcean()) continue;
                const UBoxComponent* BoxComp = Water->GetWaterCollisionBox();
                if (!IsValid(BoxComp)) continue;
                const FTransform CompToWorld = BoxComp->GetComponentTransform();
                const FBox WorldBox = BoxComp->Bounds.GetBox();
                if (!WorldBox.IsValid || CompToWorld.ContainsNaN()) continue;
                FWeatherWaterBox Entry;
                Entry.LocalToWorld = CompToWorld;
                Entry.HalfExtent = BoxComp->GetUnscaledBoxExtent();
                Entry.TopZ = WorldBox.Max.Z;
                Boxes.Add(Entry);
            }
        }
        Native->SetWaterBounds(Boxes);
    }

    void SyncWeatherRoofDepthToWaterActors(UWorld* World, UTexture* RoofDepthTex)
    {
        if (!IsValid(World)) return;
        if (UWaterQuerySubsystem* WaterQuery = UWaterQuerySubsystem::Get(World))
        {
            TArray<AWaterActor*> WaterActors;
            WaterQuery->GetRegisteredWaterActors(WaterActors);
            for (AWaterActor* Water : WaterActors)
            {
                if (IsValid(Water))
                {
                    Water->ApplyWeatherRoofDepthTexture(RoofDepthTex);
                }
            }
        }
    }
}

void UWeatherSubsystem::Deinitialize()
{
    ShutdownWeather();
    WeatherActorClass = nullptr;
    SurfaceMaterial = nullptr;
    WorldData = nullptr;
    WeatherCamera.Reset();
    Super::Deinitialize();
}

void UWeatherSubsystem::ConfigureWeatherAssets(TSubclassOf<AActor> InWeatherActorClass, UMaterialInterface* InSurfaceMaterial)
{
    check(IsInGameThread());

    SurfaceMaterial = InSurfaceMaterial;
    if (WeatherActorClass == InWeatherActorClass)
    {
        if (auto* Native = Cast<AWeatherRuntimeActor>(ActiveWeatherActor.Get())) Native->SetSurfaceMaterial(SurfaceMaterial);
        return;
    }

    // Do not leave an instance of an old Blueprint class alive after an editor configuration change.
    DestroyEffectActor();
    WeatherActorClass = InWeatherActorClass;
    ApplyEffectActorState();
}

void UWeatherSubsystem::ConfigureFromWorldData(UWorldData* InWorldData)
{
    check(IsInGameThread());

    WorldData = InWorldData;
    if (!IsValid(WorldData))
    {
        StopWeather();
        return;
    }

    const FLevelWeatherSettings& Settings = WorldData->Weather;
    bCommandOverrideActive = false;
    ApplyWeather(Settings.Preset, Settings.Intensity, Settings.bEnabled, -1.0f);
}

void UWeatherSubsystem::SetWeatherCamera(USceneComponent* InCamera)
{
    check(IsInGameThread());

    WeatherCamera = InCamera;
    ApplyEffectActorState();
}

bool UWeatherSubsystem::HasActiveSurfaceDeposits() const
{
    if (const AWeatherRuntimeActor* Native = Cast<AWeatherRuntimeActor>(ActiveWeatherActor.Get()))
    {
        return Native->HasSurfaceDeposits() || Native->GetSurfaceCoverage() > 0.0005f;
    }
    return false;
}

UTextureRenderTarget2D* UWeatherSubsystem::GetRoofDepthRenderTarget() const
{
    if (const AWeatherRuntimeActor* Native = Cast<AWeatherRuntimeActor>(ActiveWeatherActor.Get()))
    {
        return Native->GetRoofDepthRenderTarget();
    }
    return nullptr;
}

float UWeatherSubsystem::GetRemainingWeatherDurationSeconds() const
{
    return FMath::Max(0, RemainingWeatherTicks) * GetTickIntervalSeconds();
}

void UWeatherSubsystem::ResetWaterRainRippleMPC()
{
    UWorld* World = GetWorld();
    if (!IsValid(World)) return;
    if (const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(World))
    {
        UMaterialParameterCollection* MPC = Registry->ShaderLibraryMPC.Get();
        if (!IsValid(MPC) && !Registry->ShaderLibraryMPC.IsNull())
        {
            MPC = Registry->ShaderLibraryMPC.LoadSynchronous();
        }
        if (IsValid(MPC))
        {
            if (UMaterialParameterCollectionInstance* MPCInst = World->GetParameterCollectionInstance(MPC))
            {
                FLinearColor SurfaceParams(0.f, 0.f, 0.f, 0.f);
                if (MPCInst->GetVectorParameterValue(WeatherSubsystemParamNames::Param_WeatherSurfaceParams(), SurfaceParams))
                {
                    SurfaceParams.A = 0.0f;
                    MPCInst->SetVectorParameterValue(WeatherSubsystemParamNames::Param_WeatherSurfaceParams(), SurfaceParams);
                }
                FLinearColor FeatureFlags(1.f, 0.f, 0.f, 0.f);
                if (MPCInst->GetVectorParameterValue(WeatherSubsystemParamNames::Param_WeatherFeatureFlags(), FeatureFlags))
                {
                    FeatureFlags.G = 0.0f;
                    MPCInst->SetVectorParameterValue(WeatherSubsystemParamNames::Param_WeatherFeatureFlags(), FeatureFlags);
                }
                MPCInst->SetScalarParameterValue(WeatherSubsystemParamNames::Param_WeatherRainIntensity(), 0.0f);
                MPCInst->SetScalarParameterValue(WeatherSubsystemParamNames::Param_WeatherRainRipplesEnabled(), 0.0f);
            }
        }
    }
}

bool UWeatherSubsystem::ApplyWeather(
    const FString& Preset,
    const float Intensity,
    const bool bEnabled,
    const float DurationSeconds,
    const bool bFromCommand)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("UWeatherSubsystem::ApplyWeather must run on the game thread")))
    {
        return false;
    }

    const FString NormalizedPreset = NormalizePreset(Preset);
    if (NormalizedPreset.IsEmpty())
    {
        UE_LOG(LogTemp, Warning, TEXT("Unknown weather preset '%s'. Expected clear, rain, or snow."), *Preset);
        return false;
    }

    bWeatherSystemEnabled = bEnabled;
    CurrentPreset = bEnabled ? NormalizedPreset : FString(TEXT("clear"));
    CurrentIntensity = FMath::Clamp(FMath::IsFinite(Intensity) ? Intensity : 1.0f, 0.0f, 10.0f);

    if (DurationSeconds >= 0.0f)
    {
        const float TickInterval = GetTickIntervalSeconds();
        // Clamp before converting to int32, including infinite Blueprint duration inputs.
        const double Ticks = FMath::Clamp(double(DurationSeconds) / TickInterval, 1.0, double(MAX_int32));
        RemainingWeatherTicks = FMath::CeilToInt(Ticks);
        bCommandOverrideActive = true;
    }
    else
    {
        RemainingWeatherTicks = ResolveRandomDurationTicks();
        if (bFromCommand)
        {
            // Command-driven weather always gets an automatic duration timer just like auto-cycle weather.
            bCommandOverrideActive = true;
        }
    }

    ApplyEffectActorState();
    RestartTickTimer();
    if (UGameInstance* GI = GetGameInstance())
    {
        if (UGameManagerSubSystem* GameManager = GI->GetSubsystem<UGameManagerSubSystem>())
        {
            GameManager->RequestWorldStateSave();
        }
    }
    return true;
}

void UWeatherSubsystem::StopWeather()
{
    if (!IsInGameThread())
    {
        return;
    }

    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(WeatherTickHandle);
    }

    // Publish the stopped state before Blueprint notifications. A notification may re-enter
    // the subsystem, and must not see an enabled owner pointing at the actor being destroyed.
    bWeatherSystemEnabled = false;
    bCommandOverrideActive = false;
    CurrentPreset = TEXT("clear");
    RemainingWeatherTicks = 0;
    WorldData = nullptr;
    ApplyEffectActorState();
}

void UWeatherSubsystem::ShutdownWeather()
{
    // The scene and its receivers are being discarded. Drop its transient resources now.
    StopWeather();
    DestroyEffectActor();
}

void UWeatherSubsystem::RestartTickTimer()
{
    UWorld* World = GetWorld();
    if (!World)
    {
        return;
    }

    World->GetTimerManager().ClearTimer(WeatherTickHandle);
    if (!bWeatherSystemEnabled || (!IsValid(WorldData) && !bCommandOverrideActive))
    {
        return;
    }

    const float Interval = GetTickIntervalSeconds();
    World->GetTimerManager().SetTimer(
        WeatherTickHandle,
        this,
        &UWeatherSubsystem::WeatherTick,
        Interval,
        true,
        Interval);
}

void UWeatherSubsystem::WeatherTick()
{
    check(IsInGameThread());

    if (!bWeatherSystemEnabled || (!IsValid(WorldData) && !bCommandOverrideActive))
    {
        return;
    }

    if (RemainingWeatherTicks > 0)
    {
        --RemainingWeatherTicks;
    }

    if (RemainingWeatherTicks > 0)
    {
        return;
    }

    if (bCommandOverrideActive)
    {
        // A timed console/chat override expires back into the map-authored weather simulation (or clear if disabled).
        bCommandOverrideActive = false;
        if (!IsValid(WorldData) || !WorldData->Weather.bEnabled)
        {
            bWeatherSystemEnabled = false;
            CurrentPreset = TEXT("clear");
            ApplyEffectActorState();
            if (UWorld* World = GetWorld())
            {
                World->GetTimerManager().ClearTimer(WeatherTickHandle);
            }
            return;
        }
    }
    if (!IsValid(WorldData)) return;

    if (WorldData->Weather.bAutoCycle)
    {
        ChooseNextAutomaticWeather();
    }
    else
    {
        CurrentPreset = NormalizePreset(WorldData->Weather.Preset);
        if (CurrentPreset.IsEmpty())
        {
            CurrentPreset = TEXT("clear");
        }
        RemainingWeatherTicks = ResolveRandomDurationTicks();
        ApplyEffectActorState();
    }
}

void UWeatherSubsystem::ChooseNextAutomaticWeather()
{
    const float RainWeight = FMath::Max(0.0f, WorldData->Weather.RainWeight);
    const float SnowWeight = FMath::Max(0.0f, WorldData->Weather.SnowWeight);
    const float ClearWeight = FMath::Max(0.0f, WorldData->Weather.ClearWeight);
    const float TotalWeight = RainWeight + SnowWeight + ClearWeight;

    FString NextPreset(TEXT("clear"));
    if (TotalWeight > UE_SMALL_NUMBER)
    {
        const float Pick = FMath::FRandRange(0.0f, TotalWeight);
        if (Pick < RainWeight)
        {
            NextPreset = TEXT("rain");
        }
        else if (Pick < RainWeight + SnowWeight)
        {
            NextPreset = TEXT("snow");
        }
    }

    CurrentPreset = MoveTemp(NextPreset);
    CurrentIntensity = FMath::Clamp(WorldData->Weather.Intensity, 0.0f, 10.0f);
    RemainingWeatherTicks = ResolveRandomDurationTicks();
    ApplyEffectActorState();
}

void UWeatherSubsystem::ApplyEffectActorState()
{
    check(IsInGameThread());
    if (bApplyingEffectActorState)
    {
        bPendingEffectActorState = true;
        return;
    }
    bApplyingEffectActorState = true;
    ON_SCOPE_EXIT
    {
        bApplyingEffectActorState = false;
        if (bPendingEffectActorState)
        {
            bPendingEffectActorState = false;
            if (UWorld* PendingWorld = GetWorld(); IsValid(PendingWorld) && !PendingWorld->bIsTearingDown)
            {
                // CreateUObject is weak: queued publication cannot keep a subsystem alive.
                PendingWorld->GetTimerManager().SetTimerForNextTick(
                    FTimerDelegate::CreateUObject(this, &UWeatherSubsystem::ApplyEffectActorState));
            }
        }
    };

    const bool bNeedsEffectActor = bWeatherSystemEnabled && CurrentPreset != TEXT("clear");
    if (!bNeedsEffectActor)
    {
        if (auto* Native = Cast<AWeatherRuntimeActor>(ActiveWeatherActor.Get()); Native && (Native->HasSurfaceDeposits() || Native->IsPrecipitationVisible()))
        {
            Native->ConfigureWeather(TEXT("clear"), 0.f, WeatherCamera.Get());
            StartCameraFollowTicker();
            return;
        }
        ResetWaterRainRippleMPC();
        SyncWeatherRoofDepthToWaterActors(GetWorld(), nullptr);
        DestroyEffectActor();
        return;
    }

    UWorld* World = GetWorld();
    if (!IsValid(World) || World->bIsTearingDown)
    {
        return;
    }

    // Weather can start before the registry finishes loading, or with an old
    // soft path. The native actor owns the same working decal and precipitation.
    UClass* EffectClass = WeatherActorClass.Get();
    if (!FV3DRuntimeSafety::IsInstantiableClass(EffectClass))
        EffectClass = AWeatherRuntimeActor::StaticClass();
    AActor* EffectActor = ActiveWeatherActor.Get();
    if (!IsValid(EffectActor) || EffectActor->GetClass() != EffectClass)
    {
        DestroyEffectActor();
        if (bPendingEffectActorState || !bWeatherSystemEnabled) return;

        FActorSpawnParameters Params;
        Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
        Params.ObjectFlags |= RF_Transient;
        if (World->GetNetMode() == NM_DedicatedServer) return;
        EffectActor = World->SpawnActor<AActor>(EffectClass, FTransform::Identity, Params);
        // Spawn can fail or a Blueprint can destroy itself in BeginPlay. Never dereference
        // its result before validation, even when collision handling is AlwaysSpawn.
        if (!IsValid(EffectActor) || EffectActor->IsActorBeingDestroyed()) return;
        if (bPendingEffectActorState || !bWeatherSystemEnabled)
        {
            EffectActor->Destroy();
            return;
        }
        ActiveWeatherActor = EffectActor;
        // Existing Blueprint emitters use this parent rotation. The native sprite
        // batch and surface projection have absolute world-space rotations.
        EffectActor->SetActorRotation(FRotator(90.0f, 0.0f, 0.0f));
    }

    if (!IsValid(EffectActor) || EffectActor->IsActorBeingDestroyed())
    {
        return;
    }
    const auto IsCurrentActor = [this, EffectActor]()
    {
        return ActiveWeatherActor.Get() == EffectActor && IsValid(EffectActor)
            && !EffectActor->IsActorBeingDestroyed() && bWeatherSystemEnabled
            && !bPendingEffectActorState;
    };
    if (!IsCurrentActor()) return;

    USceneComponent* Camera = WeatherCamera.Get();

    // Weather effects must remain independent world actors.  Attaching the effect to the
    // character/camera makes it a child in the world hierarchy and can also inherit an
    // unwanted camera rotation/scale.  Keep it detached and copy only the camera's world
    // position instead.  The per-frame ticker below continues to follow camera movement.
    EffectActor->DetachFromActor(FDetachmentTransformRules::KeepWorldTransform);
    if (!IsCurrentActor()) return;
    if (IsValid(Camera))
    {
        EffectActor->SetActorLocation(Camera->GetComponentLocation(), false, nullptr, ETeleportType::TeleportPhysics);
        if (!IsCurrentActor()) return;
    }
    if (auto* Native = Cast<AWeatherRuntimeActor>(EffectActor))
    {
        Native->SetSurfaceMaterial(SurfaceMaterial);
        if (const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(World))
        {
            Native->SetShaderLibraryMPC(Registry->ResolveShaderLibraryMPC());
        }
        Native->SetRenderRadius(float(V3DStreamingPolicy::GetMaxRenderDistanceCm(this)));
        if (IsValid(WorldData))
        {
            Native->SetPrecipitationHeightLimit(
                WorldData->Weather.bLimitPrecipitationHeight,
                WorldData->Weather.MaxPrecipitationHeightCm);
        }
        else
        {
            Native->SetPrecipitationHeightLimit(false, 100000.0);
        }
        SyncWeatherRoofDepthToWaterActors(GetWorld(), Native->GetRoofDepthRenderTarget());
        SyncLocalWaterBoundsToWeather(World, Native);
        Native->ConfigureWeather(CurrentPreset, CurrentIntensity, Camera);
    }
    StartCameraFollowTicker();

    if (EffectActor->GetClass()->ImplementsInterface(UWeatherEffectInterface::StaticClass()))
    {
        // Interface events execute arbitrary Blueprint code. Re-resolve identity after every
        // event: a callback can stop weather, change class, travel, or destroy its receiver.
        IWeatherEffectInterface::Execute_SetWeatherCamera(EffectActor, Camera);
        if (!IsCurrentActor()) return;
        IWeatherEffectInterface::Execute_SetWeatherPreset(EffectActor, CurrentPreset);
        if (!IsCurrentActor()) return;
        IWeatherEffectInterface::Execute_SetWeatherIntensity(EffectActor, CurrentIntensity);
        if (!IsCurrentActor()) return;
        IWeatherEffectInterface::Execute_SetWeatherActive(EffectActor, true);
        if (!IsCurrentActor()) return;
    }

    EffectActor->SetActorHiddenInGame(false);
    if (IsCurrentActor()) EffectActor->SetActorTickEnabled(true);
}

void UWeatherSubsystem::StartCameraFollowTicker()
{
    check(IsInGameThread());

    if (CameraFollowTickerHandle.IsValid())
    {
        return;
    }

    CameraFollowTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
        FTickerDelegate::CreateUObject(this, &UWeatherSubsystem::TickWeatherActorFollow));
}

void UWeatherSubsystem::StopCameraFollowTicker()
{
    check(IsInGameThread());

    if (!CameraFollowTickerHandle.IsValid())
    {
        return;
    }

    FTSTicker::GetCoreTicker().RemoveTicker(CameraFollowTickerHandle);
    CameraFollowTickerHandle.Reset();
}

bool UWeatherSubsystem::TickWeatherActorFollow(float DeltaTime)
{
    // FTSTicker is driven on the game thread. Weak references guarantee that a camera or
    // weather actor destroyed during level travel is never dereferenced after destruction.
    AActor* EffectActor = ActiveWeatherActor.Get();
    USceneComponent* Camera = WeatherCamera.Get();
    if (!IsValid(EffectActor))
    {
        ActiveWeatherActor.Reset();
        CameraFollowTickerHandle.Reset();
        WaterBoundsSyncAccumulator = 0.0f;
        return false;
    }

    if (auto* Native = Cast<AWeatherRuntimeActor>(EffectActor))
    {
        Native->SetRenderRadius(float(V3DStreamingPolicy::GetMaxRenderDistanceCm(this)));
        if (IsValid(WorldData))
        {
            Native->SetPrecipitationHeightLimit(
                WorldData->Weather.bLimitPrecipitationHeight,
                WorldData->Weather.MaxPrecipitationHeightCm);
        }
        SyncWeatherRoofDepthToWaterActors(GetWorld(), Native->GetRoofDepthRenderTarget());
        WaterBoundsSyncAccumulator += FMath::IsFinite(DeltaTime) ? FMath::Max(0.0f, DeltaTime) : 0.0f;
        if (WaterBoundsSyncAccumulator >= 0.5f)
        {
            WaterBoundsSyncAccumulator = 0.0f;
            SyncLocalWaterBoundsToWeather(GetWorld(), Native);
        }
        if ((CurrentPreset == TEXT("clear") || !bWeatherSystemEnabled || CurrentIntensity <= 0.f) && !Native->HasSurfaceDeposits() && !Native->IsPrecipitationVisible())
        {
            CameraFollowTickerHandle.Reset();
            DestroyEffectActor();
            return false;
        }
        return true; // The native actor follows the final camera position in PostUpdateWork.
    }
    if (IsValid(Camera))
    {
        // Intentionally follow position only.  Rain/snow stays aligned to world space instead
        // of pitching/rolling with the player's view.  The actor remains at the world root.
        EffectActor->SetActorLocation(Camera->GetComponentLocation(), false, nullptr, ETeleportType::TeleportPhysics);
    }

    return true;
}

void UWeatherSubsystem::DestroyEffectActor()
{
    StopCameraFollowTicker();
    ResetWaterRainRippleMPC();
    SyncWeatherRoofDepthToWaterActors(GetWorld(), nullptr);

    AActor* EffectActor = ActiveWeatherActor.Get();
    // Relinquish ownership before calling user code. Re-entrant StopWeather must not notify
    // the same actor recursively, and a replacement spawned by a callback must stay owned.
    ActiveWeatherActor.Reset();
    if (!IsValid(EffectActor))
    {
        return;
    }

    if (EffectActor->GetClass()->ImplementsInterface(UWeatherEffectInterface::StaticClass()))
    {
        IWeatherEffectInterface::Execute_SetWeatherActive(EffectActor, false);
    }

    if (!IsValid(EffectActor) || EffectActor->IsActorBeingDestroyed()) return;
    EffectActor->DetachFromActor(FDetachmentTransformRules::KeepWorldTransform);
    if (IsValid(EffectActor) && !EffectActor->IsActorBeingDestroyed()) EffectActor->Destroy();
}

int32 UWeatherSubsystem::ResolveRandomDurationTicks() const
{
    if (!IsValid(WorldData))
    {
        return FMath::RandRange(180, 600);
    }

    const int32 MinTicks = FMath::Max(1, WorldData->Weather.MinDurationTicks);
    const int32 MaxTicks = FMath::Max(MinTicks, WorldData->Weather.MaxDurationTicks);
    return FMath::RandRange(MinTicks, MaxTicks);
}

float UWeatherSubsystem::GetTickIntervalSeconds() const
{
    const float Requested = IsValid(WorldData) ? WorldData->Weather.TickIntervalSeconds : 1.0f;
    return FMath::Clamp(
        FMath::IsFinite(Requested) ? Requested : 1.0f,
        MinWeatherTickIntervalSeconds,
        MaxWeatherTickIntervalSeconds);
}

FString UWeatherSubsystem::NormalizePreset(const FString& Preset)
{
    FString Value = Preset.TrimStartAndEnd().ToLower();
    if (Value == TEXT("clear") || Value == TEXT("rain") || Value == TEXT("snow"))
    {
        return Value;
    }
    return FString();
}
