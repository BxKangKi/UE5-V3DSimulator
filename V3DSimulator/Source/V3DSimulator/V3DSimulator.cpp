// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file V3DSimulator.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "V3DSimulator.h"
#include "World/V3DEffectSubsystem.h"
#include "System/WorldSurfaceSubsystem.h"
#include "Engine/SkeletalMesh.h"
#include "Animation/MorphTarget.h"
#include "V3DRuntimeServices.h"
#include "Character/EntityAnimInstance.h"
#include "Components/SkeletalMeshComponent.h"
#include "Model/DynamicActor.h"
#include "Model/StaticActor.h"
#include "Model/WorldSceneStreamingSubsystem.h"
#include "Simulator/ModelDatabaseSubsystem.h"
#include "Simulator/ModelDefinitionTypes.h"
#include "Setting/GameSettings.h"
#include "System/GameManagerSubSystem.h"
#include "System/RuntimeSoundSubsystem.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/V3DSimulatorGameInstance.h"
#include "System/V3DSoundPlayback.h"
#include "Weather/WeatherSubsystem.h"
#include "World/WorldData.h"
#include "World/PlayerData.h"
#include "World/WorldEnvManager.h"
#include "World/WorldEnvironmentSubsystem.h"
#include "Components/AudioComponent.h"
#include "Character/CharacterController.h"
#include "Vehicle/VehiclePawn.h"
#include "Weapon/WeaponActor.h"

#include "MoviePlayer.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Text/STextBlock.h"
#include "Styling/CoreStyle.h"
#include "System/SimulatorFileServices.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Engine/GameInstance.h"
#include "EngineUtils.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "Sound/SoundWaveProcedural.h"
#include "Framework/Application/SlateApplication.h"
#include "UObject/UObjectGlobals.h"
#include "CoreGlobals.h"

namespace
{
    /**
     * Commandlets and dedicated servers do not create a game viewport. Avoid touching MoviePlayer
     * in those processes, and respect platforms/build modes where the engine disables it.
     * PIE shares the editor's Slate/rendering loop; it uses the normal UMG load screen instead
     * of taking over that loop with the standalone MoviePlayer.
     */
    bool CanUseV3DSimulatorLoadingScreen()
    {
#if WITH_EDITOR
        if (GIsEditor) return false;
#endif
        return !IsRunningCommandlet() &&
            !IsRunningDedicatedServer() &&
            IsMoviePlayerEnabled();
    }

    FString NormalizeLookupToken(const FString& In)
    {
        FString Out = In.TrimStartAndEnd();
        Out.RemoveFromEnd(TEXT(".glb"), ESearchCase::IgnoreCase);
        Out.RemoveFromEnd(TEXT(".gltf"), ESearchCase::IgnoreCase);
        Out.RemoveFromEnd(TEXT(".v3dx"), ESearchCase::IgnoreCase);
        Out.RemoveFromEnd(TEXT(".v3d"), ESearchCase::IgnoreCase);
        return Out.ToLower();
    }

