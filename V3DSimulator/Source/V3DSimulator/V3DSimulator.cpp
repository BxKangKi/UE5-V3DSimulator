// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file V3DSimulator.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "V3DSimulator.h"
#include "V3DRuntimeServices.h"
#include "Model/DynamicActor.h"
#include "Model/StaticActor.h"
#include "Setting/GameSettings.h"
#include "System/GameManagerSubSystem.h"
#include "System/RuntimeSoundSubsystem.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/V3DSimulatorGameInstance.h"
#include "System/V3DSoundPlayback.h"
#include "Weather/WeatherSubsystem.h"
#include "World/WorldData.h"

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
                    UGameplayStatics::PlaySoundAtLocation(StrongWorld, Wave, Position);
                }
            });
            return true;
        };

        FV3DRuntimeServices::PlaySound2D = [](UWorld* World, const FString& SoundRef, float Volume, float Pitch) -> bool
        {
            if (!IsValid(World) || SoundRef.IsEmpty()) return false;
            if (!SoundRef.StartsWith(TEXT("v3d://sound/"), ESearchCase::IgnoreCase)) return false;
            URuntimeSoundSubsystem* SoundSub = URuntimeSoundSubsystem::Get(World);
            if (!IsValid(SoundSub)) return false;
            TWeakObjectPtr<UWorld> WeakWorld(World);
            SoundSub->LoadPcmAsync(SoundRef, [WeakWorld, Volume, Pitch](FV3DPcmPtr Pcm, const FString&)
            {
                UWorld* StrongWorld = WeakWorld.Get();
                if (!IsValid(StrongWorld) || !Pcm.IsValid() || !Pcm->IsValid()) return;
                if (USoundWaveProcedural* Wave = V3DSoundPlayback::CreatePcm(StrongWorld, MoveTemp(Pcm), false); IsValid(Wave))
                {
                    UGameplayStatics::PlaySound2D(StrongWorld, Wave, Volume, Pitch);
                }
            });
            return true;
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
