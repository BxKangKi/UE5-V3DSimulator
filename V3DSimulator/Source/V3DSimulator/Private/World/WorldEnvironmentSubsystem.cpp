// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#include "World/WorldEnvironmentSubsystem.h"
#include "UObject/UObjectIterator.h"
#include "World/WorldData.h"
#include "Async/ParallelFor.h"
#include "Weather/WeatherSubsystem.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "EngineUtils.h"
#include "System/SoundEventSubsystem.h"
#include <algorithm>
#include <cmath>
#include "Components/PrimitiveComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "Materials/MaterialInterface.h"

namespace V3DAcousticsMath
{
    constexpr int32 RayCount = 32;
    constexpr float IndoorMaxDistCm = 1400.0f;
    constexpr float MinStructuralExtentCm = 110.0f;

    struct FFibonacciRay
    {
        FVector Direction = FVector::UpVector;
        bool bIsCeiling = false;
        uint8 Octant = 255;
    };

    inline const TArray<FFibonacciRay>& GetHemisphereRays()
    {
        static const TArray<FFibonacciRay> Rays = []()
        {
            TArray<FFibonacciRay> Table;
            Table.Reserve(RayCount);

            auto AddDir = [&Table](const double AzimuthRad, const double ElevDeg, const bool bCeil, const uint8 Oct)
            {
                const double ElevRad = FMath::DegreesToRadians(ElevDeg);
                const double CosE = FMath::Cos(ElevRad);
                FFibonacciRay Ray;
                Ray.Direction = FVector(CosE * FMath::Cos(AzimuthRad), CosE * FMath::Sin(AzimuthRad), FMath::Sin(ElevRad)).GetSafeNormal();
                Ray.bIsCeiling = bCeil;
                Ray.Octant = Oct;
                Table.Add(Ray);
            };

            // Tier 1 (8 rays): Direct zenith + 7 steep overhead ceiling rays (60..80 deg) for accurate roof detection.
            AddDir(0.0, 90.0, true, 255);
            for (int32 i = 0; i < 7; ++i)
            {
                const double Az = (TWO_PI * static_cast<double>(i)) / 7.0;
                const double Elev = (i % 2 == 0) ? 74.0 : 58.0;
                AddDir(Az, Elev, true, 255);
            }

            // Tier 2 (16 rays): 8-octant horizontal wall ring (+2 deg) + mid-wall ring (+18 deg) for azimuthal wall closure.
            for (int32 Oct = 0; Oct < 8; ++Oct)
            {
                const double AzBase = (TWO_PI * static_cast<double>(Oct)) / 8.0;
                AddDir(AzBase, 2.0, false, static_cast<uint8>(Oct));
                AddDir(AzBase + (PI / 8.0), 18.0, false, static_cast<uint8>(Oct));
            }

            // Tier 3 (8 rays): Upper-wall / corner rays (+36 deg) capturing tall walls, hallways, and room corners.
            for (int32 Oct = 0; Oct < 8; ++Oct)
            {
                const double Az = (TWO_PI * static_cast<double>(Oct)) / 8.0 + (PI / 16.0);
                AddDir(Az, 36.0, false, static_cast<uint8>(Oct));
            }

            return Table;
        }();
        return Rays;
    }

    inline float EstimateSurfaceAbsorption(const FHitResult& Hit)
    {
        FString Name;
        if (const UPhysicalMaterial* PM = Hit.PhysMaterial.Get(); IsValid(PM))
        {
            Name = PM->GetName();
        }
        else if (const UPrimitiveComponent* Comp = Hit.GetComponent(); IsValid(Comp))
        {
            if (const UMaterialInterface* Mat = Comp->GetMaterial(0); IsValid(Mat))
            {
                Name = Mat->GetName();
            }
        }
        if (Name.IsEmpty()) return 0.22f;
        if (Name.Contains(TEXT("concrete"), ESearchCase::IgnoreCase)
            || Name.Contains(TEXT("stone"), ESearchCase::IgnoreCase)
            || Name.Contains(TEXT("brick"), ESearchCase::IgnoreCase)
            || Name.Contains(TEXT("metal"), ESearchCase::IgnoreCase)
            || Name.Contains(TEXT("iron"), ESearchCase::IgnoreCase)
            || Name.Contains(TEXT("glass"), ESearchCase::IgnoreCase)
            || Name.Contains(TEXT("tile"), ESearchCase::IgnoreCase)
            || Name.Contains(TEXT("quartz"), ESearchCase::IgnoreCase)
            || Name.Contains(TEXT("asphalt"), ESearchCase::IgnoreCase))
        {
            return 0.08f; // Hard reflective architecture -> vivid reverb tail
        }
        if (Name.Contains(TEXT("wood"), ESearchCase::IgnoreCase)
            || Name.Contains(TEXT("plank"), ESearchCase::IgnoreCase))
        {
            return 0.20f;
        }
        if (Name.Contains(TEXT("cloth"), ESearchCase::IgnoreCase)
            || Name.Contains(TEXT("carpet"), ESearchCase::IgnoreCase)
            || Name.Contains(TEXT("dirt"), ESearchCase::IgnoreCase)
            || Name.Contains(TEXT("sand"), ESearchCase::IgnoreCase)
            || Name.Contains(TEXT("grass"), ESearchCase::IgnoreCase)
            || Name.Contains(TEXT("rubber"), ESearchCase::IgnoreCase))
        {
            return 0.45f; // Soft absorptive surfaces -> warmer, tighter decay
        }
        return 0.22f;
    }

    inline bool ContainsNonStructuralKeyword(const FString& Name)
    {
        if (Name.IsEmpty()) return false;
        static const TCHAR* IgnoredTokens[] = {
            TEXT("foliage"), TEXT("leaf"), TEXT("leaves"), TEXT("tree"), TEXT("bush"),
            TEXT("hedge"), TEXT("grass"), TEXT("plant"), TEXT("branch"), TEXT("shrub"),
            TEXT("fence"), TEXT("railing"), TEXT("wire"), TEXT("grate"), TEXT("water")
        };
        for (const TCHAR* Token : IgnoredTokens)
        {
            if (Name.Contains(Token, ESearchCase::IgnoreCase))
            {
                return true;
            }
        }
        return false;
    }

    inline bool IsStructuralEnclosureHit(const FHitResult& Hit)
    {
        if (!Hit.bBlockingHit) return false;
        const AActor* HitActor = Hit.GetActor();
        const UPrimitiveComponent* HitComp = Hit.GetComponent();
        if (!IsValid(HitComp)) return false;

        // Ignore pawns/characters, vehicles, and dynamic physics bodies.
        if (IsValid(HitActor) && HitActor->IsA<APawn>()) return false;
        const ECollisionChannel ObjectType = HitComp->GetCollisionObjectType();
        if (ObjectType == ECC_Pawn || ObjectType == ECC_Vehicle || ObjectType == ECC_PhysicsBody) return false;

        // Ignore instanced foliage/vegetation and keyword-tagged non-enclosing surfaces.
        if (IsValid(HitActor) && ContainsNonStructuralKeyword(HitActor->GetName())) return false;
        if (ContainsNonStructuralKeyword(HitComp->GetName())) return false;
        if (const UPhysicalMaterial* PhysMat = Hit.PhysMaterial.Get();
            IsValid(PhysMat) && ContainsNonStructuralKeyword(PhysMat->GetName()))
        {
            return false;
        }
        if (const UMaterialInterface* Mat = HitComp->GetMaterial(0);
            IsValid(Mat) && ContainsNonStructuralKeyword(Mat->GetName()))
        {
            return false;
        }
        if (HitComp->IsA<UInstancedStaticMeshComponent>())
        {
            // Instanced meshes are predominantly trees/foliage/small scattered props unless clearly huge architecture.
            const FVector BoundsSize = HitComp->Bounds.BoxExtent * 2.0;
            if (BoundsSize.GetMin() < 250.0) return false;
        }

        // Ignore small props (chairs, lamps, boxes, posts) so clutter does not trigger indoor state.
        const FVector BoxExtent = HitComp->Bounds.BoxExtent;
        if (!BoxExtent.ContainsNaN() && BoxExtent.GetMax() > 0.0 && (BoxExtent.GetMax() * 2.0) < MinStructuralExtentCm)
        {
            return false;
        }

        return true;
    }

    inline float ComputeDistanceWeight(const float HitDistCm, const float MaxIndoorCm)
    {
        if (!FMath::IsFinite(HitDistCm) || HitDistCm < 0.0f || MaxIndoorCm <= 1.0f || HitDistCm > MaxIndoorCm)
        {
            return 0.0f;
        }
        const float NormDist = FMath::Clamp(HitDistCm / MaxIndoorCm, 0.0f, 1.0f);
        return FMath::Clamp(1.0f - NormDist * 0.65f, 0.35f, 1.0f);
    }
}
#include "World/WaterQuerySubsystem.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/V3DSimulatorGameInstance.h"
#include "System/GameManagerSubSystem.h"
#include "Setting/GameSettings.h"
#include "NiagaraSystem.h"
#include "Engine/AssetManager.h"
#include "Engine/StreamableManager.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/AudioComponent.h"
#include "Sound/SoundAttenuation.h"
#include "Sound/SoundWaveProcedural.h"
#include "Sound/ReverbEffect.h"
#include "Kismet/GameplayStatics.h"

void UWorldEnvironmentSubsystem::Reset()
{
    ++Generation;
    if (AssetLoad) AssetLoad->CancelHandle();
    AssetLoad.Reset();
    if (UWorld* World = GetWorld()) World->GetTimerManager().ClearAllTimersForObject(this);
    for (auto& Pair : AmbientChannels)
    {
        if (IsValid(Pair.Value.Component)) Pair.Value.Component->Stop();
    }
    AmbientChannels.Empty();
    for (auto& Audio : FadingAmbient) if (IsValid(Audio)) Audio->Stop();
    FadingAmbient.Empty();
    for (auto& Audio : Effects) if (IsValid(Audio)) Audio->Stop();
    Effects.Empty();
    if (GetWorld()) UGameplayStatics::DeactivateReverbEffect(this, TEXT("V3DGeometry"));
    Defaults.Empty(); LoadedAssets.Empty();
    EventChoices.Empty(); FootstepLoops.Empty();
    Pcm.Empty(); Loading.Empty(); Failed.Empty(); CacheOrder.Empty(); CachedBytes = 0;
    Config = {};
    bAssetsReady = false;
    bAudioPaused = false;
    LastReverbBucket = -1; LastWet = -1.0f; CurrentReverbSendLevel = 0.0f;
    ReverbOverridePreset = INDEX_NONE; ReverbOverrideWet = 0.0f;
    for (FRoomProbeSample& Sample : RoomProbeSamples) Sample = {};
    NextRoomProbeRayIndex = 0; InFlightRoomProbeRays = 0;
    LastRoomProbeOrigin = FVector::ZeroVector; bHasRoomProbeOrigin = false;
    SmoothedCeilingRatio = 0.0f; SmoothedWallRatio = 0.0f; SmoothedEnclosureRatio = 0.0f;
    SmoothedOpenPortalDir = FVector::UpVector; SmoothedOpenPortalStrength = 0.0f;
    bHasEnclosureSmooth = false; EnclosureState = EV3DEnclosureState::Outdoor;
    bListenerIndoors = false; bWasListenerInWater = false; bHasWaterTransitionState = false; bWasRaining = false;
    SpatialAttenuation = nullptr; RoomReverb = nullptr; RoomReverbPresets.Empty();
}