    void RegisterV3DRuntimeServiceHooks()
    {
        FV3DRuntimeServices::TextureLimit = [](const UObject* Context) { return UGameSettings::ResolveMaxTextureResolution(Context); };
        FV3DRuntimeServices::TerrainPath = [](const UObject* Context)
        {
            const auto* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(Context);
            return Registry ? Registry->TerrainMaterial.ToSoftObjectPath().ToString() : FString();
        };
        FV3DRuntimeServices::ImpostorPath = [](const UObject* Context)
        {
            const auto* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(Context);
            return Registry ? Registry->ImpostorMaterial.ToSoftObjectPath().ToString() : FString();
        };

        FV3DRuntimeServices::FindModelActor = [](UWorld* World, const FString& GlbName, const FString& MeshName) -> AActor*
        {
            if (!IsValid(World)) return nullptr;
            const FString GlbNorm = NormalizeLookupToken(GlbName);
            const FString MeshNorm = MeshName.TrimStartAndEnd();
            const FName GlbTag = GlbName.IsEmpty() ? NAME_None : FName(*GlbName);
            const FName MeshTag = MeshName.IsEmpty() ? NAME_None : FName(*MeshName);

            auto MatchesActor = [&](AActor* Actor) -> bool
            {
                if (!IsValid(Actor) || Actor->IsActorBeingDestroyed()) return false;
                const FString ActorName = Actor->GetName();
                const bool bGlbOk = GlbNorm.IsEmpty()
                    || ActorName.Contains(GlbNorm, ESearchCase::IgnoreCase)
                    || (!GlbTag.IsNone() && Actor->ActorHasTag(GlbTag));
                const bool bMeshOk = MeshNorm.IsEmpty()
                    || ActorName.Contains(MeshNorm, ESearchCase::IgnoreCase)
                    || (!MeshTag.IsNone() && Actor->ActorHasTag(MeshTag));
                return bGlbOk && bMeshOk;
            };

            for (TActorIterator<AStaticActor> It(World); It; ++It)
            {
                if (MatchesActor(*It)) return *It;
            }
            for (TActorIterator<ADynamicActor> It(World); It; ++It)
            {
                if (MatchesActor(*It)) return *It;
            }
            return nullptr;
        };

        auto ResolveEntityAnimInstance = [](AActor* Actor, const bool bEnsureAttached) -> UEntityAnimInstance*
        {
            if (!IsValid(Actor)) return nullptr;
            USkeletalMeshComponent* SkelComp = Actor->FindComponentByClass<USkeletalMeshComponent>();
            if (!IsValid(SkelComp)) return nullptr;
            if (UEntityAnimInstance* Existing = Cast<UEntityAnimInstance>(SkelComp->GetAnimInstance()))
            {
                return Existing;
            }
            if (bEnsureAttached && SkelComp->GetSkeletalMeshAsset() != nullptr)
            {
                SkelComp->SetAnimationMode(EAnimationMode::AnimationBlueprint);
                SkelComp->SetAnimInstanceClass(UEntityAnimInstance::StaticClass());
                return Cast<UEntityAnimInstance>(SkelComp->GetAnimInstance());
            }
            return nullptr;
        };

        FV3DRuntimeServices::PlayActorAnimation = [ResolveEntityAnimInstance](
            AActor* Actor, const FString& AnimName, bool bLoop, float PlayRate, float BlendTime, float Weight, int32 Layer) -> bool
        {
            UEntityAnimInstance* AnimInst = ResolveEntityAnimInstance(Actor, true);
            return IsValid(AnimInst) && AnimInst->PlayEntityAnimation(AnimName, bLoop, PlayRate, BlendTime, Weight, Layer);
        };

        FV3DRuntimeServices::BlendActorAnimation = [ResolveEntityAnimInstance](
            AActor* Actor, const FString& AnimName, float Weight, float BlendTime, bool bLoop, float PlayRate, int32 Layer) -> bool
        {
            UEntityAnimInstance* AnimInst = ResolveEntityAnimInstance(Actor, true);
            return IsValid(AnimInst) && AnimInst->BlendEntityAnimation(AnimName, Weight, BlendTime, bLoop, PlayRate, Layer);
        };

        FV3DRuntimeServices::StopActorAnimation = [ResolveEntityAnimInstance](
            AActor* Actor, float BlendOutTime, int32 Layer) -> bool
        {
            UEntityAnimInstance* AnimInst = ResolveEntityAnimInstance(Actor, false);
            return IsValid(AnimInst) && AnimInst->StopEntityAnimation(BlendOutTime, Layer);
        };

        FV3DRuntimeServices::SetActorAnimationRate = [ResolveEntityAnimInstance](
            AActor* Actor, float PlayRate, int32 Layer) -> bool
        {
            UEntityAnimInstance* AnimInst = ResolveEntityAnimInstance(Actor, false);
            return IsValid(AnimInst) && AnimInst->SetEntityAnimationRate(PlayRate, Layer);
        };

        FV3DRuntimeServices::SetActorAnimationWeight = [ResolveEntityAnimInstance](
            AActor* Actor, float Weight, float BlendTime, int32 Layer) -> bool
        {
            UEntityAnimInstance* AnimInst = ResolveEntityAnimInstance(Actor, false);
            return IsValid(AnimInst) && AnimInst->SetEntityAnimationWeight(Weight, BlendTime, Layer);
        };

        FV3DRuntimeServices::AddActorAnimationNotify = [ResolveEntityAnimInstance](
            AActor* Actor, const FString& AnimName, float TriggerTime, const FString& NotifyType,
            const FString& Payload, bool bNormalized, float Volume, float Pitch) -> bool
        {
            UEntityAnimInstance* AnimInst = ResolveEntityAnimInstance(Actor, true);
            return IsValid(AnimInst) && AnimInst->AddCustomAnimNotify(
                AnimName, TriggerTime, NotifyType, Payload, bNormalized, Volume, Pitch);
        };

        FV3DRuntimeServices::ClearActorAnimationNotifies = [ResolveEntityAnimInstance](
            AActor* Actor, const FString& AnimName) -> bool
        {
            UEntityAnimInstance* AnimInst = ResolveEntityAnimInstance(Actor, false);
            return IsValid(AnimInst) && AnimInst->ClearCustomAnimNotifies(AnimName);
        };

        FV3DRuntimeServices::GetActorAnimationNotifyCount = [ResolveEntityAnimInstance](
            AActor* Actor, const FString& AnimName) -> int32
        {
            UEntityAnimInstance* AnimInst = ResolveEntityAnimInstance(Actor, false);
            return IsValid(AnimInst) ? AnimInst->GetCustomAnimNotifyCount(AnimName) : 0;
        };

        FV3DRuntimeServices::SetActorBlendShape = [](
            AActor* Actor, const FString& MorphName, float Weight, float DurationSec) -> bool
        {
            if (!IsValid(Actor) || MorphName.IsEmpty()) return false;
            if (ACharacterController* CharCtrl = Cast<ACharacterController>(Actor))
            {
                return CharCtrl->SetBlendShapeWeight(FName(*MorphName), Weight, DurationSec);
            }
            if (USkeletalMeshComponent* Skel = Actor->FindComponentByClass<USkeletalMeshComponent>(); IsValid(Skel))
            {
                Skel->SetMorphTarget(FName(*MorphName), FMath::Clamp(Weight, 0.0f, 1.0f), true);
                return true;
            }
            return false;
        };

        FV3DRuntimeServices::GetActorBlendShape = [](
            AActor* Actor, const FString& MorphName) -> float
        {
            if (!IsValid(Actor) || MorphName.IsEmpty()) return 0.0f;
            if (const ACharacterController* CharCtrl = Cast<ACharacterController>(Actor))
            {
                return CharCtrl->GetBlendShapeWeight(FName(*MorphName));
            }
            if (const USkeletalMeshComponent* Skel = Actor->FindComponentByClass<USkeletalMeshComponent>(); IsValid(Skel))
            {
                return Skel->GetMorphTarget(FName(*MorphName));
            }
            return 0.0f;
        };

        FV3DRuntimeServices::ListActorBlendShapes = [](AActor* Actor) -> TArray<FString>
        {
            TArray<FString> Names;
            if (!IsValid(Actor)) return Names;
            if (const ACharacterController* CharCtrl = Cast<ACharacterController>(Actor))
            {
                return CharCtrl->GetAvailableBlendShapeNames();
            }
            if (const USkeletalMeshComponent* Skel = Actor->FindComponentByClass<USkeletalMeshComponent>(); IsValid(Skel))
            {
                if (const USkeletalMesh* Asset = Skel->GetSkeletalMeshAsset(); IsValid(Asset))
                {
                    for (const TObjectPtr<UMorphTarget>& MT : Asset->GetMorphTargets())
                    {
                        if (IsValid(MT)) Names.Add(MT->GetName());
                    }
                }
            }
            return Names;
        };

        FV3DRuntimeServices::ClearActorBlendShapes = [](AActor* Actor, float DurationSec) -> bool
        {
            if (!IsValid(Actor)) return false;
            if (ACharacterController* CharCtrl = Cast<ACharacterController>(Actor))
            {
                return CharCtrl->ClearBlendShapes(DurationSec);
            }
            if (USkeletalMeshComponent* Skel = Actor->FindComponentByClass<USkeletalMeshComponent>(); IsValid(Skel))
            {
                Skel->ClearMorphTargets();
                return true;
            }
            return false;
        };

        FV3DRuntimeServices::TriggerActorBlendShapeEvent = [](
            AActor* Actor, const FString& EventName, float DurationSec) -> bool
        {
            if (!IsValid(Actor) || EventName.IsEmpty()) return false;
            if (ACharacterController* CharCtrl = Cast<ACharacterController>(Actor))
            {
                return CharCtrl->TriggerBlendShapeEvent(EventName, DurationSec);
            }
            return false;
        };

        FV3DRuntimeServices::PlaySoundAsset = [](UWorld* World, const FString& SoundRef, const FVector& Position) -> bool
        {
            if (!IsValid(World) || SoundRef.IsEmpty()) return false;
            if (!SoundRef.StartsWith(TEXT("v3d://sound/"), ESearchCase::IgnoreCase)) return false;
            URuntimeSoundSubsystem* SoundSub = URuntimeSoundSubsystem::Get(World);
            if (!IsValid(SoundSub)) return false;
            TWeakObjectPtr<UWorld> WeakWorld(World);
            SoundSub->LoadPcmAsync(SoundRef, [WeakWorld, Position](FV3DPcmPtr Pcm, const FString&)
            {
                UWorld* StrongWorld = WeakWorld.Get();
                if (!IsValid(StrongWorld) || !Pcm.IsValid() || !Pcm->IsValid()) return;
                if (USoundWaveProcedural* Wave = V3DSoundPlayback::CreatePcm(StrongWorld, MoveTemp(Pcm), false); IsValid(Wave))
                {
                    const float EffectiveVol = UGameSettings::ResolveEffectiveVolume(StrongWorld, EAudioVolumeCategory::Script);
                    if (EffectiveVol > KINDA_SMALL_NUMBER)
                    {
                        UGameplayStatics::PlaySoundAtLocation(StrongWorld, Wave, Position, EffectiveVol);
                    }
                }
            });
            return true;
        };

        FV3DRuntimeServices::PlaySound2D = [](UWorld* World, const FString& SoundRef, float Volume, float Pitch) -> bool
        {
            if (!IsValid(World) || World->IsPaused() || SoundRef.IsEmpty()) return false;
            if (!SoundRef.StartsWith(TEXT("v3d://sound/"), ESearchCase::IgnoreCase)) return false;
            URuntimeSoundSubsystem* SoundSub = URuntimeSoundSubsystem::Get(World);
            if (!IsValid(SoundSub)) return false;
            TWeakObjectPtr<UWorld> WeakWorld(World);
            SoundSub->LoadPcmAsync(SoundRef, [WeakWorld, Volume, Pitch](FV3DPcmPtr Pcm, const FString&)
            {
                UWorld* StrongWorld = WeakWorld.Get();
                if (!IsValid(StrongWorld) || StrongWorld->IsPaused() || !Pcm.IsValid() || !Pcm->IsValid()) return;
                if (USoundWaveProcedural* Wave = V3DSoundPlayback::CreatePcm(StrongWorld, MoveTemp(Pcm), false); IsValid(Wave))
                {
                    const float EffectiveVol = Volume * UGameSettings::ResolveEffectiveVolume(StrongWorld, EAudioVolumeCategory::Script);
                    if (EffectiveVol > KINDA_SMALL_NUMBER)
                    {
                        if (UAudioComponent* Comp = UGameplayStatics::CreateSound2D(StrongWorld, Wave, EffectiveVol, Pitch, 0.0f, nullptr, false, true))
                        {
                            Comp->bIsUISound = false;
                            Comp->Play();
                            V3DSoundPlayback::StopOneShot(StrongWorld, Comp, Wave->Duration, Pitch);
                        }
                    }
                }
            });
            return true;
        };

        static TWeakObjectPtr<AWorldEnvManager> CachedSunEnvManager;
        auto ResolveSunEnvManager = [](UWorld* World) -> AWorldEnvManager*
        {
            if (!IsValid(World)) return nullptr;
            if (AWorldEnvManager* Cached = CachedSunEnvManager.Get(); IsValid(Cached) && Cached->GetWorld() == World)
            {
                return Cached;
            }
            for (TActorIterator<AWorldEnvManager> It(World); It; ++It)
            {
                if (IsValid(*It))
                {
                    CachedSunEnvManager = *It;
                    return *It;
                }
            }
            return nullptr;
        };

        FV3DRuntimeServices::GetSunElevation = [ResolveSunEnvManager](UWorld* World) -> float
        {
            if (AWorldEnvManager* Env = ResolveSunEnvManager(World))
            {
                return Env->GetSunElevationDegrees();
            }
            return 0.0f;
        };

        FV3DRuntimeServices::GetSunDirection = [ResolveSunEnvManager](UWorld* World) -> FVector
        {
            if (AWorldEnvManager* Env = ResolveSunEnvManager(World))
            {
                return Env->GetSunDirection();
            }
            return FVector(0.0, 0.0, 1.0);
        };

        FV3DRuntimeServices::GetAudioAcoustics = [](UWorld* World) -> FV3DAudioAcousticsSnapshot
        {
            FV3DAudioAcousticsSnapshot Out;
            if (!IsValid(World)) return Out;
            if (const UWorldEnvironmentSubsystem* EnvSub = World->GetSubsystem<UWorldEnvironmentSubsystem>())
            {
                Out.bIndoors = EnvSub->IsListenerIndoors();
                Out.bUnderwater = EnvSub->IsListenerUnderwater();
                switch (EnvSub->GetEnclosureState())
                {
                case EV3DEnclosureState::Indoor: Out.EnclosureState = TEXT("Indoor"); break;
                case EV3DEnclosureState::Sheltered: Out.EnclosureState = TEXT("Sheltered"); break;
                case EV3DEnclosureState::Courtyard: Out.EnclosureState = TEXT("Courtyard"); break;
                default: Out.EnclosureState = TEXT("Outdoor"); break;
                }
                Out.EnclosureRatio = EnvSub->GetEnclosureRatio();
                Out.CeilingRatio = EnvSub->GetCeilingRatio();
                Out.WallRatio = EnvSub->GetWallRatio();
                Out.OutdoorGain = EnvSub->GetOutdoorEnclosureGain();
                Out.ReverbSend = EnvSub->GetReverbSendLevel();
                Out.ReverbPreset = EnvSub->GetActiveReverbPreset();
                Out.PortalStrength = EnvSub->GetOpenPortalStrength();
                Out.PortalDirection = EnvSub->GetOpenPortalDirection();
            }
            return Out;
        };

        FV3DRuntimeServices::SetAmbientChannel = [](UWorld* World, const FString& Channel, const FString& SoundRef,
            float Volume, float FadeSeconds, bool bLoop, bool bExterior, bool bUnderwaterExempt, float Pitch) -> bool
        {
            if (!IsValid(World) || Channel.IsEmpty()) return false;
            if (UWorldEnvironmentSubsystem* EnvSub = World->GetSubsystem<UWorldEnvironmentSubsystem>())
            {
                return EnvSub->SetAmbientChannel(FName(*Channel), SoundRef, Volume, FadeSeconds, bLoop, bExterior, bUnderwaterExempt, Pitch);
            }
            return false;
        };

        FV3DRuntimeServices::StopAmbientChannel = [](UWorld* World, const FString& Channel, float FadeSeconds) -> bool
        {
            if (!IsValid(World)) return false;
            if (UWorldEnvironmentSubsystem* EnvSub = World->GetSubsystem<UWorldEnvironmentSubsystem>())
            {
                if (Channel.IsEmpty() || Channel == TEXT("*"))
                {
                    EnvSub->StopAllAmbientChannels(FadeSeconds);
                }
                else
                {
                    EnvSub->StopAmbientChannel(FName(*Channel), FadeSeconds);
                }
                return true;
            }
            return false;
        };

        FV3DRuntimeServices::SetReverbOverride = [](UWorld* World, int32 PresetIndex, float WetLevel, float FadeSeconds) -> bool
        {
            if (!IsValid(World)) return false;
            if (UWorldEnvironmentSubsystem* EnvSub = World->GetSubsystem<UWorldEnvironmentSubsystem>())
            {
                EnvSub->SetReverbOverride(PresetIndex, WetLevel, FadeSeconds);
                return true;
            }
            return false;
        };

        FV3DRuntimeServices::SetTimeOfDay = [](UWorld* World, float Hour) -> bool
        {
            if (!IsValid(World) || !FMath::IsFinite(Hour)) return false;
            UGameInstance* GI = World->GetGameInstance();
            UGameManagerSubSystem* Manager = IsValid(GI) ? GI->GetSubsystem<UGameManagerSubSystem>() : nullptr;
            UWorldData* Data = IsValid(Manager) ? Manager->GetWorldData() : nullptr;
            if (!IsValid(Data)) return false;
            const double DayLen = Data->OneDayTime > 0.0 ? static_cast<double>(Data->OneDayTime) : 86400.0;
            const double NormalizedHour = FMath::Fmod(FMath::Fmod(static_cast<double>(Hour), 24.0) + 24.0, 24.0);
            return Manager->SetWorldTimeSeconds((NormalizedHour / 24.0) * DayLen);
        };

        FV3DRuntimeServices::GetTimeOfDay = [](UWorld* World) -> double
        {
            if (!IsValid(World)) return 12.0;
            UGameInstance* GI = World->GetGameInstance();
            UGameManagerSubSystem* Manager = IsValid(GI) ? GI->GetSubsystem<UGameManagerSubSystem>() : nullptr;
            UWorldData* Data = IsValid(Manager) ? Manager->GetWorldData() : nullptr;
            if (!IsValid(Data)) return 12.0;
            const double DayLen = Data->OneDayTime > 0.0 ? static_cast<double>(Data->OneDayTime) : 86400.0;
            const double ModTime = FMath::Fmod(FMath::Fmod(static_cast<double>(Data->WorldTime), DayLen) + DayLen, DayLen);
            return (ModTime / DayLen) * 24.0;
        };

        FV3DRuntimeServices::SpawnEffect = [](UWorld* World, const FV3DEffectSpawnRequest& Req) -> int32
        {
            UV3DEffectSubsystem* Effects = UV3DEffectSubsystem::Get(World);
            return IsValid(Effects) ? Effects->SpawnEffect(Req) : 0;
        };
        FV3DRuntimeServices::UpdateEffect = [](UWorld* World, int32 EffectId, const FV3DEffectSpawnRequest& Req, bool bUpdateLocation, bool bUpdateRotation) -> bool
        {
            UV3DEffectSubsystem* Effects = UV3DEffectSubsystem::Get(World);
            return IsValid(Effects) && Effects->UpdateEffect(EffectId, Req, bUpdateLocation, bUpdateRotation);
        };
        FV3DRuntimeServices::StopEffect = [](UWorld* World, int32 EffectId, bool bImmediate) -> bool
        {
            UV3DEffectSubsystem* Effects = UV3DEffectSubsystem::Get(World);
            return IsValid(Effects) && Effects->StopEffect(EffectId, bImmediate);
        };
        FV3DRuntimeServices::IsEffectActive = [](UWorld* World, int32 EffectId) -> bool
        {
            UV3DEffectSubsystem* Effects = UV3DEffectSubsystem::Get(World);
            return IsValid(Effects) && Effects->IsEffectActive(EffectId);
        };
        FV3DRuntimeServices::StopAllEffects = [](UWorld* World)
        {
            if (UV3DEffectSubsystem* Effects = UV3DEffectSubsystem::Get(World))
            {
                Effects->StopAllEffects();
            }
        };
        FV3DRuntimeServices::ResolveHitPhysicalMaterial = [](UWorld* World, const FHitResult& Hit, FString& OutPhysMatName, TArray<FString>& OutTags)
        {
            if (UWorldSurfaceSubsystem* SurfaceSub = IsValid(World) ? World->GetSubsystem<UWorldSurfaceSubsystem>() : nullptr)
            {
                SurfaceSub->ResolveHitPhysicalMaterial(Hit, OutPhysMatName, OutTags);
            }
        };
        FV3DRuntimeServices::SetWeather = [](UWorld* World, const FString& WeatherType, float Intensity) -> bool
        {
            if (!IsValid(World)) return false;
            UGameInstance* GI = World->GetGameInstance();
            UWeatherSubsystem* Weather = IsValid(GI) ? GI->GetSubsystem<UWeatherSubsystem>() : nullptr;
            if (!IsValid(Weather)) return false;
            const bool bEnable = !WeatherType.Equals(TEXT("clear"), ESearchCase::IgnoreCase)
                && !WeatherType.Equals(TEXT("none"), ESearchCase::IgnoreCase);
            return Weather->ApplyWeather(WeatherType, FMath::Clamp(Intensity, 0.0f, 1.0f), bEnable, -1.0f, true);
        };

        FV3DRuntimeServices::GetPlayerCharacters = [](UWorld* World) -> TArray<FV3DPlayerCharacterInfo>
        {
            TArray<FV3DPlayerCharacterInfo> Out;
            UWorldSceneStreamingSubsystem* StreamSub = IsValid(World) ? UWorldSceneStreamingSubsystem::Get(World) : nullptr;
            if (!IsValid(StreamSub)) return Out;
            const TArray<FWorldPlayerCharacterInfo> Source = StreamSub->GetPlayableCharacters();
            Out.Reserve(Source.Num());
            for (const FWorldPlayerCharacterInfo& Entry : Source)
            {
                FV3DPlayerCharacterInfo Info;
                Info.Id = Entry.Id;
                Info.Name = Entry.Name;
                Info.DisplayName = Entry.DisplayName;
                Info.bIsCurrent = Entry.bIsCurrent;
                Out.Add(MoveTemp(Info));
            }
            return Out;
        };

        FV3DRuntimeServices::GetCurrentPlayerCharacter = [](UWorld* World) -> FString
        {
            UWorldSceneStreamingSubsystem* StreamSub = IsValid(World) ? UWorldSceneStreamingSubsystem::Get(World) : nullptr;
            return IsValid(StreamSub) ? StreamSub->GetCurrentPlayerCharacterId() : FString();
        };

        FV3DRuntimeServices::SwitchPlayerCharacter = [](UWorld* World, const FString& Selector) -> bool
        {
            UWorldSceneStreamingSubsystem* StreamSub = IsValid(World) ? UWorldSceneStreamingSubsystem::Get(World) : nullptr;
            return IsValid(StreamSub) && StreamSub->SwitchToPlayerCharacter(Selector, true);
        };

        FV3DRuntimeServices::SwitchNextPlayerCharacter = [](UWorld* World) -> bool
        {
            UWorldSceneStreamingSubsystem* StreamSub = IsValid(World) ? UWorldSceneStreamingSubsystem::Get(World) : nullptr;
            return IsValid(StreamSub) && StreamSub->CycleNextPlayerCharacter(true);
        };

        FV3DRuntimeServices::IsPlayerSwitchingAllowed = [](UWorld* World) -> bool
        {
            UWorldSceneStreamingSubsystem* StreamSub = IsValid(World) ? UWorldSceneStreamingSubsystem::Get(World) : nullptr;
            return IsValid(StreamSub) && StreamSub->IsPlayerSwitchingAllowed();
        };

        FV3DRuntimeServices::GetPlayerStrength = [](UWorld* World) -> float
        {
            if (!IsValid(World)) return 1.0f;
            if (APlayerController* PC = World->GetFirstPlayerController())
            {
                if (ACharacterController* Char = Cast<ACharacterController>(PC->GetPawn()); IsValid(Char))
                {
                    return Char->GetCharacterStrength();
                }
            }
            if (UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(World))
            {
                float WorldStr = 1.0f;
                float PlayerStr = 1.0f;
                if (const UWorldData* WD = Manager->GetActiveWorldData()) WorldStr = WD->Gameplay.PlayerStrength;
                if (const UPlayerData* PD = Manager->GetPlayerData())
                {
                    if (const FWorldPlayerRecord* Rec = PD->FindPlayer(Manager->GetActivePlayerId())) PlayerStr = Rec->Strength;
                }
                return FMath::Clamp(WorldStr * PlayerStr, 0.0f, 100.0f);
            }
            return 1.0f;
        };

        FV3DRuntimeServices::SetPlayerStrength = [](UWorld* World, float Strength) -> bool
        {
            if (!IsValid(World) || !FMath::IsFinite(Strength) || Strength < 0.0f) return false;
            const float Clamped = FMath::Clamp(Strength, 0.0f, 100.0f);
            if (UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(World))
            {
                if (UPlayerData* PD = Manager->GetPlayerData())
                {
                    FWorldPlayerRecord& Rec = PD->FindOrAddPlayer(Manager->GetActivePlayerId());
                    Rec.Strength = Clamped;
                }
                if (UWorldData* WD = Manager->GetActiveWorldData())
                {
                    WD->Gameplay.PlayerStrength = 1.0f;
                }
            }
            if (APlayerController* PC = World->GetFirstPlayerController())
            {
                if (ACharacterController* Char = Cast<ACharacterController>(PC->GetPawn()); IsValid(Char))
                {
                    Char->ForceRefreshPhysicsInteraction();
                }
            }
            return true;
        };

        FV3DRuntimeServices::GetExposedDataObjects = [](UWorld* World) -> TMap<FString, UObject*>
        {
            TMap<FString, UObject*> Out;
            if (!IsValid(World)) return Out;
            if (UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(World))
            {
                if (UWorldData* WD = Manager->GetActiveWorldData(); IsValid(WD)) Out.Add(TEXT("world"), WD);
                if (UPlayerData* PD = Manager->GetPlayerData(); IsValid(PD)) Out.Add(TEXT("player"), PD);
                if (UGameSettings* GS = Manager->GetGameSettings(); IsValid(GS)) Out.Add(TEXT("settings"), GS);
                if (AWeaponActor* Wpn = Manager->GetEquippedWeaponActor(); IsValid(Wpn)) Out.Add(TEXT("weapon"), Wpn);
            }
            if (UV3DSimulatorAssetRegistry* Reg = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(World); IsValid(Reg))
            {
                Out.Add(TEXT("registry"), Reg);
            }
            if (UGameInstance* GI = World->GetGameInstance(); IsValid(GI))
            {
                if (UWeatherSubsystem* WeatherSub = GI->GetSubsystem<UWeatherSubsystem>(); IsValid(WeatherSub))
                {
                    Out.Add(TEXT("weather"), WeatherSub);
                }
            }
            if (APlayerController* PC = World->GetFirstPlayerController())
            {
                if (APawn* Pawn = PC->GetPawn(); IsValid(Pawn))
                {
                    if (ACharacterController* Char = Cast<ACharacterController>(Pawn))
                    {
                        Out.Add(TEXT("character"), Char);
                    }
                    else if (AVehiclePawn* Veh = Cast<AVehiclePawn>(Pawn))
                    {
                        Out.Add(TEXT("vehicle"), Veh);
                    }
                }
            }
            for (TActorIterator<AWorldEnvManager> It(World); It; ++It)
            {
                if (IsValid(*It))
                {
                    Out.Add(TEXT("env"), *It);
                    break;
                }
            }
            return Out;
        };

        FV3DRuntimeServices::NotifyDataObjectModified = [](UWorld* World, const FString& ObjectName, UObject* Object, const FString& /*PropertyPath*/)
        {
            if (!IsValid(World) || !IsValid(Object)) return;
            if (ObjectName.Equals(TEXT("world"), ESearchCase::IgnoreCase)
                || ObjectName.Equals(TEXT("player"), ESearchCase::IgnoreCase)
                || ObjectName.Equals(TEXT("character"), ESearchCase::IgnoreCase))
            {
                if (APlayerController* PC = World->GetFirstPlayerController())
                {
                    if (ACharacterController* Char = Cast<ACharacterController>(PC->GetPawn()); IsValid(Char))
                    {
                        Char->ForceRefreshPhysicsInteraction();
                    }
                }
            }
            else if (ObjectName.Equals(TEXT("settings"), ESearchCase::IgnoreCase))
            {
                if (UGameSettings* GS = Cast<UGameSettings>(Object))
                {
                    GS->ApplyDisplayModeSettings(false);
                }
            }
        };

        FV3DRuntimeServices::GetMountedModules = [](UWorld* World) -> TArray<FV3DRuntimeModuleSummary>
        {
            TArray<FV3DRuntimeModuleSummary> Out;
            UGameInstance* GI = IsValid(World) ? World->GetGameInstance() : nullptr;
            const UModelDatabaseSubsystem* DB = IsValid(GI) ? GI->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
            if (!IsValid(DB) || !DB->IsReady()) return Out;

            const TArray<FV3DMountedModuleInfo>& Mounted = DB->GetMountedModules();
            Out.Reserve(Mounted.Num());
            for (const FV3DMountedModuleInfo& Mod : Mounted)
            {
                FV3DRuntimeModuleSummary Row;
                Row.UUID = Mod.UUID.ToString(EGuidFormats::DigitsWithHyphensLower);
                Row.Name = Mod.Name;
                Row.DisplayName = Mod.DisplayName;
                Row.bIsWorld = Mod.bIsWorld;
                Row.bIsRequired = Mod.bIsRequired;
                Row.ModelCount = Mod.ModelUUIDs.Num();
                Row.SoundCount = Mod.SoundUUIDs.Num();
                Row.RequiredModules.Reserve(Mod.RequiredModules.Num());
                for (const FGuid& DepId : Mod.RequiredModules)
                {
                    Row.RequiredModules.Add(DepId.ToString(EGuidFormats::DigitsWithHyphensLower));
                }
                Out.Add(MoveTemp(Row));
            }
            return Out;
        };

        FV3DRuntimeServices::GetMountedModuleAssets = [](UWorld* World, const FString& ModuleUuidFilter, const FString& CategoryFilter) -> TArray<FV3DRuntimeAssetSummary>
        {
            TArray<FV3DRuntimeAssetSummary> Out;
            UGameInstance* GI = IsValid(World) ? World->GetGameInstance() : nullptr;
            const UModelDatabaseSubsystem* DB = IsValid(GI) ? GI->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
            if (!IsValid(DB) || !DB->IsReady()) return Out;

            FGuid FilterModGuid;
            const bool bFilterByModule = !ModuleUuidFilter.TrimStartAndEnd().IsEmpty()
                && FGuid::Parse(ModuleUuidFilter.TrimStartAndEnd(), FilterModGuid) && FilterModGuid.IsValid();

            TMap<FGuid, const FV3DMountedModuleInfo*> ModuleById;
            for (const FV3DMountedModuleInfo& Mod : DB->GetMountedModules())
            {
                ModuleById.Add(Mod.UUID, &Mod);
            }

            const FString CatLower = CategoryFilter.TrimStartAndEnd().ToLower();
            const bool bWantModels = CatLower.IsEmpty() || CatLower == TEXT("all") || CatLower == TEXT("model")
                || CatLower == TEXT("vehicle") || CatLower == TEXT("character") || CatLower == TEXT("humanoid");
            const bool bWantSounds = CatLower.IsEmpty() || CatLower == TEXT("all") || CatLower == TEXT("sound");

            if (bWantModels)
            {
                TArray<FModelDefinition> Models;
                DB->GetDefinitions(Models);
                for (const FModelDefinition& Def : Models)
                {
                    const FGuid OwnerId = DB->GetModelOwnerModuleUUID(Def.UUID);
                    if (bFilterByModule && OwnerId != FilterModGuid) continue;

                    const bool bIsVehicle = Def.IsVehicle();
                    const bool bIsHumanoid = Def.IsHumanoid();
                    if (CatLower == TEXT("vehicle") && !bIsVehicle) continue;
                    if ((CatLower == TEXT("character") || CatLower == TEXT("humanoid")) && !bIsHumanoid) continue;

                    const FV3DMountedModuleInfo* const* ModPtr = ModuleById.Find(OwnerId);
                    const FV3DMountedModuleInfo* Mod = ModPtr ? *ModPtr : nullptr;

                    FV3DRuntimeAssetSummary Row;
                    Row.UUID = Def.UUID.ToString(EGuidFormats::DigitsWithHyphensLower);
                    Row.Ref = FGWorldArchive::MakeModelReference(Def.UUID);
                    Row.Name = Def.Name;
                    Row.DisplayName = Def.DisplayName;
                    Row.ModuleUUID = OwnerId.IsValid() ? OwnerId.ToString(EGuidFormats::DigitsWithHyphensLower) : FString();
                    Row.ModuleName = Mod ? Mod->Name : FString();
                    Row.bIsWorldAsset = Mod ? Mod->bIsWorld : false;
                    Row.AssetType = TEXT("Model");
                    Row.ModelType = V3DSimulatorModelTypes::ToString(Def.ModelType);
                    Row.DynamicType = (Def.ModelType == EModelDefinitionType::Dynamic)
                        ? V3DSimulatorModelTypes::ToString(Def.DynamicType) : FString();
                    Row.VehicleType = bIsVehicle ? V3DSimulatorModelTypes::ToString(Def.VehicleType) : FString();
                    Row.bIsPlayer = Def.bIsPlayer;
                    Out.Add(MoveTemp(Row));
                }
            }

            if (bWantSounds)
            {
                TArray<FSoundDefinition> Sounds;
                DB->GetSoundDefinitions(Sounds);
                for (const FSoundDefinition& Def : Sounds)
                {
                    const FGuid OwnerId = DB->GetSoundOwnerModuleUUID(Def.UUID);
                    if (bFilterByModule && OwnerId != FilterModGuid) continue;

                    const FV3DMountedModuleInfo* const* ModPtr = ModuleById.Find(OwnerId);
                    const FV3DMountedModuleInfo* Mod = ModPtr ? *ModPtr : nullptr;

                    FV3DRuntimeAssetSummary Row;
                    Row.UUID = Def.UUID.ToString(EGuidFormats::DigitsWithHyphensLower);
                    Row.Ref = FGWorldArchive::MakeSoundReference(Def.UUID);
                    Row.Name = Def.Name;
                    Row.DisplayName = Def.DisplayName;
                    Row.ModuleUUID = OwnerId.IsValid() ? OwnerId.ToString(EGuidFormats::DigitsWithHyphensLower) : FString();
                    Row.ModuleName = Mod ? Mod->Name : FString();
                    Row.bIsWorldAsset = Mod ? Mod->bIsWorld : false;
                    Row.AssetType = TEXT("Sound");
                    Out.Add(MoveTemp(Row));
                }
            }

            return Out;
        };

        FV3DRuntimeServices::GetProjectJsonString = [](UWorld* World) -> FString
        {
            UGameInstance* GI = IsValid(World) ? World->GetGameInstance() : nullptr;
            const UGameManagerSubSystem* Manager = IsValid(GI) ? GI->GetSubsystem<UGameManagerSubSystem>() : nullptr;
            return IsValid(Manager) ? Manager->GetRuntimeProjectJsonString() : FString();
        };

        FV3DRuntimeServices::ApplyProjectJsonConfig = [](UWorld* World, const TSharedPtr<FJsonObject>& ProjectJson, FString& OutError) -> bool
        {
            UGameInstance* GI = IsValid(World) ? World->GetGameInstance() : nullptr;
            UGameManagerSubSystem* Manager = IsValid(GI) ? GI->GetSubsystem<UGameManagerSubSystem>() : nullptr;
            if (!IsValid(Manager))
            {
                OutError = TEXT("GameManagerSubSystem is unavailable.");
                return false;
            }
            return Manager->ApplyRuntimeProjectConfig(ProjectJson, OutError);
        };

        FV3DRuntimeServices::GetMountedModuleJson = [](UWorld* World, const FString& TargetUuid) -> FString
        {
            UGameInstance* GI = IsValid(World) ? World->GetGameInstance() : nullptr;
            const UModelDatabaseSubsystem* DB = IsValid(GI) ? GI->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
            FGuid Parsed;
            if (!IsValid(DB) || !DB->IsReady() || !FGuid::Parse(TargetUuid.TrimStartAndEnd(), Parsed) || !Parsed.IsValid())
            {
                return FString();
            }

            FV3DMountedModuleInfo ModInfo;
            if (DB->FindMountedModule(Parsed, ModInfo) && ModInfo.ArchiveReader.IsValid())
            {
                FString ConfigText, Err;
                if (ModInfo.ArchiveReader->ReadWorldConfig(ConfigText, Err)) return ConfigText;
            }

            FString AssetJson;
            if (DB->GetDefinitionJson(Parsed, AssetJson)) return AssetJson;
            if (DB->GetSoundDefinitionJson(Parsed, AssetJson)) return AssetJson;
            return FString();
        };

        FV3DRuntimeServices::SpawnAssetActor = [](UWorld* World, const FString& AssetRef, const FTransform& Transform) -> AActor*
        {
            if (!IsValid(World) || !World->IsGameWorld() || AssetRef.TrimStartAndEnd().IsEmpty())
            {
                return nullptr;
            }
            UGameInstance* GI = World->GetGameInstance();
            UModelDatabaseSubsystem* DB = IsValid(GI) ? GI->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
            FGuid UUID;
            FModelDefinition Def;
            FString RuntimeRef;
            if (!IsValid(DB) || !DB->IsReady()
                || !DB->FindUUIDForReference(AssetRef, UUID)
                || !DB->ResolveLoadable(UUID, Def, RuntimeRef))
            {
                return nullptr;
            }

            FActorSpawnParameters Params;
            Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AdjustIfPossibleButAlwaysSpawn;

            if (Def.IsVehicle())
            {
                AVehiclePawn* Vehicle = World->SpawnActor<AVehiclePawn>(AVehiclePawn::StaticClass(), Transform, Params);
                if (!IsValid(Vehicle)) return nullptr;
                if (!Vehicle->LoadVehicleModel(RuntimeRef, Def.Name))
                {
                    Vehicle->Destroy();
                    return nullptr;
                }
                return Vehicle;
            }

            if (Def.IsHumanoid())
            {
                ACharacterController* Npc = World->SpawnActor<ACharacterController>(ACharacterController::StaticClass(), Transform, Params);
                if (!IsValid(Npc)) return nullptr;
                if (UCharacterMovementComponent* MoveComp = Npc->GetCharacterMovement())
                {
                    MoveComp->bRunPhysicsWithNoController = true;
                }
                Npc->Load(RuntimeRef);
                return Npc;
            }

            if (Def.ModelType == EModelDefinitionType::Dynamic)
            {
                ADynamicActor* Dyn = World->SpawnActor<ADynamicActor>(ADynamicActor::StaticClass(), Transform, Params);
                if (!IsValid(Dyn)) return nullptr;
                if (!Dyn->LoadDynamic(RuntimeRef, Def.Name))
                {
                    Dyn->Destroy();
                    return nullptr;
                }
                return Dyn;
            }

            AStaticActor* Stat = World->SpawnActor<AStaticActor>(AStaticActor::StaticClass(), Transform, Params);
            if (!IsValid(Stat)) return nullptr;
            if (!Stat->LoadStatic(RuntimeRef, Def.Name))
            {
                Stat->Destroy();
                return nullptr;
            }
            return Stat;
        };
    }

}

void FV3DSimulatorModule::StartupModule()
{
    FDefaultGameModuleImpl::StartupModule();
    // Interrupted saves are examined by the corresponding reader on first use.
    FV3DRuntimeServices::StartSession();
    RegisterV3DRuntimeServiceHooks();
    FSimulatorFileServices::WriteStartupLog(TEXT("=== V3DSimulator module started ==="));
    PostLoadMapHandle = FCoreUObjectDelegates::PostLoadMapWithWorld.AddRaw(
        this, &FV3DSimulatorModule::HandlePostLoadMap);

    // Arm only for an actual map load. The global OnPrepareLoadingScreen hook
    // also runs for startup movies; continuously re-arming it can obscure the
    // game viewport after loading has completed on packaged launch paths.
    PreLoadMapHandle = FCoreUObjectDelegates::PreLoadMap.AddRaw(
        this, &FV3DSimulatorModule::HandlePreLoadMap);
    // Keep file diagnostics registered in PIE too, even though MoviePlayer is bypassed there.
#if WITH_EDITOR
    FSimulatorFileServices::WriteStartupLog(GIsEditor
        ? TEXT("Editor map travel: MoviePlayer bypassed; UMG loading UI remains active")
        : TEXT("Game map travel: MoviePlayer loading screen available when enabled"));
#elif !UE_BUILD_SHIPPING
    FSimulatorFileServices::WriteStartupLog(TEXT("Game map travel: MoviePlayer loading screen available when enabled"));
#endif
}