void UWorldEnvironmentSubsystem::Deinitialize() { Reset(); Super::Deinitialize(); }

bool UWorldEnvironmentSubsystem::Configure(const TSharedPtr<FJsonObject>& Root, FString& Error)
{
    UWorld* World = GetWorld();
    if (!IsValid(World)) { Error = TEXT("World is unavailable."); return false; }
    FV3DEnvironmentConfig Parsed;
    if (!FV3DEnvironmentConfig::Parse(Root, Parsed, Error)) return false;
    auto* Events = World->GetSubsystem<USoundEventSubsystem>();
    auto ValidateEvent = [Events, &Error](const FString& Reference)
    {
        if (Reference.StartsWith(TEXT("event://")) && (!IsValid(Events) || !Events->HasEvent(FName(Reference.Mid(8)))))
        { Error = TEXT("Unknown audio event: ") + Reference; return false; }
        return true;
    };
    for (const FString* Reference : {&Parsed.Audio.DefaultFootstep, &Parsed.Audio.WaterEnter, &Parsed.Audio.WaterExit})
        if (!ValidateEvent(*Reference)) return false;
    for (const TArray<FString>* Arr : {&Parsed.Audio.WaterWadeSounds, &Parsed.Audio.SwimSurfaceSounds,
        &Parsed.Audio.SwimUnderwaterSounds, &Parsed.Audio.WetFootstepSounds})
        for (const FString& Ref : *Arr) if (!ValidateEvent(Ref)) return false;

    Reset(); Config = MoveTemp(Parsed);
    SpatialAttenuation = NewObject<USoundAttenuation>(this);
    auto& A = SpatialAttenuation->Attenuation;
    A.bAttenuate = true;
    A.bSpatialize = true;
    A.SpatializationAlgorithm = ESoundSpatializationAlgorithm::SPATIALIZATION_Default;
    A.bApplyNormalizationToStereoSounds = true;
    A.DistanceAlgorithm = EAttenuationDistanceModel::NaturalSound;
    A.AttenuationShape = EAttenuationShape::Sphere;
    A.AttenuationShapeExtents = FVector(140.0f);
    A.FalloffDistance = 2800.0f;
    A.bAttenuateWithLPF = true;
    A.LPFRadiusMin = 350.0f;
    A.LPFRadiusMax = 2800.0f;
    A.LPFFrequencyAtMin = 20000.0f;
    A.LPFFrequencyAtMax = 2400.0f;
    A.bEnableOcclusion = Config.Audio.bGlobalAcoustics;
    A.OcclusionTraceChannel = ECC_Visibility;
    A.OcclusionLowPassFilterFrequency = 1500.0f;
    A.OcclusionVolumeAttenuation = 0.42f;
    A.OcclusionInterpolationTime = 0.18f;
    A.bEnableReverbSend = Config.Audio.bGlobalAcoustics;
    A.ReverbSendMethod = EReverbSendMethod::Linear;
    A.ReverbWetLevelMin = 0.22f;
    A.ReverbWetLevelMax = 0.85f;
    A.ReverbDistanceMin = 150.0f;
    A.ReverbDistanceMax = 2800.0f;

    auto MakeReverbPreset = [this](const float ReflDelay, const float ReflGain, const float LateDelayVal,
        const float Decay, const float Dens, const float Diff, const float GainHFVal, const float DecayHF,
        const float LateGainVal, const float MasterGain) -> UReverbEffect*
    {
        UReverbEffect* Fx = NewObject<UReverbEffect>(this);
        Fx->bBypassEarlyReflections = false;
        Fx->ReflectionsDelay = ReflDelay;
        Fx->ReflectionsGain = ReflGain;
        Fx->bBypassLateReflections = false;
        Fx->LateDelay = LateDelayVal;
        Fx->DecayTime = Decay;
        Fx->Density = Dens;
        Fx->Diffusion = Diff;
        Fx->AirAbsorptionGainHF = 0.92f;
        Fx->GainHF = GainHFVal;
        Fx->DecayHFRatio = DecayHF;
        Fx->LateGain = LateGainVal;
        Fx->Gain = MasterGain;
        return Fx;
    };
    RoomReverbPresets.Reset(5);
    // 0: Small tight room (crisp early reflections, short decay)
    RoomReverbPresets.Add(MakeReverbPreset(0.008f, 1.35f, 0.014f, 0.65f, 0.82f, 0.84f, 0.80f, 0.72f, 1.10f, 0.92f));
    // 1: Medium indoor room (distinct room body and natural tail)
    RoomReverbPresets.Add(MakeReverbPreset(0.016f, 1.25f, 0.024f, 1.35f, 0.88f, 0.88f, 0.72f, 0.66f, 1.35f, 0.95f));
    // 2: Large hall / warehouse (spacious reflections, long tail)
    RoomReverbPresets.Add(MakeReverbPreset(0.028f, 1.15f, 0.038f, 2.45f, 0.92f, 0.90f, 0.64f, 0.58f, 1.55f, 0.98f));
    // 3: Cathedral / cavern / tall atrium (deep resonant reverb)
    RoomReverbPresets.Add(MakeReverbPreset(0.042f, 1.05f, 0.056f, 3.85f, 0.95f, 0.92f, 0.56f, 0.50f, 1.75f, 1.00f));
    // 4: Walled courtyard / alley (slapback reflections, open sky)
    RoomReverbPresets.Add(MakeReverbPreset(0.024f, 1.40f, 0.032f, 0.95f, 0.72f, 0.78f, 0.86f, 0.75f, 0.85f, 0.85f));
    RoomReverb = RoomReverbPresets[1];

    if (World->GetNetMode() != NM_DedicatedServer)
    {
        if (auto* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
        {
            TArray<FSoftObjectPath> Paths;
            for (const auto* Settings : {&Registry->AudioDefaults.Footstep, &Registry->AudioDefaults.Water,
                &Registry->AudioDefaults.Underwater, &Registry->AudioDefaults.EnvironmentMusic})
                for (const auto& Soft : Settings->Sounds) if (!Soft.IsNull()) Paths.AddUnique(Soft.ToSoftObjectPath());
            for (const auto& Binding : Registry->AudioDefaults.Footsteps)
            {
                for (const auto& Sound : Binding.Sounds) if (!Sound.IsNull()) Paths.AddUnique(Sound.ToSoftObjectPath());
                if (!Binding.Effect.IsNull()) Paths.AddUnique(Binding.Effect.ToSoftObjectPath());
            }
            const uint64 Token = Generation;
            auto Ready = [this, Token, Paths]()
            {
                if (Token != Generation) return;
                for (const auto& Path : Paths) if (auto* Object = Path.ResolveObject()) LoadedAssets.Add(Object);
                if (auto* R = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
                {
                    auto Add = [this](const TCHAR* Key, const FV3DDefaultSoundSettings& Settings)
                    {
                        auto& List = Defaults.FindOrAdd(Key); List.bLoop = Settings.bLoop;
                        for (const auto& Source : Settings.Sounds) if (Source.Get()) List.Sounds.Add(Source.Get());
                    };
                    Add(TEXT("Footstep"), R->AudioDefaults.Footstep);
                    Add(TEXT("Water"), R->AudioDefaults.Water);
                    Add(TEXT("Underwater"), R->AudioDefaults.Underwater);
                    Add(TEXT("Music"), R->AudioDefaults.EnvironmentMusic);
                }
                bAssetsReady = true;
            };
            if (Paths.IsEmpty()) Ready();
            else
            {
                AssetLoad = UAssetManager::GetStreamableManager().RequestAsyncLoad(Paths,
                    FStreamableDelegate::CreateWeakLambda(this, MoveTemp(Ready)));
                if (!AssetLoad) bAssetsReady = true;
            }
        }
        else bAssetsReady = true;

        RequestPcm(Config.Audio.DefaultFootstep);
        RequestPcm(Config.Audio.WaterEnter);
        RequestPcm(Config.Audio.WaterExit);
        for (const TArray<FString>* Arr : {&Config.Audio.WaterWadeSounds, &Config.Audio.SwimSurfaceSounds,
            &Config.Audio.SwimUnderwaterSounds, &Config.Audio.WetFootstepSounds})
            for (const FString& Ref : *Arr) RequestPcm(Ref);
    }
#if PLATFORM_ANDROID || PLATFORM_IOS
    constexpr float Interval = .4f;
#else
    constexpr float Interval = .2f;
#endif
    World->GetTimerManager().SetTimer(Timer, this, &UWorldEnvironmentSubsystem::Poll, Interval, true);
    return true;
}

float UWorldEnvironmentSubsystem::GetOutdoorEnclosureGain() const
{
    if (bWasListenerInWater || SmoothedEnclosureRatio >= 0.96f) return 0.0f;
    const float EnclosureAttenAlpha = FMath::SmoothStep(0.14f, 0.92f, FMath::Clamp(SmoothedEnclosureRatio, 0.0f, 1.0f));
    return FMath::Lerp(1.0f, 0.08f, EnclosureAttenAlpha);
}

bool UWorldEnvironmentSubsystem::SetAmbientChannel(const FName Channel, const FString& SoundRef,
    const float Volume, const float FadeSeconds, const bool bLoop,
    const bool bExterior, const bool bUnderwaterExempt, const float Pitch)
{
    UWorld* World = GetWorld();
    if (!IsValid(World) || World->GetNetMode() == NM_DedicatedServer || Channel.IsNone()) return false;
    const FString TrimmedRef = SoundRef.TrimStartAndEnd();
    const float SafeVol = FMath::IsFinite(Volume) ? FMath::Clamp(Volume, 0.0f, 4.0f) : 0.0f;
    const float SafeFade = FMath::IsFinite(FadeSeconds) ? FMath::Clamp(FadeSeconds, 0.0f, 30.0f) : 1.0f;
    const float SafePitch = FMath::IsFinite(Pitch) ? FMath::Clamp(Pitch, 0.25f, 4.0f) : 1.0f;

    if (TrimmedRef.IsEmpty() || TrimmedRef.Equals(TEXT("none"), ESearchCase::IgnoreCase) || SafeVol <= 0.0005f)
    {
        StopAmbientChannel(Channel, SafeFade);
        return true;
    }

    FV3DManagedAmbientChannel& Entry = AmbientChannels.FindOrAdd(Channel);
    const bool bSoundChanged = !Entry.SoundRef.Equals(TrimmedRef, ESearchCase::CaseSensitive) || (Entry.bLoop != bLoop);
    if (bSoundChanged && IsValid(Entry.Component))
    {
        if (SafeFade > KINDA_SMALL_NUMBER && Entry.Component->IsPlaying())
        {
            Entry.Component->FadeOut(SafeFade, 0.0f);
            FadingAmbient.Add(Entry.Component);
            while (FadingAmbient.Num() > 8)
            {
                if (IsValid(FadingAmbient[0])) FadingAmbient[0]->Stop();
                FadingAmbient.RemoveAt(0);
            }
        }
        else
        {
            Entry.Component->Stop();
        }
        Entry.Component = nullptr;
    }

    Entry.SoundRef = TrimmedRef;
    Entry.TargetVolume = SafeVol;
    Entry.FadeSeconds = SafeFade;
    Entry.Pitch = SafePitch;
    Entry.bLoop = bLoop;
    Entry.bExterior = bExterior;
    Entry.bUnderwaterExempt = bUnderwaterExempt;

    if (TrimmedRef.StartsWith(TEXT("v3d://sound/")))
    {
        RequestPcm(TrimmedRef);
    }

    if (!bAudioPaused && !World->IsPaused())
    {
        FVector Eye = FVector::ZeroVector;
        if (APlayerController* PC = World->GetFirstPlayerController(); IsValid(PC) && IsValid(PC->PlayerCameraManager))
        {
            Eye = PC->PlayerCameraManager->GetCameraLocation();
        }
        UpdateManagedAmbientChannels(World, Eye);
    }
    return true;
}

void UWorldEnvironmentSubsystem::StopAmbientChannel(const FName Channel, const float FadeSeconds)
{
    FV3DManagedAmbientChannel* Entry = AmbientChannels.Find(Channel);
    if (!Entry) return;
    const float SafeFade = FMath::IsFinite(FadeSeconds) ? FMath::Clamp(FadeSeconds, 0.0f, 30.0f) : 0.35f;
    if (IsValid(Entry->Component))
    {
        if (SafeFade > KINDA_SMALL_NUMBER && Entry->Component->IsPlaying() && !bAudioPaused)
        {
            Entry->Component->FadeOut(SafeFade, 0.0f);
            FadingAmbient.Add(Entry->Component);
        }
        else
        {
            Entry->Component->Stop();
        }
        Entry->Component = nullptr;
    }
    AmbientChannels.Remove(Channel);
}

void UWorldEnvironmentSubsystem::StopAllAmbientChannels(const float FadeSeconds)
{
    TArray<FName> Keys;
    AmbientChannels.GetKeys(Keys);
    for (const FName& Key : Keys)
    {
        StopAmbientChannel(Key, FadeSeconds);
    }
}

void UWorldEnvironmentSubsystem::SetReverbOverride(const int32 PresetIndex, const float WetLevel, const float FadeSeconds)
{
    if (PresetIndex < 0 || PresetIndex >= RoomReverbPresets.Num())
    {
        ReverbOverridePreset = INDEX_NONE;
        ReverbOverrideWet = 0.0f;
        LastReverbBucket = -1;
        LastWet = -1.0f;
        return;
    }
    ReverbOverridePreset = PresetIndex;
    ReverbOverrideWet = FMath::IsFinite(WetLevel) ? FMath::Clamp(WetLevel, 0.0f, 1.0f) : 0.5f;
    LastReverbBucket = PresetIndex;
    LastWet = ReverbOverrideWet;
    CurrentReverbSendLevel = ReverbOverrideWet;
    if (ReverbOverrideWet <= 0.001f)
    {
        UGameplayStatics::DeactivateReverbEffect(this, TEXT("V3DGeometry"));
        return;
    }
    RoomReverb = RoomReverbPresets[PresetIndex];
    const float SafeFade = FMath::IsFinite(FadeSeconds) ? FMath::Clamp(FadeSeconds, 0.05f, 5.0f) : 0.35f;
    UGameplayStatics::ActivateReverbEffect(this, RoomReverb, TEXT("V3DGeometry"), 2.0f, ReverbOverrideWet, SafeFade);
}

void UWorldEnvironmentSubsystem::SetAudioPaused(const bool bPaused)
{
    bAudioPaused = bPaused;
    for (auto& Pair : AmbientChannels)
    {
        if (IsValid(Pair.Value.Component))
        {
            Pair.Value.Component->bIsUISound = false;
            Pair.Value.Component->SetPaused(bPaused);
        }
    }
    for (TObjectPtr<UAudioComponent>& Comp : FadingAmbient)
    {
        if (IsValid(Comp))
        {
            Comp->bIsUISound = false;
            Comp->SetPaused(bPaused);
        }
    }
    for (TObjectPtr<UAudioComponent>& Comp : Effects)
    {
        if (IsValid(Comp))
        {
            Comp->bIsUISound = false;
            Comp->SetPaused(bPaused);
        }
    }
}

bool UWorldEnvironmentSubsystem::IsUnderwaterExemptComponent(const UAudioComponent* Audio) const
{
    if (!IsValid(Audio)) return false;
    for (const auto& Pair : AmbientChannels)
    {
        if (Pair.Value.bUnderwaterExempt && Pair.Value.Component == Audio) return true;
    }
    return false;
}

void UWorldEnvironmentSubsystem::UpdateManagedAmbientChannels(UWorld* World, const FVector& Eye)
{
    if (!IsValid(World) || bAudioPaused || World->IsPaused()) return;
    FadingAmbient.RemoveAll([](const auto& C) { return !IsValid(C) || !C->IsPlaying(); });
    const float EnvCatVol = UGameSettings::ResolveEffectiveVolume(this, EAudioVolumeCategory::Environment);
    const float WaterCatVol = UGameSettings::ResolveEffectiveVolume(this, EAudioVolumeCategory::Water);
    const float OutdoorGain = GetOutdoorEnclosureGain();

    for (auto& Pair : AmbientChannels)
    {
        FV3DManagedAmbientChannel& Ch = Pair.Value;
        const float CategoryScale = Ch.bUnderwaterExempt ? WaterCatVol : EnvCatVol;
        const float EnclosureScale = (Ch.bExterior && !Ch.bUnderwaterExempt) ? OutdoorGain : 1.0f;
        const float EffectiveVol = FMath::Clamp(Ch.TargetVolume * CategoryScale * EnclosureScale, 0.0f, 4.0f);

        if (!IsValid(Ch.Component))
        {
            if (EffectiveVol <= 0.0005f) continue;
            USoundBase* Sound = ResolveSound(Ch.SoundRef, TEXT("Music"), Ch.bLoop);
            if (!IsValid(Sound)) continue;
            if (UAudioComponent* Comp = UGameplayStatics::CreateSound2D(this, Sound, EffectiveVol, Ch.Pitch, 0.0f, nullptr, false, true))
            {
                Comp->bIsUISound = false;
                Comp->bAutoDestroy = false;
                Ch.Component = Comp;
                if (Ch.FadeSeconds > 0.05f)
                {
                    Comp->FadeIn(Ch.FadeSeconds, EffectiveVol);
                }
                else
                {
                    Comp->Play();
                }
            }
        }
        else
        {
            Ch.Component->bIsUISound = false;
            Ch.Component->SetPitchMultiplier(Ch.Pitch);
            if (EffectiveVol <= 0.0005f)
            {
                if (Ch.Component->IsPlaying())
                {
                    Ch.Component->AdjustVolume(FMath::Min(Ch.FadeSeconds, 0.45f), 0.0001f);
                }
            }
            else
            {
                if (!Ch.Component->IsPlaying())
                {
                    if (Ch.FadeSeconds > 0.05f) Ch.Component->FadeIn(Ch.FadeSeconds, EffectiveVol);
                    else Ch.Component->Play();
                }
                else
                {
                    Ch.Component->AdjustVolume(FMath::Clamp(Ch.FadeSeconds * 0.5f, 0.15f, 1.5f), EffectiveVol);
                }
            }
        }

        if (IsValid(Ch.Component))
        {
            if (Ch.bExterior && !Ch.bUnderwaterExempt)
            {
                ApplyOutdoorDirectionalSpatialAudio(Ch.Component, Eye, true);
            }
            if (!Ch.bUnderwaterExempt)
            {
                ApplyUnderwaterMuffle(Ch.Component);
            }
            else
            {
                Ch.Component->SetLowPassFilterEnabled(false);
            }
        }
    }

    for (TObjectPtr<UAudioComponent>& Fading : FadingAmbient)
    {
        if (IsValid(Fading) && Fading->IsPlaying())
        {
            ApplyOutdoorDirectionalSpatialAudio(Fading, Eye, true);
        }
    }
}

void UWorldEnvironmentSubsystem::PlayWaterTransitionSound(const FString& Reference, const FString& DefaultKey, const float Volume)
{
    UWorld* World = GetWorld();
    if (!IsValid(World) || bAudioPaused || World->IsPaused() || World->GetNetMode() == NM_DedicatedServer) return;
    if (Reference.IsEmpty() || Reference.Equals(TEXT("none"), ESearchCase::IgnoreCase)) return;
    const float EffectiveVol = Volume * UGameSettings::ResolveEffectiveVolume(this, EAudioVolumeCategory::Water);
    if (EffectiveVol <= 0.001f) return;
    USoundBase* Sound = ResolveSound(Reference, DefaultKey, false);
    if (!IsValid(Sound)) return;
    if (UAudioComponent* Comp = UGameplayStatics::CreateSound2D(this, Sound, EffectiveVol, FMath::FRandRange(0.95f, 1.05f), 0.0f, nullptr, false, true))
    {
        Comp->bIsUISound = false;
        Comp->Play();
        Effects.Add(Comp);
        if (Cast<USoundWaveProcedural>(Sound))
        {
            V3DSoundPlayback::StopOneShot(this, Comp, Sound->Duration, 1.0f);
        }
    }
}

void UWorldEnvironmentSubsystem::Poll()
{
    UWorld* World = GetWorld();
    if (!IsValid(World) || bAudioPaused || World->IsPaused()) return;
    if (const auto* Manager = UGameManagerSubSystem::GetSubSystem(this); Manager && Manager->IsWorldLoading()) return;
    auto* PC = World->GetFirstPlayerController();
    if (!IsValid(PC) || !IsValid(PC->GetPawn())) return;
    if (World->GetNetMode() == NM_DedicatedServer || !bAssetsReady || !IsValid(PC->PlayerCameraManager)) return;

    const FVector Eye = PC->PlayerCameraManager->GetCameraLocation();
    FWaterQueryResult Wet;
    if (auto* Water = UWaterQuerySubsystem::Get(this))
    {
        Water->QueryWaterAtLocation(Eye, EWaterQueryMode::Strict, EWaterQueryPurpose::Interaction, Wet);
    }
    const bool bUnderwaterChanged = !bHasWaterTransitionState || (Wet.bInWater != bWasListenerInWater);
    if (bHasWaterTransitionState && Wet.bInWater != bWasListenerInWater)
    {
        if (Wet.bInWater)
        {
            PlayWaterTransitionSound(Config.Audio.WaterEnter, TEXT("WaterEnter"), 0.52f);
        }
        else
        {
            PlayWaterTransitionSound(Config.Audio.WaterExit, TEXT("WaterExit"), 0.48f);
        }
    }
    bWasListenerInWater = Wet.bInWater;
    bHasWaterTransitionState = true;

    bool bIsRainingNow = false;
    if (UGameInstance* GI = World->GetGameInstance())
    {
        if (const UWeatherSubsystem* WeatherSub = GI->GetSubsystem<UWeatherSubsystem>())
        {
            bIsRainingNow = WeatherSub->IsWeatherActive()
                && WeatherSub->GetCurrentWeatherIntensity() > 0.05f
                && WeatherSub->GetCurrentWeatherPreset().Equals(TEXT("rain"), ESearchCase::IgnoreCase);
        }
    }
    bWasRaining = bIsRainingNow;

    UpdateManagedAmbientChannels(World, Eye);
    if (bUnderwaterChanged)
    {
        RefreshWorldUnderwaterMuffle(World);
    }
    ProbeRoom(Eye, PC->GetPawn());
}

void UWorldEnvironmentSubsystem::RequestPcm(const FString& Reference)
{
    if (Reference.StartsWith(TEXT("event://"))) return;
    if (Reference.IsEmpty() || Reference == TEXT("none") || Pcm.Contains(Reference) || Loading.Contains(Reference) || Failed.Contains(Reference)) return;
    if (Loading.Num() >= 2) return; // Poll retries keys deferred by this bounded queue.
    auto* Loader = URuntimeSoundSubsystem::Get(this);
    if (!Loader) return;
    Loading.Add(Reference);
    const uint64 Token = Generation;
    TWeakObjectPtr<UWorldEnvironmentSubsystem> Weak(this);
#if PLATFORM_ANDROID || PLATFORM_IOS
    constexpr int64 SoundLimit = 8ll * 1024 * 1024;
#else
    constexpr int64 SoundLimit = 16ll * 1024 * 1024;
#endif
    Loader->LoadPcmAsync(Reference, [Weak, Token, Reference](FV3DPcmPtr Result, const FString& Error)
    {
        auto* Self = Weak.Get(); if (!Self || Self->Generation != Token) return;
        Self->Loading.Remove(Reference);
        if (!Result.IsValid())
        {
            Self->Failed.Add(Reference);
            UE_LOG(LogTemp, Warning, TEXT("Environment audio fallback: %s (%s)"), *Reference, *Error);
            return;
        }
        if (Reference == Self->Config.Audio.DefaultFootstep && (Result->NumChannels != 1 || Result->NumFrames > Result->SampleRate * 2))
        { Self->Failed.Add(Reference); return; }
#if PLATFORM_ANDROID || PLATFORM_IOS
        constexpr int64 Budget = 16ll * 1024 * 1024;
#else
        constexpr int64 Budget = 32ll * 1024 * 1024;
#endif
        while (Self->CachedBytes + Result->Bytes.Num() > Budget && !Self->CacheOrder.IsEmpty())
        {
            const FString Old = Self->CacheOrder[0]; Self->CacheOrder.RemoveAt(0);
            if (auto* Entry = Self->Pcm.Find(Old))
            {
                if (Entry->IsValid()) Self->CachedBytes = FMath::Max<int64>(0, Self->CachedBytes - (*Entry)->Bytes.Num());
            }
            Self->Pcm.Remove(Old);
        }
        Self->CachedBytes += Result->Bytes.Num();
        Self->Pcm.Add(Reference, Result); Self->CacheOrder.Add(Reference);
    }, SoundLimit);
}

USoundBase* UWorldEnvironmentSubsystem::ResolveSound(const FString& Reference, const FString& DefaultKey, bool bLoop)
{
    if (Reference == TEXT("none")) return nullptr;
    if (Reference.StartsWith(TEXT("event://")))
    {
        UWorld* World = GetWorld();
        auto* Events = IsValid(World) ? World->GetSubsystem<USoundEventSubsystem>() : nullptr;
        if (!IsValid(Events)) return nullptr;
        FString& Selected = EventChoices.FindOrAdd(Reference);
        if (Selected.IsEmpty()) Selected = Events->PickReference(FName(Reference.Mid(8)));
        if (Selected.IsEmpty()) return nullptr;
        auto* Sound = ResolveSound(Selected, DefaultKey, bLoop);
        if (Sound) EventChoices.Remove(Reference);
        return Sound;
    }
    if (!Reference.IsEmpty())
    {
        RequestPcm(Reference);
        if (const auto* Found = Pcm.Find(Reference))
        {
            return V3DSoundPlayback::CreatePcm(this, *Found, bLoop);
        }
        if (!Failed.Contains(Reference)) return nullptr;
    }
    const auto* FoundDefault = Defaults.Find(DefaultKey);
    return FoundDefault && !FoundDefault->Sounds.IsEmpty()
        ? V3DSoundPlayback::CreateAsset(this, FoundDefault->Sounds[FMath::RandHelper(FoundDefault->Sounds.Num())].Get(), bLoop) : nullptr;
}

USoundBase* UWorldEnvironmentSubsystem::ResolveArraySound(const TArray<FString>& Refs, int32& InOutLastIndex, const bool bLoop)
{
    if (Refs.IsEmpty()) return nullptr;
    const int32 Count = Refs.Num();
    int32 StartIdx = FMath::RandHelper(Count);
    if (Count > 1 && StartIdx == InOutLastIndex)
    {
        StartIdx = (StartIdx + 1) % Count;
    }
    for (int32 Step = 0; Step < Count; ++Step)
    {
        const int32 Idx = (StartIdx + Step) % Count;
        const FString& Ref = Refs[Idx];
        if (Ref.IsEmpty() || Ref == TEXT("none")) continue;
        if (USoundBase* Sound = ResolveSound(Ref, FString(), bLoop); IsValid(Sound))
        {
            InOutLastIndex = Idx;
            return Sound;
        }
    }
    return nullptr;
}

bool UWorldEnvironmentSubsystem::ResolveLoop(const FString& Reference, const FString& Key, TOptional<bool> Override) const
{
    if (Override.IsSet()) return Override.GetValue();
    if (Reference.StartsWith(TEXT("event://")))
    {
        UWorld* World = GetWorld();
        auto* Events = IsValid(World) ? World->GetSubsystem<USoundEventSubsystem>() : nullptr;
        return IsValid(Events) && Events->IsLooping(FName(Reference.Mid(8)));
    }
    if (const auto* Default = Defaults.Find(Key)) return Default->bLoop;
    return Key != TEXT("Footstep");
}


namespace V3DWaterAudioSynth
{
    constexpr int32 SampleRate = 48000;
    constexpr int32 NumChannels = 2;

    inline float NextRandSigned(uint64& State)
    {
        State ^= State >> 12;
        State ^= State << 25;
        State ^= State >> 27;
        const uint64 Out = State * 0x2545F4914F6CDD1DULL;
        return (static_cast<float>(static_cast<uint32>(Out >> 40)) / 8388607.5f) - 1.0f;
    }

    inline FV3DPcmPtr BuildOneShotPcmFromStereoFloat(const TArray<float>& Left, const TArray<float>& Right)
    {
        const int32 NumFrames = FMath::Min(Left.Num(), Right.Num());
        TSharedPtr<FV3DDecodedPcm16, ESPMode::ThreadSafe> Out = MakeShared<FV3DDecodedPcm16, ESPMode::ThreadSafe>();
        Out->SampleRate = SampleRate;
        Out->NumChannels = NumChannels;
        Out->NumFrames = NumFrames;
        Out->Bytes.SetNumUninitialized(NumFrames * NumChannels * sizeof(int16));
        int16* Dest = reinterpret_cast<int16*>(Out->Bytes.GetData());
        const int32 FadeOutFrames = FMath::Min(NumFrames / 8, SampleRate / 40);
        for (int32 i = 0; i < NumFrames; ++i)
        {
            float Env = 1.0f;
            if (i >= NumFrames - FadeOutFrames && FadeOutFrames > 0)
            {
                Env = static_cast<float>(NumFrames - 1 - i) / static_cast<float>(FadeOutFrames);
            }
            const float L = std::tanh(Left[i] * Env * 1.15f) * 0.92f;
            const float R = std::tanh(Right[i] * Env * 1.15f) * 0.92f;
            Dest[i * 2] = static_cast<int16>(FMath::Clamp(FMath::RoundToInt(L * 32767.0f), -32767, 32767));
            Dest[i * 2 + 1] = static_cast<int16>(FMath::Clamp(FMath::RoundToInt(R * 32767.0f), -32767, 32767));
        }
        return Out;
    }

    FV3DPcmPtr SynthesizeWaterWadeBurst(const int32 Variant)
    {
        constexpr int32 NumFrames = (SampleRate * 38) / 100; // 0.38s crisp water-wade splash
        TArray<float> Left;
        TArray<float> Right;
        Left.SetNumZeroed(NumFrames);
        Right.SetNumZeroed(NumFrames);

        uint64 RngL = 0x517CC1B727220A95ull ^ (static_cast<uint64>(Variant + 1) * 0x9E3779B97F4A7C15ull);
        uint64 RngR = 0x94D049BB133111EBull ^ (static_cast<uint64>(Variant + 5) * 0xBF58476D1CE4E5B9ull);

        float lpBodyL = 0.f, hpBodyL = 0.f, lpBodyR = 0.f, hpBodyR = 0.f;
        float lpSplashL = 0.f, hpSplashL = 0.f, lpSplashR = 0.f, hpSplashR = 0.f;
        float lpSprayL = 0.f, hpSprayL = 0.f, lpSprayR = 0.f, hpSprayR = 0.f;

        const float VariantTone = 0.92f + 0.06f * static_cast<float>(Variant & 3);
        for (int32 i = 0; i < NumFrames; ++i)
        {
            const float t = static_cast<float>(i) / static_cast<float>(SampleRate);
            const float nL = NextRandSigned(RngL);
            const float nR = NextRandSigned(RngR);

            // 1. Water-entry slap / splash transient (peaks at ~22ms, decays smoothly).
            const float SlapEnv = FMath::Clamp(t / 0.014f, 0.0f, 1.0f) * FMath::Exp(-t * 14.5f);
            lpSplashL += (0.30f * VariantTone) * (nL - lpSplashL);
            hpSplashL += (0.09f * VariantTone) * (lpSplashL - hpSplashL);
            lpSplashR += (0.30f * VariantTone) * (nR - lpSplashR);
            hpSplashR += (0.09f * VariantTone) * (lpSplashR - hpSplashR);
            const float SplashL = (lpSplashL - hpSplashL) * SlapEnv * 1.15f;
            const float SplashR = (lpSplashR - hpSplashR) * SlapEnv * 1.15f;

            // 2. Submerged leg displacement swoosh (warm mid-low body 280-900 Hz).
            const float BodyEnv = FMath::Clamp(t / 0.045f, 0.0f, 1.0f) * FMath::Exp(-FMath::Max(0.0f, t - 0.03f) * 8.0f);
            lpBodyL += 0.13f * (nL - lpBodyL);
            hpBodyL += 0.025f * (lpBodyL - hpBodyL);
            lpBodyR += 0.13f * (nR - lpBodyR);
            hpBodyR += 0.025f * (lpBodyR - hpBodyR);
            const float BodyL = (lpBodyL - hpBodyL) * BodyEnv * 1.35f;
            const float BodyR = (lpBodyR - hpBodyR) * BodyEnv * 1.35f;

            // 3. Soft frothy spray tail (airy high-band foam, zero tonal drops).
            const float SprayEnv = FMath::Clamp((t - 0.02f) / 0.06f, 0.0f, 1.0f) * FMath::Exp(-FMath::Max(0.0f, t - 0.05f) * 9.5f);
            lpSprayL += 0.48f * (nL - lpSprayL);
            hpSprayL += 0.24f * (lpSprayL - hpSprayL);
            lpSprayR += 0.48f * (nR - lpSprayR);
            hpSprayR += 0.24f * (lpSprayR - hpSprayR);
            const float SprayL = (lpSprayL - hpSprayL) * SprayEnv * 0.48f;
            const float SprayR = (lpSprayR - hpSprayR) * SprayEnv * 0.48f;

            Left[i] = SplashL + BodyL + SprayL;
            Right[i] = SplashR + BodyR + SprayR;
        }
        return BuildOneShotPcmFromStereoFloat(Left, Right);
    }


    FV3DPcmPtr SynthesizeSwimSurfaceStroke(const int32 Variant)
    {
        constexpr double DurationSec = 0.62;
        const int32 NumFrames = static_cast<int32>(SampleRate * DurationSec);
        TArray<float> Left, Right;
        Left.SetNumZeroed(NumFrames);
        Right.SetNumZeroed(NumFrames);
        uint32 RngL = 0x3571A29Bu ^ (static_cast<uint32>(Variant) * 0x9E3779B9u);
        uint32 RngR = 0x8F12D43Cu ^ (static_cast<uint32>(Variant) * 0x85EBCA6Bu);
        auto NextRand = [](uint32& S) -> float { S ^= S << 13; S ^= S >> 17; S ^= S << 5; return (static_cast<float>(S & 0xFFFFu) / 32767.5f) - 1.0f; };
        const double PitchVar = 0.92 + 0.05 * static_cast<double>(Variant & 3);
        const double BasePlungeHz = 115.0 * PitchVar;
        const double BubbleHz = 210.0 * PitchVar;
        double PhasePlunge = 0.0;
        double PhaseBubble = 0.0;
        float Lp1L = 0.0f, Lp2L = 0.0f, Lp1R = 0.0f, Lp2R = 0.0f;
        float SubL = 0.0f, SubR = 0.0f;
        for (int32 i = 0; i < NumFrames; ++i)
        {
            const double T = static_cast<double>(i) / static_cast<double>(SampleRate);
            // Warm cavity plunge ("텀벙"): downward pitch glide + soft low-passed water body
            const double PlungeEnv = FMath::Exp(-T * 11.5) * FMath::Min(1.0, T / 0.012);
            const double PlungeFreq = BasePlungeHz * (1.55 - 0.85 * FMath::Min(1.0, T / 0.14));
            PhasePlunge += (2.0 * PI * PlungeFreq) / SampleRate;
            const float PlungeBody = static_cast<float>(FMath::Sin(PhasePlunge) * PlungeEnv * 0.42);

            // Secondary water scoop / splash body (strictly low-passed below ~750 Hz, zero harsh hiss)
            const double ScoopEnv = FMath::Exp(-FMath::Square((T - 0.14) / 0.13)) * FMath::Min(1.0, T / 0.025);
            const float WL = NextRand(RngL);
            const float WR = NextRand(RngR);
            Lp1L += 0.075f * (WL - Lp1L);
            Lp2L += 0.065f * (Lp1L - Lp2L);
            Lp1R += 0.075f * (WR - Lp1R);
            Lp2R += 0.065f * (Lp1R - Lp2R);
            SubL += 0.022f * (WL - SubL);
            SubR += 0.022f * (WR - SubR);

            // Soft rising bubble pop
            const double BubEnv = (T > 0.08) ? FMath::Exp(-(T - 0.08) * 14.0) * FMath::Min(1.0, (T - 0.08) / 0.015) : 0.0;
            PhaseBubble += (2.0 * PI * (BubbleHz + 90.0 * FMath::Min(1.0, FMath::Max(0.0, T - 0.08) * 3.0))) / SampleRate;
            const float Bubble = static_cast<float>(FMath::Sin(PhaseBubble) * BubEnv * 0.11);

            const float FadeOut = (T > DurationSec - 0.09) ? static_cast<float>((DurationSec - T) / 0.09) : 1.0f;
            Left[i]  = (PlungeBody + (Lp2L * 0.95f + SubL * 0.85f) * static_cast<float>(ScoopEnv) + Bubble) * FadeOut;
            Right[i] = (PlungeBody + (Lp2R * 0.95f + SubR * 0.85f) * static_cast<float>(ScoopEnv) + Bubble * 0.9f) * FadeOut;
        }
        return BuildOneShotPcmFromStereoFloat(Left, Right);
    }

    FV3DPcmPtr SynthesizeSwimUnderwaterStroke(const int32 Variant)
    {
        constexpr double DurationSec = 0.68;
        const int32 NumFrames = static_cast<int32>(SampleRate * DurationSec);
        TArray<float> Left, Right;
        Left.SetNumZeroed(NumFrames);
        Right.SetNumZeroed(NumFrames);
        uint32 RngL = 0x5291C841u ^ (static_cast<uint32>(Variant) * 0x9E3779B9u);
        uint32 RngR = 0xA93471E2u ^ (static_cast<uint32>(Variant) * 0x85EBCA6Bu);
        auto NextRand = [](uint32& S) -> float { S ^= S << 13; S ^= S >> 17; S ^= S << 5; return (static_cast<float>(S & 0xFFFFu) / 32767.5f) - 1.0f; };
        const double PitchVar = 0.92 + 0.05 * static_cast<double>(Variant & 3);
        double Phase = 0.0;
        float Lp1L = 0.0f, Lp2L = 0.0f, Lp1R = 0.0f, Lp2R = 0.0f;
        for (int32 i = 0; i < NumFrames; ++i)
        {
            const double T = static_cast<double>(i) / static_cast<double>(SampleRate);
            const double Env = FMath::Sin(PI * FMath::Clamp(T / DurationSec, 0.0, 1.0)) * FMath::Exp(-T * 3.2);
            const double Freq = 72.0 * PitchVar * (1.25 - 0.35 * (T / DurationSec));
            Phase += (2.0 * PI * Freq) / SampleRate;
            const float Thump = static_cast<float>(FMath::Sin(Phase) * Env * 0.40);
            Lp1L += 0.025f * (NextRand(RngL) - Lp1L);
            Lp2L += 0.022f * (Lp1L - Lp2L);
            Lp1R += 0.025f * (NextRand(RngR) - Lp1R);
            Lp2R += 0.022f * (Lp1R - Lp2R);
            Left[i]  = Thump + Lp2L * static_cast<float>(Env) * 1.15f;
            Right[i] = Thump + Lp2R * static_cast<float>(Env) * 1.15f;
        }
        return BuildOneShotPcmFromStereoFloat(Left, Right);
    }
} // namespace V3DWaterAudioSynth

FV3DPcmPtr UWorldEnvironmentSubsystem::GetSynthesizedWaterWadePcm(const int32 Variant)
{
    static const FV3DPcmPtr Variants[4] = {
        V3DWaterAudioSynth::SynthesizeWaterWadeBurst(0),
        V3DWaterAudioSynth::SynthesizeWaterWadeBurst(1),
        V3DWaterAudioSynth::SynthesizeWaterWadeBurst(2),
        V3DWaterAudioSynth::SynthesizeWaterWadeBurst(3)
    };
    return Variants[Variant & 3];
}

FV3DPcmPtr UWorldEnvironmentSubsystem::GetSynthesizedSwimSurfacePcm(const int32 Variant)
{
    static const FV3DPcmPtr Variants[4] = {
        V3DWaterAudioSynth::SynthesizeSwimSurfaceStroke(0),
        V3DWaterAudioSynth::SynthesizeSwimSurfaceStroke(1),
        V3DWaterAudioSynth::SynthesizeSwimSurfaceStroke(2),
        V3DWaterAudioSynth::SynthesizeSwimSurfaceStroke(3)
    };
    return Variants[Variant & 3];
}

FV3DPcmPtr UWorldEnvironmentSubsystem::GetSynthesizedSwimUnderwaterPcm(const int32 Variant)
{
    static const FV3DPcmPtr Variants[4] = {
        V3DWaterAudioSynth::SynthesizeSwimUnderwaterStroke(0),
        V3DWaterAudioSynth::SynthesizeSwimUnderwaterStroke(1),
        V3DWaterAudioSynth::SynthesizeSwimUnderwaterStroke(2),
        V3DWaterAudioSynth::SynthesizeSwimUnderwaterStroke(3)
    };
    return Variants[Variant & 3];
}

void UWorldEnvironmentSubsystem::PlayWaterWadeStep(
    const FVector& Location,
    const float SpeedAlpha,
    const float DepthAlpha,
    UObject* Emitter)
{
    check(IsInGameThread());
    UWorld* World = GetWorld();
    if (!IsValid(World) || World->bIsTearingDown || World->IsPaused() || World->GetNetMode() == NM_DedicatedServer) return;

    const float WaterCatVol = UGameSettings::ResolveEffectiveVolume(this, EAudioVolumeCategory::Water);
    const float BaseVol = FMath::Lerp(0.42f, 0.82f, FMath::Clamp(SpeedAlpha * 0.65f + DepthAlpha * 0.35f, 0.0f, 1.0f));
    const float FinalVol = BaseVol * WaterCatVol;
    if (FinalVol <= 0.01f) return;

    USoundBase* Sound = ResolveArraySound(Config.Audio.WaterWadeSounds, LastWaterWadeVariant, false);
    if (!IsValid(Sound))
    {
        int32 Variant = FMath::RandHelper(4);
        if (Variant == LastWaterWadeVariant) Variant = (Variant + 1) & 3;
        LastWaterWadeVariant = Variant;
        const FV3DPcmPtr WadePcm = GetSynthesizedWaterWadePcm(Variant);
        if (!WadePcm.IsValid()) return;
        Sound = V3DSoundPlayback::CreatePcm(this, WadePcm, false);
    }
    if (!IsValid(Sound)) return;

    const float Pitch = FMath::FRandRange(0.90f, 1.12f) * FMath::Lerp(1.06f, 0.90f, FMath::Clamp(DepthAlpha, 0.0f, 1.0f));
    if (UAudioComponent* Audio = UGameplayStatics::SpawnSoundAtLocation(
        this, Sound, Location, FRotator::ZeroRotator, FinalVol, Pitch, 0.0f, SpatialAttenuation, nullptr, true))
    {
        Effects.Add(Audio);
        ApplySpatialAudio(Audio);
        if (Cast<USoundWaveProcedural>(Sound))
        {
            V3DSoundPlayback::StopOneShot(this, Audio, Sound->Duration, Pitch);
        }
    }
    (void)Emitter;
}

void UWorldEnvironmentSubsystem::PlaySwimStroke(
    const FVector& Location,
    const bool bSurfaceFreestyle,
    const float SpeedAlpha,
    UObject* Emitter)
{
    check(IsInGameThread());
    UWorld* World = GetWorld();
    if (!IsValid(World) || World->bIsTearingDown || World->IsPaused() || World->GetNetMode() == NM_DedicatedServer) return;

    const float WaterCatVol = UGameSettings::ResolveEffectiveVolume(this, EAudioVolumeCategory::Water);
    const float ClampedSpeed = FMath::Clamp(SpeedAlpha, 0.0f, 1.0f);
    const float BaseVol = bSurfaceFreestyle
        ? FMath::Lerp(0.40f, 0.80f, ClampedSpeed)
        : FMath::Lerp(0.36f, 0.72f, ClampedSpeed);
    const float FinalVol = BaseVol * WaterCatVol;
    if (FinalVol <= 0.01f) return;

    const TArray<FString>& AuthoredPool = bSurfaceFreestyle
        ? Config.Audio.SwimSurfaceSounds
        : Config.Audio.SwimUnderwaterSounds;
    USoundBase* Sound = ResolveArraySound(AuthoredPool, LastSwimStrokeVariant, false);
    if (!IsValid(Sound))
    {
        int32 Variant = FMath::RandHelper(4);
        if (Variant == LastSwimStrokeVariant) Variant = (Variant + 1) & 3;
        LastSwimStrokeVariant = Variant;
        const FV3DPcmPtr StrokePcm = bSurfaceFreestyle
            ? GetSynthesizedSwimSurfacePcm(Variant)
            : GetSynthesizedSwimUnderwaterPcm(Variant);
        if (!StrokePcm.IsValid()) return;
        Sound = V3DSoundPlayback::CreatePcm(this, StrokePcm, false);
    }
    if (!IsValid(Sound)) return;

    const float Pitch = bSurfaceFreestyle
        ? FMath::FRandRange(0.92f, 1.12f) * FMath::Lerp(0.92f, 1.08f, ClampedSpeed)
        : FMath::FRandRange(0.88f, 1.06f) * FMath::Lerp(0.94f, 1.05f, ClampedSpeed);
    if (UAudioComponent* Audio = UGameplayStatics::SpawnSoundAtLocation(
        this, Sound, Location, FRotator::ZeroRotator, FinalVol, Pitch, 0.0f, SpatialAttenuation, nullptr, true))
    {
        Effects.Add(Audio);
        ApplySpatialAudio(Audio);
        if (!bSurfaceFreestyle)
        {
            Audio->SetLowPassFilterEnabled(true);
            Audio->SetLowPassFilterFrequency(520.0f);
        }
        if (Cast<USoundWaveProcedural>(Sound))
        {
            V3DSoundPlayback::StopOneShot(this, Audio, Sound->Duration, Pitch);
        }
    }
    (void)Emitter;
}


void UWorldEnvironmentSubsystem::ProbeRoom(const FVector& Eye, AActor* Pawn)
{
    UWorld* World = GetWorld();
    if (!IsValid(World) || Eye.ContainsNaN() || InFlightRoomProbeRays > 0) return;

    // Reset ring buffer on teleport so stale samples from another location do not bias enclosure state.
    constexpr double TeleportResetDistSq = 800.0 * 800.0;
    const bool bTeleported = !bHasRoomProbeOrigin || FVector::DistSquared(Eye, LastRoomProbeOrigin) > TeleportResetDistSq;
    if (bTeleported)
    {
        for (FRoomProbeSample& Sample : RoomProbeSamples) Sample = {};
        NextRoomProbeRayIndex = 0;
        bHasEnclosureSmooth = false;
        bHasRoomProbeOrigin = true;
    }
    LastRoomProbeOrigin = Eye;

    const TArray<V3DAcousticsMath::FFibonacciRay>& Rays = V3DAcousticsMath::GetHemisphereRays();
    const int32 TotalRays = FMath::Min(Rays.Num(), RoomProbeRayCount);
    if (TotalRays <= 0) return;

    // Full 32-ray burst on cold-start/teleport for instant room detection; 16 rays per tick steady-state (0.4s full 360 sweep).
    int32 ValidCount = 0;
    for (int32 I = 0; I < TotalRays; ++I)
    {
        if (RoomProbeSamples[I].bValid) ++ValidCount;
    }
    const int32 BatchSize = (ValidCount < TotalRays) ? TotalRays : FMath::Min(16, TotalRays);
    const float TraceDistCm = FMath::Clamp(Config.Audio.ProbeDistanceCm, 600.0f, 3000.0f);
    const float IndoorMaxCm = FMath::Min(TraceDistCm, V3DAcousticsMath::IndoorMaxDistCm);
    const uint64 Token = Generation;

    FCollisionQueryParams Params(SCENE_QUERY_STAT(V3DAcoustics), false, Pawn);
    Params.bReturnPhysicalMaterial = true;

    InFlightRoomProbeRays = BatchSize;
    TWeakObjectPtr<UWorldEnvironmentSubsystem> WeakSelf(this);
    constexpr float CeilingTraceDistCm = 102400.0f; // 1024 m overhead structural occlusion probe
    for (int32 Offset = 0; Offset < BatchSize; ++Offset)
    {
        const int32 RayIdx = (NextRoomProbeRayIndex + Offset) % TotalRays;
        const bool bIsCeilingRay = Rays[RayIdx].bIsCeiling;
        const float RayTraceDistCm = bIsCeilingRay ? CeilingTraceDistCm : TraceDistCm;
        const FVector End = Eye + Rays[RayIdx].Direction * RayTraceDistCm;

        FTraceDelegate Delegate;
        Delegate.BindWeakLambda(this, [WeakSelf, RayIdx, bIsCeilingRay, RayTraceDistCm, IndoorMaxCm, Token](const FTraceHandle&, FTraceDatum& Data)
        {
            UWorldEnvironmentSubsystem* Self = WeakSelf.Get();
            if (!IsValid(Self) || Token != Self->Generation) return;

            FRoomProbeSample Sample;
            Sample.bValid = true;
            Sample.HitDistM = RayTraceDistCm * 0.01f;
            Sample.EnclosureWeight = 0.0f;
            Sample.bStructuralHit = false;

            // Multi-trace allows skipping leaves/foliage/fences/small props to inspect true structure behind them.
            float BestHitDistCm = TNumericLimits<float>::Max();
            const FHitResult* BestHit = nullptr;
            for (const FHitResult& Hit : Data.OutHits)
            {
                if (Hit.Distance < BestHitDistCm && V3DAcousticsMath::IsStructuralEnclosureHit(Hit))
                {
                    BestHitDistCm = Hit.Distance;
                    BestHit = &Hit;
                    Sample.bStructuralHit = true;
                }
            }
            if (BestHit)
            {
                Sample.MaterialAbsorption = V3DAcousticsMath::EstimateSurfaceAbsorption(*BestHit);
            }
            if (Sample.bStructuralHit)
            {
                Sample.HitDistM = BestHitDistCm * 0.01f;
                if (bIsCeilingRay)
                {
                    // Ceiling hit within 1024 m uses smooth distance decay without overpowering wall proximity.
                    const float NormDist = FMath::Clamp(BestHitDistCm / CeilingTraceDistCm, 0.0f, 1.0f);
                    Sample.EnclosureWeight = FMath::Lerp(1.0f, 0.35f, FMath::Sqrt(NormDist));
                }
                else
                {
                    // Wall occlusion weight scales directly with proximity between player and wall.
                    const float WallDistNorm = FMath::Clamp(BestHitDistCm / FMath::Max(IndoorMaxCm, 100.0f), 0.0f, 1.0f);
                    const float ProximityWeight = FMath::Pow(1.0f - WallDistNorm, 1.25f);
                    Sample.EnclosureWeight = FMath::Clamp(
                        FMath::Max(V3DAcousticsMath::ComputeDistanceWeight(BestHitDistCm, IndoorMaxCm), ProximityWeight),
                        0.0f, 1.0f);
                }
            }

            Self->RoomProbeSamples[RayIdx] = Sample;
            Self->InFlightRoomProbeRays = FMath::Max(0, Self->InFlightRoomProbeRays - 1);
            if (Self->InFlightRoomProbeRays == 0)
            {
                Self->EvaluateRoomEnclosure();
            }
        });

        World->AsyncLineTraceByChannel(
            EAsyncTraceType::Multi,
            Eye,
            End,
            ECC_Visibility,
            Params,
            FCollisionResponseParams::DefaultResponseParam,
            &Delegate);
    }
    NextRoomProbeRayIndex = (NextRoomProbeRayIndex + BatchSize) % TotalRays;
}

void UWorldEnvironmentSubsystem::EvaluateRoomEnclosure()
{
    const TArray<V3DAcousticsMath::FFibonacciRay>& Rays = V3DAcousticsMath::GetHemisphereRays();
    const int32 TotalRays = FMath::Min(Rays.Num(), RoomProbeRayCount);
    if (TotalRays <= 0) return;

    int32 ValidCeiling = 0;
    int32 ValidWall = 0;
    int32 CeilingHitCount = 0;
    int32 WallHitCount = 0;
    float CeilingWeightSum = 0.0f;
    float WallWeightSum = 0.0f;
    double CeilingDistSumM = 0.0;
    double WallDistSumM = 0.0;
    double MeanHitDistSumM = 0.0;
    double AbsorptionSum = 0.0;
    int32 StructuralHitCount = 0;
    float OctantMaxWeight[8] = {};

    FVector OpenDirSum = FVector::ZeroVector;
    double OpenWeightDenom = 0.0;
    for (int32 I = 0; I < TotalRays; ++I)
    {
        const FRoomProbeSample& Sample = RoomProbeSamples[I];
        if (!Sample.bValid) continue;
        const float OpenWeight = 1.0f - FMath::Clamp(Sample.EnclosureWeight, 0.0f, 1.0f);
        const float DirBias = Rays[I].bIsCeiling ? 0.55f : 1.0f;
        OpenDirSum += Rays[I].Direction * static_cast<double>(OpenWeight * DirBias);
        OpenWeightDenom += static_cast<double>(DirBias);
        if (Rays[I].bIsCeiling)
        {
            ++ValidCeiling;
            CeilingWeightSum += Sample.EnclosureWeight;
            if (Sample.bStructuralHit)
            {
                CeilingDistSumM += static_cast<double>(Sample.HitDistM);
                ++CeilingHitCount;
            }
        }
        else
        {
            ++ValidWall;
            WallWeightSum += Sample.EnclosureWeight;
            if (Rays[I].Octant < 8)
            {
                OctantMaxWeight[Rays[I].Octant] = FMath::Max(OctantMaxWeight[Rays[I].Octant], Sample.EnclosureWeight);
            }
            if (Sample.bStructuralHit)
            {
                WallDistSumM += static_cast<double>(Sample.HitDistM);
                ++WallHitCount;
            }
        }
        if (Sample.bStructuralHit)
        {
            MeanHitDistSumM += static_cast<double>(FMath::Min(Sample.HitDistM, 35.0f));
            AbsorptionSum += static_cast<double>(Sample.MaterialAbsorption);
            ++StructuralHitCount;
        }
    }

    const int32 ValidTotal = ValidCeiling + ValidWall;
    if (ValidTotal < 12 || ValidCeiling == 0 || ValidWall == 0)
    {
        return;
    }

    // Azimuthal 8-octant enclosure prevents a single exterior wall from falsely triggering Indoor state.
    int32 EnclosedOctants = 0;
    for (int32 Oct = 0; Oct < 8; ++Oct)
    {
        if (OctantMaxWeight[Oct] >= 0.30f) ++EnclosedOctants;
    }
    const float OctantCoverage = static_cast<float>(EnclosedOctants) / 8.0f;
    const float MeanCeilingDistM = (CeilingHitCount > 0)
        ? static_cast<float>(CeilingDistSumM / static_cast<double>(CeilingHitCount))
        : 1000.0f;
    const float CeilingHeightFactor = (CeilingHitCount > 0)
        ? (1.0f - FMath::SmoothStep(24.0f, 65.0f, MeanCeilingDistM))
        : 0.0f;

    const float RawCeilingRatio = FMath::Clamp((CeilingWeightSum / static_cast<float>(ValidCeiling)) * CeilingHeightFactor, 0.0f, 1.0f);
    const float RawWallRatio = FMath::Clamp((WallWeightSum / static_cast<float>(ValidWall)) * 0.55f + OctantCoverage * 0.45f, 0.0f, 1.0f);
    const float MaxWallRefM = FMath::Clamp(Config.Audio.ProbeDistanceCm * 0.01f, 6.0f, 30.0f);
    const float MeanWallDistM = (WallHitCount > 0) ? static_cast<float>(WallDistSumM / static_cast<double>(WallHitCount)) : MaxWallRefM;
    const float WallProximityFactor = FMath::Clamp(1.0f - (MeanWallDistM / MaxWallRefM), 0.0f, 1.0f);
    const float WallShare = FMath::Lerp(0.48f, 0.72f, WallProximityFactor);
    const float CeilingShare = 1.0f - WallShare;
    const float RawEnclosureRatio = FMath::Clamp(
        RawWallRatio * WallShare + RawCeilingRatio * CeilingShare, 0.0f, 1.0f);

    const float RawOpenStrength = (OpenWeightDenom > 1e-3)
        ? FMath::Clamp(static_cast<float>(OpenDirSum.Size() / OpenWeightDenom), 0.0f, 1.0f)
        : 0.0f;
    const FVector RawOpenDir = OpenDirSum.IsNearlyZero(1e-3) ? FVector::UpVector : OpenDirSum.GetSafeNormal();
    if (!bHasEnclosureSmooth)
    {
        SmoothedCeilingRatio = RawCeilingRatio;
        SmoothedWallRatio = RawWallRatio;
        SmoothedEnclosureRatio = RawEnclosureRatio;
        SmoothedOpenPortalDir = RawOpenDir;
        SmoothedOpenPortalStrength = RawOpenStrength;
        bHasEnclosureSmooth = true;
    }
    else
    {
        constexpr float SmoothAlpha = 0.42f;
        SmoothedCeilingRatio = FMath::Lerp(SmoothedCeilingRatio, RawCeilingRatio, SmoothAlpha);
        SmoothedWallRatio = FMath::Lerp(SmoothedWallRatio, RawWallRatio, SmoothAlpha);
        SmoothedEnclosureRatio = FMath::Lerp(SmoothedEnclosureRatio, RawEnclosureRatio, SmoothAlpha);
        SmoothedOpenPortalStrength = FMath::Lerp(SmoothedOpenPortalStrength, RawOpenStrength, SmoothAlpha);
        if (RawOpenStrength > 0.05f)
        {
            SmoothedOpenPortalDir = FMath::Lerp(SmoothedOpenPortalDir, RawOpenDir, SmoothAlpha).GetSafeNormal();
            if (SmoothedOpenPortalDir.IsNearlyZero()) SmoothedOpenPortalDir = FVector::UpVector;
        }
    }

    // Strict geometric indoor classification with hysteresis:
    // Requires overhead roof/ceiling (<= 45m) AND >= 5/8 surrounding wall octants.
    const bool bHasRealRoof = (CeilingHitCount >= 4 && MeanCeilingDistM <= 45.0f);
    if (!bListenerIndoors)
    {
        if (bHasRealRoof && SmoothedCeilingRatio >= 0.58f && OctantCoverage >= 0.625f && SmoothedWallRatio >= 0.46f)
        {
            bListenerIndoors = true;
        }
    }
    else
    {
        if (!bHasRealRoof || SmoothedCeilingRatio <= 0.38f || OctantCoverage < 0.50f || SmoothedWallRatio <= 0.32f)
        {
            bListenerIndoors = false;
        }
    }

    if (bListenerIndoors)
    {
        EnclosureState = EV3DEnclosureState::Indoor;
    }
    else if (SmoothedCeilingRatio >= 0.52f && OctantCoverage < 0.50f)
    {
        EnclosureState = EV3DEnclosureState::Sheltered;
    }
    else if (SmoothedCeilingRatio < 0.42f && OctantCoverage >= 0.625f)
    {
        EnclosureState = EV3DEnclosureState::Courtyard;
    }
    else
    {
        EnclosureState = EV3DEnclosureState::Outdoor;
    }

    if (!Config.Audio.bGlobalAcoustics || RoomReverbPresets.Num() < 5)
    {
        CurrentReverbSendLevel = 0.0f;
        return;
    }

    // Geometry- and material-driven room reverb preset selection (switching distinct UReverbEffect*
    // instances forces UE5 AudioMixer to update reverb DSP parameters immediately).
    const double MeanRadiusM = StructuralHitCount > 0
        ? FMath::Clamp(MeanHitDistSumM / static_cast<double>(StructuralHitCount), 1.0, 30.0)
        : 12.0;
    const double MaterialAbs = StructuralHitCount > 0
        ? FMath::Clamp(AbsorptionSum / static_cast<double>(StructuralHitCount), 0.05, 0.80)
        : static_cast<double>(Config.Audio.Absorption);
    const double EffectiveAbs = FMath::Clamp(0.5 * MaterialAbs + 0.5 * static_cast<double>(Config.Audio.Absorption), 0.04, 0.85);
    const float ReverbDrive = (EnclosureState == EV3DEnclosureState::Indoor)
        ? FMath::Clamp(FMath::Lerp(0.55f, 1.0f, SmoothedEnclosureRatio), 0.55f, 1.0f)
        : ((EnclosureState == EV3DEnclosureState::Courtyard || EnclosureState == EV3DEnclosureState::Sheltered)
            ? FMath::Clamp(FMath::SmoothStep(0.25f, 0.85f, SmoothedEnclosureRatio) * 0.65f, 0.0f, 0.65f)
            : 0.0f);

    int32 PresetIdx = INDEX_NONE;
    if (ReverbDrive > 0.04f)
    {
        if (EnclosureState == EV3DEnclosureState::Courtyard)
        {
            PresetIdx = 4; // Walled courtyard/alley slapback
        }
        else if (MeanRadiusM < 3.8 && MeanCeilingDistM < 4.5f)
        {
            PresetIdx = 0; // Small tight room
        }
        else if (MeanRadiusM < 7.5 && MeanCeilingDistM < 8.5f)
        {
            PresetIdx = 1; // Medium room
        }
        else if (MeanRadiusM < 13.5 && MeanCeilingDistM < 14.0f)
        {
            PresetIdx = 2; // Large hall
        }
        else
        {
            PresetIdx = 3; // Cathedral / tall atrium / cavern
        }
    }

    // Hard reflective surfaces (low absorption) boost perceived wet level; soft surfaces dampen it slightly.
    const float MaterialWetScale = static_cast<float>(FMath::Clamp(1.18 - EffectiveAbs * 0.75, 0.68, 1.15));
    float Wet = (PresetIdx != INDEX_NONE)
        ? FMath::Clamp(FMath::Lerp(0.28f, 0.92f, ReverbDrive) * MaterialWetScale, 0.0f, 0.95f)
        : 0.0f;
    CurrentReverbSendLevel = Wet;

    if (ReverbOverridePreset >= 0 && ReverbOverridePreset < RoomReverbPresets.Num())
    {
        PresetIdx = ReverbOverridePreset;
        Wet = FMath::Clamp(ReverbOverrideWet, 0.0f, 1.0f);
        CurrentReverbSendLevel = Wet;
    }
    if (PresetIdx == LastReverbBucket && FMath::IsNearlyEqual(Wet, LastWet, 0.03f)) return;
    LastReverbBucket = PresetIdx;
    LastWet = Wet;
    if (PresetIdx == INDEX_NONE || Wet <= 0.0f)
    {
        UGameplayStatics::DeactivateReverbEffect(this, TEXT("V3DGeometry"));
        return;
    }
    RoomReverb = RoomReverbPresets[PresetIdx];
    UGameplayStatics::ActivateReverbEffect(this, RoomReverb, TEXT("V3DGeometry"), 2.0f, Wet, 0.25f);
}


void UWorldEnvironmentSubsystem::ApplyUnderwaterMuffle(UAudioComponent* Audio) const
{
    if (!IsValid(Audio) || IsUnderwaterExemptComponent(Audio)) return;
    constexpr float UnderwaterWorldLowPassHz = 420.0f;
    if (bWasListenerInWater)
    {
        Audio->SetLowPassFilterEnabled(true);
        Audio->SetLowPassFilterFrequency(UnderwaterWorldLowPassHz);
    }
    else
    {
        bool bIsExteriorChannel = false;
        for (const auto& Pair : AmbientChannels)
        {
            if (Pair.Value.bExterior && Pair.Value.Component == Audio)
            {
                bIsExteriorChannel = true;
                break;
            }
        }
        if (!bIsExteriorChannel)
        {
            Audio->SetLowPassFilterEnabled(false);
        }
    }
}

void UWorldEnvironmentSubsystem::RefreshWorldUnderwaterMuffle(UWorld* World) const
{
    if (!IsValid(World)) return;
    for (TObjectIterator<UAudioComponent> It; It; ++It)
    {
        UAudioComponent* Comp = *It;
        if (!IsValid(Comp) || Comp->GetWorld() != World) continue;
        if (IsUnderwaterExemptComponent(Comp)) continue;
        ApplyUnderwaterMuffle(Comp);
    }
}

void UWorldEnvironmentSubsystem::ApplyOutdoorDirectionalSpatialAudio(
    UAudioComponent* Audio, const FVector& ListenerPos, const bool bIsExteriorAmbient) const
{
    if (!IsValid(Audio)) return;
    if (!bIsExteriorAmbient || !Config.Audio.bGlobalAcoustics || bWasListenerInWater)
    {
        Audio->bAllowSpatialization = false;
        Audio->bOverrideAttenuation = false;
        return;
    }

    const float Enclosure = FMath::Clamp(SmoothedEnclosureRatio, 0.0f, 1.0f);
    const float DirectionalBias = FMath::SmoothStep(0.14f, 0.65f, Enclosure)
        * FMath::SmoothStep(0.08f, 0.42f, SmoothedOpenPortalStrength);

    if (DirectionalBias > 0.04f)
    {
        // Position the virtual exterior portal in the unoccluded opening direction so outdoor sound
        // naturally pans from open doorways, windows, or courtyards.
        const FVector PortalDir = SmoothedOpenPortalDir.IsNearlyZero() ? FVector::UpVector : SmoothedOpenPortalDir.GetSafeNormal();
        const float PortalDist = FMath::Lerp(220.0f, 520.0f, DirectionalBias);
        Audio->SetWorldLocation(ListenerPos + PortalDir * PortalDist);
        Audio->bAllowSpatialization = true;
        Audio->bOverrideAttenuation = true;
        FSoundAttenuationSettings PortalAtten;
        PortalAtten.bAttenuate = false;
        PortalAtten.bSpatialize = true;
        PortalAtten.SpatializationAlgorithm = ESoundSpatializationAlgorithm::SPATIALIZATION_Default;
        PortalAtten.bApplyNormalizationToStereoSounds = true;
        PortalAtten.StereoSpread = FMath::Lerp(420.0f, 140.0f, DirectionalBias);
        PortalAtten.bEnableReverbSend = true;
        PortalAtten.ReverbSendMethod = EReverbSendMethod::Manual;
        PortalAtten.ManualReverbSendLevel = FMath::Lerp(0.15f, 0.65f, Enclosure);
        Audio->AdjustAttenuation(PortalAtten);
    }
    else
    {
        Audio->bAllowSpatialization = false;
        Audio->bOverrideAttenuation = false;
    }

    // Apply progressive low-pass muffling proportional to enclosure ratio when not underwater.
    if (Enclosure > 0.18f)
    {
        const float MuffleAlpha = FMath::SmoothStep(0.18f, 0.90f, Enclosure);
        const float CutoffHz = FMath::Lerp(16000.0f, 1100.0f, MuffleAlpha);
        Audio->SetLowPassFilterEnabled(true);
        Audio->SetLowPassFilterFrequency(CutoffHz);
    }
    else
    {
        Audio->SetLowPassFilterEnabled(false);
    }
}

void UWorldEnvironmentSubsystem::ApplySpatialAudio(UAudioComponent* Audio) const
{
    if (!IsValid(Audio)) return;
    if (IsValid(SpatialAttenuation))
    {
        Audio->bAllowSpatialization = true;
        Audio->bOverrideAttenuation = true;
        Audio->AttenuationSettings = SpatialAttenuation;
        FSoundAttenuationSettings DynAtten = SpatialAttenuation->Attenuation;
        if (Config.Audio.bGlobalAcoustics)
        {
            const float Send = FMath::Clamp(CurrentReverbSendLevel, 0.0f, 0.95f);
            DynAtten.bEnableReverbSend = (Send > 0.02f);
            DynAtten.ReverbSendMethod = EReverbSendMethod::Linear;
            DynAtten.ReverbWetLevelMin = FMath::Clamp(Send * 0.62f, 0.0f, 0.80f);
            DynAtten.ReverbWetLevelMax = FMath::Clamp(Send * 1.05f, 0.0f, 0.98f);
        }
        Audio->AdjustAttenuation(DynAtten);
    }
    ApplyUnderwaterMuffle(Audio);
}
void UWorldEnvironmentSubsystem::PlayDefaultFootstep(const FVector& Location, UObject* Emitter)
{
    UWorld* World = GetWorld();
    if (!IsValid(World) || World->IsPaused() || World->GetNetMode() == NM_DedicatedServer) return;
    const bool bLoop = ResolveLoop(Config.Audio.DefaultFootstep, TEXT("Footstep"), Config.Audio.DefaultFootstepLoop);
    if (V3DSoundPlayback::RefreshFootstep(FootstepLoops, this, Emitter,
        bLoop ? TEXT("Default") : FString(), Location)) return;
    Effects.RemoveAll([](const auto& C) { return !IsValid(C) || !C->IsPlaying(); });
    if (Effects.Num() >= 16) return;
    float Volume = .7f, Pitch = 1.f;
    if (Config.Audio.DefaultFootstep.StartsWith(TEXT("event://")))
    {
        if (auto* Events = World->GetSubsystem<USoundEventSubsystem>())
        {
            if (const auto* Event = Events->GetSettings(FName(Config.Audio.DefaultFootstep.Mid(8))))
            { Volume = Event->Volume; Pitch = FMath::FRandRange(Event->PitchMin, Event->PitchMax); }
        }
    }
    PlayFootstepSound(ResolveSound(Config.Audio.DefaultFootstep, TEXT("Footstep"), bLoop), Location, Volume, bLoop, Emitter, nullptr, Pitch);
}

void UWorldEnvironmentSubsystem::PlayFootstepSound(USoundBase* Sound, const FVector& Location, float Volume,
    bool bLoop, UObject* Emitter, UObject* LoopIdentity, float Pitch)
{
    Volume *= UGameSettings::ResolveEffectiveVolume(this, EAudioVolumeCategory::Sfx);
    if (Volume <= 0.001f) return;
    UWorld* World = GetWorld();
    if (!IsValid(World) || World->IsPaused() || World->GetNetMode() == NM_DedicatedServer || !IsValid(Sound)
        || Location.ContainsNaN() || !FMath::IsFinite(Volume) || Volume <= 0.f || !FMath::IsFinite(Pitch) || Pitch <= 0) return;
    const FString Key = bLoop ? (LoopIdentity ? LoopIdentity->GetPathName() : TEXT("Default")) : FString();
    if (V3DSoundPlayback::RefreshFootstep(FootstepLoops, this, Emitter, Key, Location)) return;
    Effects.RemoveAll([](const auto& C) { return !IsValid(C) || !C->IsPlaying(); });
#if PLATFORM_ANDROID || PLATFORM_IOS
    constexpr int32 MaxVoices = 8;
#else
    constexpr int32 MaxVoices = 16;
#endif
    if (Effects.Num() >= MaxVoices) return;
    // ResolveSound already returns a private cue/PCM. Cooked bindings need a private loop wrapper.
    USoundBase* VoiceSound = Sound->GetOuter() == this ? Sound : V3DSoundPlayback::CreateAsset(this, Sound, bLoop);
    if (!VoiceSound) return;
    auto* Audio = UGameplayStatics::SpawnSoundAtLocation(this, VoiceSound, Location,
        FRotator::ZeroRotator, Volume, Pitch, 0, SpatialAttenuation);
    if (!IsValid(Audio)) return;
    Effects.Add(Audio); ApplySpatialAudio(Audio);
    if (bLoop) V3DSoundPlayback::TrackFootstep(FootstepLoops, this, Emitter, Key, Audio, Location);
    else if (Cast<USoundWaveProcedural>(VoiceSound)) V3DSoundPlayback::StopOneShot(this, Audio, VoiceSound->Duration, Pitch);

    // Layer subtle wet splash over outdoor footsteps during rain using authored WetFootstepSounds.
    if (!bLoop && bWasRaining && !bListenerIndoors && !bWasListenerInWater && !Config.Audio.WetFootstepSounds.IsEmpty()
        && Effects.Num() < MaxVoices)
    {
        if (USoundBase* WetSound = ResolveArraySound(Config.Audio.WetFootstepSounds, LastWetFootstepVariant, false); IsValid(WetSound))
        {
            const float WetPitch = FMath::FRandRange(0.92f, 1.10f);
            if (UAudioComponent* WetAudio = UGameplayStatics::SpawnSoundAtLocation(
                this, WetSound, Location, FRotator::ZeroRotator, Volume * 0.42f, WetPitch, 0.0f, SpatialAttenuation))
            {
                Effects.Add(WetAudio);
                ApplySpatialAudio(WetAudio);
                if (Cast<USoundWaveProcedural>(WetSound))
                {
                    V3DSoundPlayback::StopOneShot(this, WetAudio, WetSound->Duration, WetPitch);
                }
            }
        }
    }
}