bool FV3DSimulatorModule::IsLoadingScreenPlaying()
{
    IGameMoviePlayer* Player = CanUseV3DSimulatorLoadingScreen() ? GetMoviePlayer() : nullptr;
    return Player && Player->IsMovieCurrentlyPlaying();
}

void FV3DSimulatorModule::PrepareLoadingScreen()
{
    if (!CanUseV3DSimulatorLoadingScreen())
    {
        return;
    }

    // StartupModule can be entered before Slate on unusual launch paths. Building an SWidget before
    // FSlateApplication exists is unsafe, so let the registered engine callbacks retry later.
    if (!FSlateApplication::IsInitialized())
    {
        return;
    }

    IGameMoviePlayer* MoviePlayer = GetMoviePlayer();
    if (!MoviePlayer || MoviePlayer->IsMovieCurrentlyPlaying())
    {
        return;
    }

    FLoadingScreenAttributes LoadingScreen;
    LoadingScreen.bAllowEngineTick = false;
    LoadingScreen.bAllowInEarlyStartup = false;
    LoadingScreen.bAutoCompleteWhenLoadingCompletes = true;
    LoadingScreen.bMoviesAreSkippable = false;
    LoadingScreen.bWaitForManualStop = false;
    LoadingScreen.MinimumLoadingScreenDisplayTime = 0.0f;

    // No UMG/material package dependency: this message can render while cooked assets are loading.
    LoadingScreen.WidgetLoadingScreen = SNew(SBorder)
        .BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
        .BorderBackgroundColor(FLinearColor(0.035f, 0.045f, 0.065f, 1.0f))
        .HAlign(HAlign_Center).VAlign(VAlign_Center).Padding(32.0f)
        [
            SNew(STextBlock)
            .Font(FCoreStyle::GetDefaultFontStyle("Regular", 20))
            .ColorAndOpacity(FLinearColor::White)
            .Text(NSLOCTEXT("V3DStartup", "LoadingMap", "V3DSimulator - Loading..."))
        ];
    MoviePlayer->SetupLoadingScreen(LoadingScreen);
    bOwnsLoadingScreen = true;
}

void FV3DSimulatorModule::HandlePreLoadMap(const FString& MapName)
{
    const FScopedSimulatorLoadCheckpoint Checkpoint(TEXT("Map.PreLoad: ") + MapName);
    FSimulatorFileServices::WriteStartupLog(TEXT("Loading map: ") + MapName);
    // MapName is intentionally not dereferenced or resolved here: package lookup can create UObjects,
    // while this callback only needs to arm the already self-contained Slate loading screen.
    UE_LOG(LogTemp, VeryVerbose, TEXT("Preparing blocking loading screen for map: %s"), *MapName);
    PrepareLoadingScreen();
}

void FV3DSimulatorModule::HandlePostLoadMap(UWorld* World)
{
    const FScopedSimulatorLoadCheckpoint Checkpoint(TEXT("Map.PostLoad: ") + GetPathNameSafe(World));
    // Finish only our map-loading screen. Never wait here: the engine must
    // regain the game thread so local-player/UMG initialization can continue.
    if (bOwnsLoadingScreen)
    {
        bOwnsLoadingScreen = false;
        if (IGameMoviePlayer* MoviePlayer = GetMoviePlayer()) MoviePlayer->StopMovie();
    }
    FSimulatorFileServices::WriteStartupLog(FString::Printf(
        TEXT("Map loaded: %s; GameInstance=%s; GameMode=%s"),
        *GetPathNameSafe(World),
        *GetNameSafe(World && World->GetGameInstance() ? World->GetGameInstance()->GetClass() : nullptr),
        *GetNameSafe(World && World->GetAuthGameMode() ? World->GetAuthGameMode()->GetClass() : nullptr)));
}

void FV3DSimulatorModule::ShutdownModule()
{
    FSimulatorFileServices::WriteStartupLog(TEXT("V3DSimulator module shutting down"));
    FCoreUObjectDelegates::PostLoadMapWithWorld.Remove(PostLoadMapHandle);
    PostLoadMapHandle.Reset();
    // Remove all engine callbacks first. This guarantees that no late map-load notification can call
    // into the game module after its shutdown sequence has begun.
    if (PreLoadMapHandle.IsValid())
    {
        FCoreUObjectDelegates::PreLoadMap.Remove(PreLoadMapHandle);
        PreLoadMapHandle.Reset();
    }

    if (bOwnsLoadingScreen)
    {
        bOwnsLoadingScreen = false;
        if (IGameMoviePlayer* MoviePlayer = GetMoviePlayer()) MoviePlayer->StopMovie();
    }

    FV3DRuntimeServices::EndSession();
    UGameSettings::ClearCinematicCrashGuard();

    FDefaultGameModuleImpl::ShutdownModule();
}

IMPLEMENT_PRIMARY_GAME_MODULE(FV3DSimulatorModule, V3DSimulator, "V3DSimulator");
