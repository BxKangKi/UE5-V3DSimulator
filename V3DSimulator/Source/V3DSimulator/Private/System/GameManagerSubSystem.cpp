// Copyright © 2025 BxKangKi. Licensed under the MIT License.
// Copyright © 2025 Epic Games, Inc. All rights reserved.

/**
 * @file GameManagerSubSystem.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "System/GameManagerSubSystem.h"
#include "System/V3DStreamingPolicy.h"
#include "System/GameSystemViewportClient.h"
#include "UnrealClient.h"
#include "RHI.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWindow.h"
#include "HAL/PlatformFileManager.h"
#include "Materials/Material.h"
#include "Dom/JsonValue.h"
#include "Engine/StaticMesh.h"
#include "Components/StaticMeshComponent.h"
#include "System/StreamingMovementGateSubsystem.h"
#include "World/WorldFogConfig.h"
#include "System/WorldSurfaceSubsystem.h"
#include "System/ProjectScripts.h"
#include "Script/V3DScriptSubsystem.h"
#include "System/SimulationScriptSubsystem.h"

#include "GameMode/GameplayGameModeBase.h"
#include "System/V3DSimulatorGameInstance.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/ActorHelper.h"
#include "System/EntityArchive.h"
#include "System/SafeFileIO.h"
#include "System/JsonMetadata.h"
#include "System/ProjectConfig.h"
#include "System/ProjectRepository.h"
#include "System/ProjectWorkspace.h"
#include "System/ProjectTypes.h"
#include "System/SimulatorPaths.h"
#include "Model/DynamicActor.h"
#include "Vehicle/VehiclePawn.h"
#include "Weapon/WeaponActor.h"
#include "Model/MaterialDefaultAsset.h"
#include "World/WorldEnvManager.h"
#include "World/WaterActor.h"
#include "World/WorldEnvironmentSubsystem.h"
#include "World/PlayerData.h"
#include "Misc/CoreDelegates.h"
#include "Math/RotationMatrix.h"
#include "ProceduralMeshComponent.h"
#include "Components/MeshComponent.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "System/MacroLibrary.h"
#include "System/MultiplayerWorldSubSystem.h"
#include "System/MultiplayerWorldStateActor.h"
#include "System/PhysicsHelper.h"
#include "Setting/GameSettings.h"
#include "World/WorldData.h"
#include "Kismet/GameplayStatics.h"
#include "Components/AudioComponent.h"
#include "UObject/UObjectIterator.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/GameStateBase.h"
#include "GameFramework/GameUserSettings.h"
#include "GameFramework/WorldSettings.h"
#include "System/SystemInfoFunctionLibrary.h"
#include "Components/PostProcessComponent.h"
#include "Model/WorldSceneStreamingSubsystem.h"
#include "Model/StaticActor.h"
#include "Model/InstancedEntitySubsystem.h"
#include "Character/CharacterController.h"
#include "Character/CharacterComponent.h"
#include "Character/PlayerCharacterController.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "System/SimulatorFileServices.h"
#include "System/GlbValidation.h"
#include "System/V3DRuntimeSafety.h"
#include "Simulator/ModelDatabaseSubsystem.h"
#include "System/WorldObjectStreamingSubsystem.h"
#include "System/ProjectSourceModelBuilder.h"
#include "System/ItemIconGenerator.h"
#include "World/DroppedItemActor.h"
#include "IImageWrapperModule.h"
#include "Modules/ModuleManager.h"
#include "Async/ParallelFor.h"
#include "Camera/CameraComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "Weather/WeatherSubsystem.h"
#include "Blueprint/UserWidget.h"
#include "UI/LoadingHUDWidget.h"
#include "Components/PrimitiveComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/SceneComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Animation/Skeleton.h"
#include "Engine/SkeletalMesh.h"
#include "Materials/MaterialInterface.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/Character.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/Paths.h"
#include "Misc/Base64.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/GarbageCollection.h"
#include "V3DSimulator.h"
#include "Engine/GameInstance.h"
#include "Engine/AssetManager.h"
#include "Engine/StreamableManager.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

static constexpr int32 ToolbarSlotCount = 7;

namespace
{
    constexpr int32 MaxSavedSceneReadinessAttempts = 40; // 10 seconds at 0.25 s intervals.
    constexpr int32 MaxSavedSceneDataAttempts = 20; // Allow transient model-registration failures to settle for up to five seconds.
    constexpr float SavedSceneLoadRetryDelaySeconds = 0.25f;

    // Global ocean water detection is height-based and infinite in XY; the actor exists only to
    // render a camera-following surface. Keep the spawn transform unscaled, then size the mesh from
    // its real asset bounds after BeginPlay has resolved AssetRegistry.WaterMesh. This avoids the old
    // 100000x transform, which could amplify world-position/material precision artifacts needlessly.
    const FTransform& GetHardcodedOceanTransform()
    {
        static const FTransform Transform(
            FRotator::ZeroRotator,
            FVector(0.0, 0.0, 0.0),
            FVector::OneVector);
        return Transform;
    }

    // Extend the global ocean visual radius past SM_Skybox's equator radius
    // (max(2.6x MaxRenderDistance, 22 km)) so the ocean plane completely seals the lower
    // hemisphere at every MaxRenderDistance (including 1024 m) and camera altitude,
    // preventing DeviceZ == 0 void pixels below the horizon.
    float ResolveOceanRenderRadiusCm(const UObject* WorldContext)
    {
        const double RenderDistCm = FMath::Clamp(
            V3DStreamingPolicy::GetMaxRenderDistanceCm(WorldContext),
            102400.0,
            3276800.0);
        return static_cast<float>(FMath::Max(RenderDistCm * 2.75, 2400000.0));
    }


    /** Resolves the current world JSON play-mode key. Accepted values are exact and versionless. */
    EPlayMode ResolveRuntimePlayModeKey(
        FString RuntimeModeKey,
        EPlayMode ConfiguredDefault,
        bool& bOutRecognized)
    {
        RuntimeModeKey.TrimStartAndEndInline();
        bOutRecognized = true;

        if (RuntimeModeKey.IsEmpty() || RuntimeModeKey == TEXT("Default"))
        {
            return ConfiguredDefault;
        }
        if (RuntimeModeKey == TEXT("Creator"))
        {
            return EPlayMode::Creator;
        }
        if (RuntimeModeKey == TEXT("RealLife"))
        {
            return EPlayMode::RealLife;
        }

        bOutRecognized = false;
        return ConfiguredDefault;
    }

    bool IsFiniteWorldCoordinate(const double Value)
    {
        return FMath::IsFinite(Value)
            && FMath::Abs(Value) <= static_cast<double>(WORLD_MAX_SIZE);
    }

    bool IsFiniteWorldLocation(const FVector& Location)
    {
        return IsFiniteWorldCoordinate(Location.X)
            && IsFiniteWorldCoordinate(Location.Y)
            && IsFiniteWorldCoordinate(Location.Z);
    }

    bool IsFiniteRotation(const FRotator& Rotation)
    {
        return FMath::IsFinite(Rotation.Pitch)
            && FMath::IsFinite(Rotation.Yaw)
            && FMath::IsFinite(Rotation.Roll);
    }

    FString CanonicalRuntimeMapPackage(FString Package)
    {
        Package = FPackageName::ObjectPathToPackageName(Package);
        int32 Slash = INDEX_NONE;
        Package.FindLastChar(TEXT('/'), Slash);
        const FString Folder = Package.Left(Slash + 1);
        FString Leaf = Package.Mid(Slash + 1);
        if (Leaf.StartsWith(TEXT("UEDPIE_")))
        {
            const int32 Separator = Leaf.Find(TEXT("_"), ESearchCase::CaseSensitive, ESearchDir::FromStart, 7);
            if (Separator > 7 && Leaf.Mid(7, Separator - 7).IsNumeric())
            {
                Leaf = Leaf.Mid(Separator + 1);
            }
        }
        return Folder + Leaf;
    }

    bool CurrentWorldMatchesSoftAsset(const UWorld* World, const TSoftObjectPtr<UWorld>& ExpectedWorld)
    {
        if (!IsValid(World) || ExpectedWorld.IsNull())
        {
            return false;
        }
        const FString Actual = CanonicalRuntimeMapPackage(World->GetOutermost()->GetName());
        const FString Expected = CanonicalRuntimeMapPackage(
            ExpectedWorld.ToSoftObjectPath().GetLongPackageName());
        return !Actual.IsEmpty() && !Expected.IsEmpty()
            && Actual.Equals(Expected, ESearchCase::IgnoreCase);
    }

}


UGameManagerSubSystem::UGameManagerSubSystem()
{
    bIsGamePaused = false;
    bIsWorldLoading = false;
    LoadingStatus = 0.0f;
    TotalSumFPS = 0;
    TotalCountFPS = 0;
    StaticActorClass = AStaticActor::StaticClass();
    DynamicActorClass = ADynamicActor::StaticClass();
    VehiclePawnClass = AVehiclePawn::StaticClass();
    WeaponActorClass = AWeaponActor::StaticClass();
    WorldEnvManagerClass = AWorldEnvManager::StaticClass();
}


bool UGameManagerSubSystem::ShouldCreateSubsystem(UObject *Outer) const
{
    // Determines whether the subsystem should be created; returns true by default.
    return true;
}

void UGameManagerSubSystem::Initialize(FSubsystemCollectionBase &Collection)
{
    Super::Initialize(Collection);
    GameSettings = UGameSettings::CreateSettingsData(this);
    FCoreDelegates::ApplicationWillEnterBackgroundDelegate.AddUObject(this, &UGameManagerSubSystem::CommitPlayerStateBeforeSuspend);
    FCoreDelegates::GetApplicationWillTerminateDelegate().AddUObject(this, &UGameManagerSubSystem::CommitPlayerStateBeforeSuspend);

    if (!PostLoadMapCleanupHandle.IsValid())
    {
        PostLoadMapCleanupHandle = FCoreUObjectDelegates::PostLoadMapWithWorld.AddUObject(
            this,
            &UGameManagerSubSystem::HandlePostLoadMapRuntimeCleanup);
    }

    // Runs when the game instance is created; place initialization here.
}

void UGameManagerSubSystem::Deinitialize()
{
#if WITH_EDITOR
    if (!GIsEditor && !IsRunningCommandlet() && IsValid(GameSettings))
#else
    if (!IsRunningCommandlet() && IsValid(GameSettings))
#endif
    {
        if (GameSettings->CaptureLiveWindowedSize())
        {
            GameSettings->SaveSettingsData();
        }
    }
    CommitPlayerStateBeforeSuspend();
    FCoreDelegates::ApplicationWillEnterBackgroundDelegate.RemoveAll(this);
    FCoreDelegates::GetApplicationWillTerminateDelegate().RemoveAll(this);
    // Runs when the game instance shuts down; clean up runtime actors owned by the subsystem.
    StopGameplaySession(EEndPlayReason::Destroyed);
    V3DSimulatorPaths::ResetRuntimeCache();

    if (PostLoadMapCleanupHandle.IsValid())
    {
        FCoreUObjectDelegates::PostLoadMapWithWorld.Remove(PostLoadMapCleanupHandle);
        PostLoadMapCleanupHandle.Reset();
    }

    ReleaseMaterialDefaultAsset();
    WorldSelectionTravelSourceWorld.Reset();
    WorldNameBeforeMenuTravel.Reset();
    bMenuTravelStatePrepared = false;
    bMenuTravelSaveCompleted = false;

    Super::Deinitialize();
}

const FV3DMaterialAssetReferences& UGameManagerSubSystem::GetMaterialDefaultReferences()
{
    if (UMaterialDefaultRuntimeCache* Guard = AcquireMaterialDefaultReferenceGuard())
    {
        return Guard->References;
    }

    static const FV3DMaterialAssetReferences EmptyReferences;
    return EmptyReferences;
}

UMaterialDefaultRuntimeCache* UGameManagerSubSystem::AcquireMaterialDefaultReferenceGuard()
{
    // UObject loads and mutation of the shared table are game-thread-owned. Returning null
    // off-thread prevents a data race and prevents an accidental synchronous asset load.
    if (!ensureMsgf(IsInGameThread(), TEXT("AcquireMaterialDefaultReferenceGuard must run on the game thread")))
    {
        return nullptr;
    }

    // Placed actors can ask for glTF defaults before the asynchronous package gate finishes.
    // They must neither turn that request into a blocking load nor seal a partial material table.
    if (bGameplayAssetPreloadPending && !bRuntimeAssetsPreloaded)
    {
        return IsValid(MaterialDefaultRuntimeCache) ? MaterialDefaultRuntimeCache.Get() : nullptr;
    }

    if (!bMaterialDefaultAssetResolved && !bMaterialDefaultAssetResolving)
    {
        ResolveMaterialDefaultAsset();
    }

    return IsValid(MaterialDefaultRuntimeCache) ? MaterialDefaultRuntimeCache.Get() : nullptr;
}

bool UGameManagerSubSystem::ResolveMaterialDefaultAsset()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("glTF material defaults must be resolved on the game thread")))
    {
        return false;
    }

    if (bMaterialDefaultAssetResolving)
    {
        return IsValid(MaterialDefaultRuntimeCache);
    }
    TGuardValue<bool> ResolvingGuard(bMaterialDefaultAssetResolving, true);
    bMaterialDefaultAssetResolved = false;

    // Never mutate an old guard: a cancelled native glTFRuntime callback may still hold it.
    MaterialDefaultRuntimeCache = nullptr;

    UMaterialDefaultRuntimeCache* NewCache = NewObject<UMaterialDefaultRuntimeCache>(this);
    if (!IsValid(NewCache))
    {
        bMaterialDefaultAssetResolved = true;
        UE_LOG(LogTemp, Error, TEXT("glTF material runtime reference guard could not be allocated."));
        return false;
    }
    MaterialDefaultRuntimeCache = NewCache;

    UV3DSimulatorAssetRegistry* Registry =
        UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    if (!IsValid(Registry))
    {
        bMaterialDefaultAssetResolved = true;
        UE_LOG(LogTemp, Warning,
            TEXT("No central AssetRegistry is available; using generated Opaque (Masked) defaults."));
        FV3DMaterialSoftAssetReferences Defaults;
        TArray<FString> Failures;
        return Defaults.Resolve(NewCache->References, Failures);
    }

    TArray<FString> Failures;
    const bool bResolveCallSucceeded = Registry->V3DMaterials.Resolve(
        NewCache->References,
        Failures,
        !bRuntimeAssetsPreloaded);
    NewCache->References.Terrain = bRuntimeAssetsPreloaded
        ? Registry->TerrainMaterial.Get() : Registry->ResolveTerrainMaterial();
    if (!Registry->TerrainMaterial.IsNull() && (!IsValid(NewCache->References.Terrain) || NewCache->References.Terrain->IsTwoSided()))
    {
        Failures.Add(FString::Printf(
            TEXT("TerrainMaterial -> %s (unavailable or Two Sided enabled)"),
            *Registry->TerrainMaterial.ToSoftObjectPath().ToString()));
        NewCache->References.Terrain = nullptr;
    }
    NewCache->References.Foliage = bRuntimeAssetsPreloaded
        ? Registry->FoliageMaterial.Get() : Registry->ResolveFoliageMaterial();
    if (!Registry->FoliageMaterial.IsNull() && !FV3DMaterialAssetReferences::IsSupportedParent(NewCache->References.Foliage))
    {
        Failures.Add(FString::Printf(
            TEXT("FoliageMaterial -> %s (unavailable or unsupported blend mode)"),
            *Registry->FoliageMaterial.ToSoftObjectPath().ToString()));
        NewCache->References.Foliage = nullptr;
    }
    NewCache->References.Decal = bRuntimeAssetsPreloaded
        ? Registry->DecalMaterial.Get() : Registry->ResolveDecalMaterial();
    if (!Registry->DecalMaterial.IsNull() && !FV3DMaterialAssetReferences::IsSupportedDecalParent(NewCache->References.Decal))
    {
        Failures.Add(FString::Printf(
            TEXT("DecalMaterial -> %s (unavailable or MaterialDomain is not DeferredDecal)"),
            *Registry->DecalMaterial.ToSoftObjectPath().ToString()));
        NewCache->References.Decal = nullptr;
    }
    NewCache->References.Impostor = bRuntimeAssetsPreloaded
        ? Registry->ImpostorMaterial.Get() : Registry->ResolveImpostorMaterial();
    if (!Registry->ImpostorMaterial.IsNull() && !IsValid(NewCache->References.Impostor))
    {
        NewCache->References.Impostor = nullptr;
    }
    bMaterialDefaultAssetResolved = true;

    for (const FString& Failure : Failures)
    {
        UE_LOG(LogTemp, Warning, TEXT("Central V3D material fallback: %s"), *Failure);
    }

    UE_LOG(LogTemp, Display,
        TEXT("Central V3D material slots resolved. Configured=%d/6 Failures=%d"),
        Registry->V3DMaterials.NumConfiguredReferences(),
        Failures.Num());
    return bResolveCallSucceeded;
}

void UGameManagerSubSystem::ReleaseMaterialDefaultAsset()
{
    // Async requests can still retain the old cache object until their native callbacks finish.
    MaterialDefaultRuntimeCache = nullptr;
    bMaterialDefaultAssetResolved = false;
    bMaterialDefaultAssetResolving = false;
}

void UGameManagerSubSystem::SaveSettings()
{
    if (IsValid(GameSettings))
    {
        GameSettings->SaveSettingsData();
    }
}

void UGameManagerSubSystem::TogglePause()
{
    if (bIsWorldLoading)
    {
        return;
    }
    if (UWorld* World = GetWorld(); IsValid(World) && World->GetNetMode() != NM_Standalone)
    {
        SetGamePaused(false);
        return;
    }
    SetGamePaused(!bIsGamePaused);
}

namespace
{
    void SetWorldAudioComponentsPaused(UWorld* World, const bool bPauseAudio)
    {
        if (!IsValid(World))
        {
            return;
        }
        if (UWorldEnvironmentSubsystem* EnvSub = World->GetSubsystem<UWorldEnvironmentSubsystem>())
        {
            EnvSub->SetAudioPaused(bPauseAudio);
        }
        for (TObjectIterator<UAudioComponent> It; It; ++It)
        {
            UAudioComponent* AudioComp = *It;
            if (!IsValid(AudioComp) || AudioComp->GetWorld() != World || AudioComp->bIsUISound)
            {
                continue;
            }
            AudioComp->SetPaused(bPauseAudio);
        }
    }
}

void UGameManagerSubSystem::SetGamePaused(bool bPaused)
{
    if (bIsWorldLoading && bPaused)
    {
        return;
    }
    UWorld* World = GetWorld();
    if (bPaused && IsValid(World) && World->GetNetMode() != NM_Standalone)
    {
        bIsGamePaused = false;
        if (UGameplayStatics::IsGamePaused(World))
        {
            UGameplayStatics::SetGamePaused(World, false);
        }
        SetWorldAudioComponentsPaused(World, false);
        return;
    }
    bIsGamePaused = bPaused;
    if (IsValid(World))
    {
        UGameplayStatics::SetGamePaused(World, bIsGamePaused);
        SetWorldAudioComponentsPaused(World, bIsGamePaused);
    }
}

void UGameManagerSubSystem::SetWorldLoading(bool bLoading)
{
    bIsWorldLoading = bLoading;
    if (bIsWorldLoading)
    {
        bWorldLoadCompleted = false;
        ++WorldLoadGeneration;
        CancelScriptLoadCheck();
        SetGamePaused(false);
        UWorld* World = GetWorld();
        if (World)
        {
            if (UV3DScriptSubsystem* ScriptSub = World->GetSubsystem<UV3DScriptSubsystem>())
            {
                ScriptSub->NotifyWorldLoadBegin();
            }
        }
        if (!World || World->GetNetMode() != NM_Client)
        {
            if (IsValid(PlayerActor.Get()))
            {
                EnsurePlayerMovementLockedForLoading(PlayerActor.Get());
            }
            if (APlayerCharacterController* PC = Cast<APlayerCharacterController>(UGameplayStatics::GetPlayerController(this, 0)))
            {
                if (APawn* ControlledPawn = PC->GetPawn())
                {
                    EnsurePlayerMovementLockedForLoading(ControlledPawn);
                }
            }
        }
    }
    else
    {
        // Ensure loading widget is removed before ApplyGameInputMode checks HasActiveModalOrOverlayUI.
        HideLoadingWidget();
    }

    if (APlayerCharacterController* PlayerController = Cast<APlayerCharacterController>(UGameplayStatics::GetPlayerController(this, 0)))
    {
        if (bIsWorldLoading)
        {
            PlayerController->ApplyLoadingInputMode(LoadingWidgetInstance.Get());
        }
        else if (!GetGamePaused())
        {
            PlayerController->ApplyGameInputMode();
            if (APawn* ControlledPawn = PlayerController->GetPawn())
            {
                EnsurePlayerMovementUnlocked(ControlledPawn);
            }
        }
    }
    if (!bIsWorldLoading && IsValid(PlayerActor.Get()))
    {
        EnsurePlayerMovementUnlocked(PlayerActor.Get());
    }
}

void UGameManagerSubSystem::SetCameraComponent(USceneComponent* InCamera)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("UGameManagerSubSystem::SetCameraComponent must run on the game thread")))
    {
        return;
    }

    CurrentCamera = InCamera;
    if (UGameInstance* GameInstance = GetGameInstance())
    {
        if (UWeatherSubsystem* Weather = GameInstance->GetSubsystem<UWeatherSubsystem>())
        {
            Weather->SetWeatherCamera(InCamera);
        }
    }
}

bool UGameManagerSubSystem::TryNormalizeWorldFolderName(
    const FString& Candidate,
    FString& OutNormalized,
    const bool bRequireExistingDirectory)
{
    // A world name is an opaque direct-child key, not a path. Run the same normalization at every
    // trust boundary so menu selections, URL options, PIE overrides, and replication cannot drift.
    OutNormalized = Candidate.TrimStartAndEnd();
    if (OutNormalized.IsEmpty()
        || OutNormalized == TEXT(".")
        || OutNormalized == TEXT("..")
        || FPaths::GetCleanFilename(OutNormalized) != OutNormalized
        || FPaths::MakeValidFileName(OutNormalized) != OutNormalized)
    {
        OutNormalized.Reset();
        return false;
    }

    if (bRequireExistingDirectory)
    {
        const FString VirtualRoot = FPaths::Combine(V3DSimulatorPaths::WorldsRoot(), OutNormalized);
        if (!FGWorldArchive::HasPublishedArchive(FGWorldArchive::ResolveWorldArchivePath(VirtualRoot)))
        {
            OutNormalized.Reset();
            return false;
        }
    }
    return true;
}

void UGameManagerSubSystem::SetCurrentWorldName(FString Name)
{
    check(IsInGameThread());

    // Empty is the explicit menu/teardown reset. Invalid non-empty values also clear the old key:
    // retaining it could make a malformed network value reopen the previous world's data instead.
    if (Name.TrimStartAndEnd().IsEmpty())
    {
        CurrentWorldName.Reset();
        return;
    }

    FString Normalized;
    if (!TryNormalizeWorldFolderName(Name, Normalized, false))
    {
        UE_LOG(LogTemp, Error,
            TEXT("Rejected invalid external world folder key: %s"), *Name.Left(256));
        CurrentWorldName.Reset();
        return;
    }
    CurrentWorldName = MoveTemp(Normalized);
}

void UGameManagerSubSystem::SetPlayerActor(AActor* Actor)
{
    UWorld* World = GetWorld();
    if (!IsValid(Actor) || !World || Actor->GetWorld() != World)
    {
        return;
    }

    // The save record is intentionally single-player scoped. Ignore unpossessed, remote, and
    // split-screen secondary Pawns so they cannot consume the one-shot transform handshake.
    if (const APawn* Pawn = Cast<APawn>(Actor))
    {
        AController* OwnerController = Pawn->GetController();
        APlayerController* FirstPlayerController = World->GetFirstPlayerController();
        if (!IsValid(OwnerController)
            || (IsValid(FirstPlayerController) && OwnerController != FirstPlayerController)
            || (!IsValid(FirstPlayerController) && !OwnerController->IsLocalController()))
        {
            return;
        }
    }

    PlayerActor = Actor;
    if (World->GetNetMode() == NM_Client)
    {
        // Clients keep the local actor reference for camera/streaming helpers, but the authority
        // owns persistent spawn state and will replicate the resulting transform.
        bInitialPlayerTransformResolved = true;
        bPendingInitialControlRotation = false;
        return;
    }

    if (bInitialPlayerTransformResolved)
    {
        // Runtime character/GLB replacement must never replay the one-shot saved transform.
        return;
    }

    if (!bInitialPlayerDataLoadCompleted)
    {
        // BeginPlay ordering is not guaranteed. Preserve the PlayerStart transform provisionally
        // while the manager checks .dat; a valid saved transform may still supersede it.
        const FVector SpawnLocation = Actor->GetActorLocation();
        if (InitialPlayerLocationSource == EInitialPlayerLocationSource::None
            && IsFiniteWorldLocation(SpawnLocation))
        {
            PlayerLocation = SpawnLocation;
        }
        return;
    }

    TryResolveInitialPlayerTransform();
}

FVector UGameManagerSubSystem::GetPlayerLocation() const
{
    // Before spawn restoration completes, the persisted destination remains authoritative.
    if (bInitialPlayerTransformResolved)
        if (const AActor* Actor = PlayerActor.Get(); IsValid(Actor)
            && !Actor->IsActorBeingDestroyed() && Actor->GetWorld() == GetWorld())
            if (const FVector Location = Actor->GetActorLocation(); IsFiniteWorldLocation(Location))
                return Location;
    return PlayerLocation;
}

void UGameManagerSubSystem::SetPlayerLocation(
    const FVector& Location,
    const AActor* SourceActor)
{
    if (!IsFiniteWorldLocation(Location)
        || !IsValid(SourceActor)
        || SourceActor != PlayerActor.Get()
        || SourceActor->GetWorld() != GetWorld())
    {
        return;
    }

    if (!bInitialPlayerTransformResolved) return; // Do not overwrite a save during the spawn handshake.
    PlayerLocation = Location;
    if (IsValid(ActiveWorldData)) ActiveWorldData->PlayerLocation = Location;
    if (IsValid(ActivePlayerData))
    {
        FWorldPlayerRecord& PlayerRecord = ActivePlayerData->FindOrAddPlayer(ActivePlayerId);
        PlayerRecord.Location = Location;
        const APawn* Pawn = Cast<APawn>(SourceActor);
        const FRotator Rotation = Pawn && Pawn->GetController()
            ? Pawn->GetController()->GetControlRotation() : SourceActor->GetActorRotation();
        if (IsFiniteRotation(Rotation)) PlayerRecord.Rotation = Rotation.GetNormalized();
    }
}

void UGameManagerSubSystem::ApplyPendingInitialPlayerControlRotation(
    APlayerController* Controller)
{
    UWorld* World = GetWorld();
    if (!bPendingInitialControlRotation
        || !bInitialPlayerTransformResolved
        || !IsValid(Controller)
        || !World
        || World->GetNetMode() == NM_Client
        || Controller != World->GetFirstPlayerController()
        || Controller->GetPawn() != PlayerActor.Get()
        || !IsFiniteRotation(LoadedInitialPlayerRotation))
    {
        return;
    }

    // AGameModeBase::FinishRestartPlayer writes the PlayerStart rotation after OnPossess. This
    // method is called on the following tick so the validated save wins that final engine write.
    Controller->SetControlRotation(LoadedInitialPlayerRotation);
    Controller->ClientSetRotation(LoadedInitialPlayerRotation, true);
    bPendingInitialControlRotation = false;
}

void UGameManagerSubSystem::UpdateSettings()
{
    if (!IsValid(GameSettings))
    {
        return;
    }

    if (IsValid(PostProcess))
    {
        GameSettings->UpdateSettings(PostProcess);
    }
    else
    {
        // Streaming settings are still valid in menu/headless contexts even when no post process
        // component has been registered yet.
        GameSettings->UpdateSettings(nullptr);
    }

    const float EffectiveObjRadius = GameSettings->GetEffectiveObjectStreamingRadiusMeters();
    const bool bStreamingChanged = !bHasCachedStreamingSettings
        || CachedViewDistanceQuality != GameSettings->ViewDistanceQuality
        || CachedMaxRenderDistanceMeters != GameSettings->MaxRenderDistanceMeters
        || CachedMaxTextureResolution != GameSettings->MaxTextureResolution
        || !FMath::IsNearlyEqual(CachedObjectStreamingRadiusMeters, EffectiveObjRadius, 0.5f);
    if (bStreamingChanged)
    {
        bHasCachedStreamingSettings = true;
        CachedViewDistanceQuality = GameSettings->ViewDistanceQuality;
        CachedMaxRenderDistanceMeters = GameSettings->MaxRenderDistanceMeters;
        CachedMaxTextureResolution = GameSettings->MaxTextureResolution;
        CachedObjectStreamingRadiusMeters = EffectiveObjRadius;

        if (UWorldObjectStreamingSubsystem* Chunks = GetWorld()
            ? GetWorld()->GetSubsystem<UWorldObjectStreamingSubsystem>() : nullptr)
        {
            if (Chunks->IsRunning())
            {
                Chunks->SetLoadRadiusMeters(EffectiveObjRadius);
            }
        }

        if (UWorldSceneStreamingSubsystem* SceneStreaming = UWorldSceneStreamingSubsystem::Get(this))
        {
            SceneStreaming->RefreshStreamingQuality();
        }
    }

    // Height fog/cloud are ordinary settings.json toggles as well. Re-apply them to the active
    // environment immediately instead of requiring a world reload.
    if (IsValid(WorldEnvManagerActor))
    {
        WorldEnvManagerActor->RefreshRuntimeSettings();
    }
    GameSettings->SaveSettingsData();
}

UGameManagerSubSystem *UGameManagerSubSystem::GetSubSystem(AActor *InActor)
{
    return IsValid(InActor) ? GetSubSystem(InActor->GetWorld()) : nullptr;
}

UGameManagerSubSystem* UGameManagerSubSystem::GetSubSystem(const UObject* WorldContextObject)
{
    return IsValid(WorldContextObject) ? GetSubSystem(WorldContextObject->GetWorld()) : nullptr;
}

UGameManagerSubSystem *UGameManagerSubSystem::GetSubSystem(UWorld *InWorld)
{
    if (!InWorld)
    {
        return nullptr;
    }

    UGameInstance *Instance = InWorld->GetGameInstance();
    if (IsValid(Instance))
    {
        return Instance->GetSubsystem<UGameManagerSubSystem>();
    }
    else
    {
        return nullptr;
    }
}


void UGameManagerSubSystem::FinalizeWorldSelectionTravelState()
{
    bOpenWorldSelectionMenuOnNextMainWorld = false;
    bWorldSelectionMenuTravelInProgress = false;
    WorldSelectionTravelSourceWorld.Reset();
    WorldNameBeforeMenuTravel.Reset();
    bMenuTravelStatePrepared = false;
    bMenuTravelSaveCompleted = false;
}

void UGameManagerSubSystem::CancelWorldSelectionMenuTravel()
{
    if (bMenuTravelStatePrepared)
    {
        CurrentWorldName = WorldNameBeforeMenuTravel;
        if (UMultiplayerWorldSubSystem* Multiplayer = UMultiplayerWorldSubSystem::Get(this))
        {
            Multiplayer->SetSelectedWorldFolderName(CurrentWorldName);
        }
    }

    bPendingMainWorldRuntimePurge = false;
    FinalizeWorldSelectionTravelState();
    UE_LOG(LogTemp, Warning,
        TEXT("[MenuTravel] Cancelled the pending world-selection request and restored the active gameplay-world state."));
}

void UGameManagerSubSystem::ToggleFullscreen()
{
#if WITH_EDITOR
    if (GIsEditor) return;
#endif
    if (!GEngine)
    {
        return;
    }

    if (GEngine->GameViewport)
    {
        if (UWorld* World = GEngine->GameViewport->GetWorld())
        {
            if (UGameManagerSubSystem* Manager = UGameManagerSubSystem::FindGameManager(World))
            {
                if (UGameSettings* LocalSettings = Manager->GetGameSettings())
                {
                    LocalSettings->SyncFullscreenFlagFromLiveWindow();
                    LocalSettings->bFullscreen = !LocalSettings->bFullscreen;
                    LocalSettings->ApplyDisplayModeSettings(true);
                    LocalSettings->SaveSettingsData();
                    return;
                }
            }
        }
    }

    if (GFrameCounter == 0
        || !IsValid(GEngine->GameViewport)
        || !GEngine->GameViewport->Viewport
        || GEngine->GameViewport->Viewport->GetSizeXY().X <= 0
        || GEngine->GameViewport->Viewport->GetSizeXY().Y <= 0)
    {
        return;
    }

    UGameUserSettings *UserSettings = GEngine->GetGameUserSettings();
    if (IsValid(UserSettings))
    {
        const EWindowMode::Type CurrentMode = UserSettings->GetFullscreenMode();
        const EWindowMode::Type NewMode = (CurrentMode == EWindowMode::Windowed)
            ? EWindowMode::WindowedFullscreen
            : EWindowMode::Windowed;

        UserSettings->SetFullscreenMode(NewMode);
        UserSettings->ApplyResolutionSettings(false);
        UserSettings->ConfirmVideoMode();
        UserSettings->SaveSettings();

        if (GEngine->GameViewport)
        {
            if (FSlateApplication::IsInitialized())
            {
                if (const TSharedPtr<SViewport> ViewportWidget = GEngine->GameViewport->GetGameViewportWidget();
                    ViewportWidget.IsValid())
                {
                    if (const TSharedPtr<SWindow> GameWindow = FSlateApplication::Get().FindWidgetWindow(ViewportWidget.ToSharedRef());
                        GameWindow.IsValid())
                    {
                        GameWindow->BringToFront(false);
                    }
                }
                FSlateApplication::Get().ReleaseAllPointerCapture();
                FSlateApplication::Get().QueryCursor();
            }
            if (UGameSystemViewportClient* SystemViewport = Cast<UGameSystemViewportClient>(GEngine->GameViewport))
            {
                SystemViewport->ReassertVisibleCursorIfNeeded();
            }
        }
    }
}

FString UGameManagerSubSystem::GetDebugText()
{
    FString Result = TEXT("[Debug]");
    Result.Append(LINE_TERMINATOR);
    Result = GetHardwareInfoText(Result);
    Result = GetFramerateInfoText(Result);
    return Result;
}

FString UGameManagerSubSystem::GetHardwareInfoText(FString InString)
{
    FSystemHardwareInfo Info = USystemInfoFunctionLibrary::GetSystemHardwareInfo();
    InString.Append(TEXT("CPU Name: ")).Append(Info.CPUBrand).Append(LINE_TERMINATOR);
    InString.Append(TEXT("CPU Core Count: ")).Append(FString::FromInt(Info.CoreCount));
    InString.Append(LINE_TERMINATOR);
    InString.Append(TEXT("GPU Name: ")).Append(Info.GPUBrand).Append(LINE_TERMINATOR);
    FString Used = FString::FromInt(USystemInfoFunctionLibrary::GetUsedMemory());
    FString Total = FString::FromInt(USystemInfoFunctionLibrary::GetTotalMemory());
    InString.Append(TEXT("Memory: ")).Append(Used).Append(TEXT(" / "));
    InString.Append(Total).Append(TEXT(" (MB)")).Append(LINE_TERMINATOR);
    return InString;
}

FString UGameManagerSubSystem::GetFramerateInfoText(FString InString)
{
    int32 FPS = FMath::RoundToInt(USystemInfoFunctionLibrary::GetFramerate());
    // Prevent overflow
    if (TotalSumFPS >= TNumericLimits<int32>::Max() - FPS)
    {
        TotalSumFPS = 0;
        TotalCountFPS = 0;
    }
    TotalSumFPS += FPS;
    TotalCountFPS += 1;
    int32 AvgFPS = FMath::RoundToInt(TotalSumFPS / (float)TotalCountFPS);
    InString.Append(TEXT("FPS: ")).Append(FString::FromInt(FPS)).Append(LINE_TERMINATOR);
    InString.Append(TEXT("FPS(Avg): ")).Append(FString::FromInt(AvgFPS)).Append(LINE_TERMINATOR);
    return InString;
}

void UGameManagerSubSystem::ApplyGameModeConfig(const AV3DSimulatorGameplayGameModeBase* InConfigGameMode)
{
    FScopedSimulatorLoadCheckpoint Checkpoint(TEXT("Apply gameplay config and loaded material references"));
    if (!IsValid(InConfigGameMode))
    {
        return;
    }

    // Level actors own only numeric/session tuning. Asset/class references live in the GameInstance registry.
    PlacementGridSpacing = InConfigGameMode->PlacementGridSpacing;
    PlacementGridLineThickness = InConfigGameMode->PlacementGridLineThickness;
    PlacementGridMaxRadius = InConfigGameMode->PlacementGridMaxRadius;
    PlacementGridStrongRadius = InConfigGameMode->PlacementGridStrongRadius;
    PlacementGridFadeRadius = InConfigGameMode->PlacementGridFadeRadius;
    OceanTransform = GetHardcodedOceanTransform();
    PlacementTraceDistance = InConfigGameMode->PlacementTraceDistance;
    CrosshairCollisionTraceDistance = InConfigGameMode->CrosshairCollisionTraceDistance;
    FreeSpacePlacementDistance = InConfigGameMode->FreeSpacePlacementDistance;
    bAllowFreeSpacePlacement = InConfigGameMode->bAllowFreeSpacePlacement;
    GridSize = InConfigGameMode->GridSize;
    SurfacePlacementOffset = InConfigGameMode->SurfacePlacementOffset;
    VehicleEnterDistance = InConfigGameMode->VehicleEnterDistance;
    bAutoSaveScene = InConfigGameMode->bAutoSaveScene;
    SceneAutoSaveIntervalSeconds = InConfigGameMode->SceneAutoSaveIntervalSeconds;
    bSaveSceneOnEndPlay = InConfigGameMode->bSaveSceneOnEndPlay;
    PlayMode = InConfigGameMode->PlayMode;

    UV3DSimulatorAssetRegistry* Registry =
        UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);

    auto IsUsableClass = [](UClass* Class, UClass* RequiredBase)
    {
        return FV3DRuntimeSafety::IsInstantiableClass(Class, RequiredBase);
    };

    UClass* ResolvedStatic = Registry ? Registry->StaticActorClass.Get() : nullptr;
    StaticActorClass = IsUsableClass(ResolvedStatic, AStaticActor::StaticClass())
        ? ResolvedStatic : AStaticActor::StaticClass();

    UClass* ResolvedDynamic = Registry ? Registry->DynamicActorClass.Get() : nullptr;
    DynamicActorClass = IsUsableClass(ResolvedDynamic, ADynamicActor::StaticClass())
        ? ResolvedDynamic : ADynamicActor::StaticClass();

    UClass* ResolvedVehicle = Registry ? Registry->VehiclePawnClass.Get() : nullptr;
    VehiclePawnClass = IsUsableClass(ResolvedVehicle, AVehiclePawn::StaticClass())
        ? ResolvedVehicle : AVehiclePawn::StaticClass();

    UClass* ResolvedWeapon = Registry ? Registry->WeaponActorClass.Get() : nullptr;
    WeaponActorClass = IsUsableClass(ResolvedWeapon, AWeaponActor::StaticClass())
        ? ResolvedWeapon : AWeaponActor::StaticClass();

    UClass* ResolvedEnv = Registry ? Registry->WorldEnvManagerClass.Get() : nullptr;
    WorldEnvManagerClass = IsUsableClass(ResolvedEnv, AWorldEnvManager::StaticClass())
        ? ResolvedEnv : AWorldEnvManager::StaticClass();

    UClass* ResolvedWater = Registry ? Registry->WaterActorClass.Get() : nullptr;
    WaterClass = IsUsableClass(ResolvedWater, AWaterActor::StaticClass())
        ? ResolvedWater : AWaterActor::StaticClass();

    UClass* ResolvedRain = Registry ? Registry->RainWeatherActorClass.Get() : nullptr;
    RainWeatherActorClass = IsUsableClass(ResolvedRain, AActor::StaticClass()) ? ResolvedRain : nullptr;

    WeatherSurfaceDecalMaterial = Registry ? Registry->WeatherSurfaceDecalMaterial.Get() : nullptr;
    PlacementGridMaterial = Registry ? Registry->PlacementGridMaterial.Get() : nullptr;
    PlacementGuideMaterial = Registry ? Registry->PlacementGuideMaterial.Get() : nullptr;

    if (!bMaterialDefaultAssetResolved)
    {
        ResolveMaterialDefaultAsset();
    }
}

FVector UGameManagerSubSystem::GetSessionOwnerLocation() const
{
    return SessionOwner.IsValid() ? SessionOwner->GetActorLocation() : FVector::ZeroVector;
}

void UGameManagerSubSystem::EnsureRuntimeComponents()
{
    AActor* OwnerActor = SessionOwner.Get();
    if (!IsValid(OwnerActor))
    {
        return;
    }

    Root = OwnerActor->GetRootComponent();
    if (IsValid(PlacementGridComponent))
    {
        return;
    }

    // The grid mesh is runtime state, so it is created by the subsystem on the config actor instead of being an editor property.
    PlacementGridComponent = NewObject<UProceduralMeshComponent>(OwnerActor, TEXT("PlacementGrid_Runtime"));
    if (IsValid(PlacementGridComponent))
    {
        OwnerActor->AddInstanceComponent(PlacementGridComponent);
        if (IsValid(Root))
        {
            PlacementGridComponent->SetupAttachment(Root);
        }
        PlacementGridComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        PlacementGridComponent->SetGenerateOverlapEvents(false);
        PlacementGridComponent->SetCastShadow(false);
        PlacementGridComponent->SetHiddenInGame(true);
        PlacementGridComponent->RegisterComponent();
    }
}


bool UGameManagerSubSystem::IsActiveGameMode(const AV3DSimulatorGameplayGameModeBase* GameMode) const
{
    return ConfigGameMode.Get() == GameMode && SessionOwner.Get() == GameMode;
}

void UGameManagerSubSystem::StartGameplaySession(AV3DSimulatorGameplayGameModeBase* InGameMode)
{
    if (!IsValid(InGameMode) || InGameMode->IsActorBeingDestroyed())
    {
        return;
    }
    StartGameplaySessionInternal(InGameMode, InGameMode);
}

void UGameManagerSubSystem::StartClientGameplaySession(APlayerController* InOwnerController)
{
    if (!IsValid(InOwnerController) || InOwnerController->IsActorBeingDestroyed())
    {
        return;
    }

    // GameMode exists only on authority, but AGameStateBase replicates the active GameModeClass.
    // Prefer that class's CDO so Blueprint defaults configured on MultiplayGameMode also reach
    // clients. Fall back to the native common CDO while GameState is not ready yet.
    const AV3DSimulatorGameplayGameModeBase* Defaults =
        GetDefault<AV3DSimulatorGameplayGameModeBase>();

    if (const UWorld* World = InOwnerController->GetWorld())
    {
        if (const AGameStateBase* GameState = World->GetGameState())
        {
            UClass* ReplicatedGameModeClass = GameState->GameModeClass.Get();
            if (IsValid(ReplicatedGameModeClass)
                && ReplicatedGameModeClass->IsChildOf(AV3DSimulatorGameplayGameModeBase::StaticClass()))
            {
                if (const AV3DSimulatorGameplayGameModeBase* ReplicatedDefaults =
                    Cast<AV3DSimulatorGameplayGameModeBase>(ReplicatedGameModeClass->GetDefaultObject()))
                {
                    Defaults = ReplicatedDefaults;
                }
            }
        }
    }

    // Replication can call this again after the local render session was already started. Refresh
    // tunables from the now-known Blueprint GameMode CDO instead of rebuilding the whole session.
    if (bManagerStarted && SessionOwner.Get() == InOwnerController)
    {
        ApplyGameModeConfig(Defaults);
        return;
    }

    StartGameplaySessionInternal(InOwnerController, Defaults);
}

void UGameManagerSubSystem::StartGameplaySessionInternal(
    AActor* InOwnerActor,
    const AV3DSimulatorGameplayGameModeBase* InConfigGameMode)
{
    if (!IsValid(InOwnerActor) || !IsValid(InConfigGameMode))
    {
        return;
    }

    check(IsInGameThread());
    UWorld* World = InOwnerActor->GetWorld();
    if (!IsValid(World) || World != GetWorld())
    {
        return;
    }

    if (bManagerStarted && SessionOwner.IsValid()
        && !SessionOwner->IsActorBeingDestroyed()
        && SessionOwner->GetWorld() == World)
    {
        SpawnWorldEnvManager();
        return;
    }

    if (bGameplayAssetPreloadPending && SessionOwner.Get() == InOwnerActor)
    {
        // Replicated GameMode defaults can arrive while the client is loading dependencies.
        // The registry dependency set is unchanged; use the latest defaults when it completes.
        GameplayPreloadConfig = InConfigGameMode;
        GameplayPreloadConfigClass = InConfigGameMode->GetClass();
        return;
    }

    if (bGameplayAssetPreloadPending)
    {
        StopGameplaySession(EEndPlayReason::Destroyed);
    }
    if (bManagerStarted && SessionOwner.Get() != InOwnerActor)
    {
        StopGameplaySession(EEndPlayReason::Destroyed);
    }

    SessionOwner = InOwnerActor;
    ConfigGameMode = Cast<AV3DSimulatorGameplayGameModeBase>(InOwnerActor);
    GameplayPreloadConfig = InConfigGameMode;
    GameplayPreloadConfigClass = InConfigGameMode->GetClass();
    bGameplayAssetPreloadPending = true;
    bRuntimeAssetsPreloaded = false;
    const uint64 Generation = ++GameplayAssetPreloadGeneration;
    SetWorldLoading(true);
    SetLoadingStatus(0.005f);
    ShowLoadingWidget(true);
    if (GameplayAssetPreloadGeneration != Generation || SessionOwner.Get() != InOwnerActor
        || GetWorld() != World) return;

    GameplayPreloadPaths.Reset();
    TSet<FSoftObjectPath> UniquePaths;
    const auto AddPath = [this, &UniquePaths](const FSoftObjectPath& Path)
    {
        if (Path.IsValid() && !UniquePaths.Contains(Path))
        {
            UniquePaths.Add(Path);
            GameplayPreloadPaths.Add(Path);
        }
    };
    if (const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
    {
        AddPath(Registry->StaticActorClass.ToSoftObjectPath());
        AddPath(Registry->DynamicActorClass.ToSoftObjectPath());
        AddPath(Registry->VehiclePawnClass.ToSoftObjectPath());
        AddPath(Registry->WeaponActorClass.ToSoftObjectPath());
        AddPath(Registry->WorldEnvManagerClass.ToSoftObjectPath());
        AddPath(Registry->WaterActorClass.ToSoftObjectPath());
        AddPath(Registry->RainWeatherActorClass.ToSoftObjectPath());
        AddPath(Registry->WeatherSurfaceDecalMaterial.ToSoftObjectPath());
        AddPath(Registry->PlacementGridMaterial.ToSoftObjectPath());
        AddPath(Registry->PlacementGuideMaterial.ToSoftObjectPath());
        AddPath(Registry->LoadingWidgetClass.ToSoftObjectPath());
        AddPath(Registry->TerrainMaterial.ToSoftObjectPath());
        AddPath(Registry->FoliageMaterial.ToSoftObjectPath());
        AddPath(Registry->DecalMaterial.ToSoftObjectPath());
        const FV3DMaterialSoftAssetReferences& Materials = Registry->V3DMaterials;
        TArray<FSoftObjectPath> MaterialPaths; Materials.GetPreloadPaths(MaterialPaths);
        for (const auto& Path : MaterialPaths) AddPath(Path);
        AddPath(Registry->ImpostorMaterial.ToSoftObjectPath());
        AddPath(Registry->ImpostorPlaneMesh.ToSoftObjectPath());

    }

    TArray<FString> PathNames;
    PathNames.Reserve(GameplayPreloadPaths.Num());
    for (const FSoftObjectPath& Path : GameplayPreloadPaths) PathNames.Add(Path.ToString());
    FSimulatorFileServices::WriteStartupLog(FString::Printf(
        TEXT("Gameplay dependency preload queued. Generation=%llu Owner=%s Assets=%d Paths=%s"),
        Generation, *GetNameSafe(InOwnerActor), PathNames.Num(), *FString::Join(PathNames, TEXT(", "))));

    const TWeakObjectPtr<UGameManagerSubSystem> WeakThis(this);
    const TWeakObjectPtr<AActor> StartupOwner(InOwnerActor);
    const TWeakObjectPtr<UWorld> StartupWorld(World);
    const FStreamableDelegate Complete = FStreamableDelegate::CreateLambda(
        [WeakThis, StartupOwner, StartupWorld, Generation]()
        {
            if (UGameManagerSubSystem* Manager = WeakThis.Get())
                Manager->CompleteGameplayAssetPreload(Generation, StartupOwner, StartupWorld);
        });
    if (!GameplayPreloadPaths.IsEmpty())
    {
        FScopedSimulatorLoadCheckpoint Checkpoint(TEXT("Queue gameplay dependency packages"));
        GameplayAssetPreloadHandle = UAssetManager::GetStreamableManager().RequestAsyncLoad(
            GameplayPreloadPaths, Complete);
        if (GameplayAssetPreloadHandle.IsValid()) return;
        FSimulatorFileServices::WriteStartupLog(
            TEXT("Gameplay dependency preload could not be queued; using available assets and native class fallbacks."));
    }
    // Even an empty/already-loaded set resumes on a following tick, allowing the native loading
    // screen to be built before world components and the archive session are initialized.
    World->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this,
        [this, StartupOwner, StartupWorld, Generation]()
        {
            CompleteGameplayAssetPreload(Generation, StartupOwner, StartupWorld);
        }));
}

void UGameManagerSubSystem::CancelGameplayAssetPreload()
{
    ++GameplayAssetPreloadGeneration;
    bGameplayAssetPreloadPending = false;
    GameplayPreloadConfig.Reset();
    GameplayPreloadConfigClass = nullptr;
    GameplayPreloadPaths.Reset();
    if (GameplayAssetPreloadHandle.IsValid())
    {
        GameplayAssetPreloadHandle->CancelHandle();
        GameplayAssetPreloadHandle.Reset();
    }
}

void UGameManagerSubSystem::CompleteGameplayAssetPreload(const uint64 ExpectedGeneration,
    TWeakObjectPtr<AActor> StartupOwner, TWeakObjectPtr<UWorld> StartupWorld)
{
    check(IsInGameThread());
    if (!bGameplayAssetPreloadPending || GameplayAssetPreloadGeneration != ExpectedGeneration) return;
    AActor* Owner = StartupOwner.Get();
    const AV3DSimulatorGameplayGameModeBase* Config = GameplayPreloadConfig.Get();
    if (!IsValid(Owner) || Owner->IsActorBeingDestroyed() || !IsValid(Config)
        || !StartupWorld.IsValid() || Owner->GetWorld() != StartupWorld.Get()
        || GetWorld() != StartupWorld.Get() || SessionOwner != StartupOwner)
    {
        CancelGameplayAssetPreload();
        bWorldLoadCompleted = false;
        HideLoadingWidget();
        SetWorldLoading(false);
        return;
    }

    int32 ReadyCount = 0;
    for (const FSoftObjectPath& Path : GameplayPreloadPaths)
        if (IsValid(Path.ResolveObject())) ++ReadyCount;
    FSimulatorFileServices::WriteStartupLog(FString::Printf(
        TEXT("Gameplay dependency preload completed. Generation=%llu Ready=%d Requested=%d Owner=%s"),
        ExpectedGeneration, ReadyCount, GameplayPreloadPaths.Num(), *GetNameSafe(Owner)));

    // Keep packages pinned while UPROPERTY fields/material guards adopt them. No failed optional
    // reference is synchronously retried during runtime bootstrap.
    TSharedPtr<FStreamableHandle> CompletedHandle = MoveTemp(GameplayAssetPreloadHandle);
    bRuntimeAssetsPreloaded = true;
    FScopedSimulatorLoadCheckpoint Checkpoint(TEXT("Initialize gameplay after dependency preload"));
    ContinueGameplaySessionAfterAssetPreload(Owner, Config);
    if (GameplayAssetPreloadGeneration == ExpectedGeneration) CancelGameplayAssetPreload();
}

void UGameManagerSubSystem::ContinueGameplaySessionAfterAssetPreload(
    AActor* InOwnerActor, const AV3DSimulatorGameplayGameModeBase* InConfigGameMode)
{
    UWorld* World = InOwnerActor->GetWorld();
    const uint64 StartupGeneration = GameplayAssetPreloadGeneration;
    const auto IsCurrentStartup = [this, InOwnerActor, World, StartupGeneration]()
    {
        return bGameplayAssetPreloadPending && GameplayAssetPreloadGeneration == StartupGeneration
            && IsValid(InOwnerActor) && !InOwnerActor->IsActorBeingDestroyed()
            && SessionOwner.Get() == InOwnerActor && GetWorld() == World;
    };
    ApplyGameModeConfig(InConfigGameMode);

    // World environment is a rendering prerequisite and intentionally starts before .v3d I/O.
    SpawnWorldEnvManager();
    if (!IsCurrentStartup()) return; // Blueprint actor construction can request travel/stop.

    bMenuTravelStatePrepared = false;
    bMenuTravelSaveCompleted = false;
    WorldNameBeforeMenuTravel.Reset();

    UMultiplayerWorldSubSystem* Multiplayer = UMultiplayerWorldSubSystem::Get(this);
    FString ResolvedWorldName;
    FString ResolutionSource;
    const auto TryWorldCandidate =
        [&ResolvedWorldName, &ResolutionSource](const FString& Candidate, const TCHAR* Source)
        {
            if (!ResolvedWorldName.IsEmpty())
            {
                return true;
            }
            const FString TrimmedCandidate = Candidate.TrimStartAndEnd();
            if (TrimmedCandidate.IsEmpty())
            {
                return false;
            }
            FString Normalized;
            if (!UGameManagerSubSystem::TryNormalizeWorldFolderName(TrimmedCandidate, Normalized, true))
            {
                UE_LOG(LogTemp, Warning,
                    TEXT("Ignored unavailable or invalid world hand-off. Source=%s Value=%s"),
                    Source, *TrimmedCandidate.Left(256));
                return false;
            }
            ResolvedWorldName = MoveTemp(Normalized);
            ResolutionSource = Source;
            return true;
        };

    const TCHAR* WorldOption = World->URL.GetOption(TEXT("World="), nullptr);
    const FString UrlWorldCandidate =
        (WorldOption && FCString::Strlen(WorldOption) > 0) ? FString(WorldOption) : FString();

    bool bMatchedLaunchDescriptor = false;
    bool bLaunchDescriptorMismatch = false;
    if (IsValid(Multiplayer))
    {
        const TSoftObjectPtr<UWorld> RequestedWorld = Multiplayer->GetRequestedWorldAsset();
        if (!RequestedWorld.IsNull())
        {
            bMatchedLaunchDescriptor = CurrentWorldMatchesSoftAsset(World, RequestedWorld);
            if (bMatchedLaunchDescriptor)
            {
                // The GameInstance-persistent descriptor is authoritative for local/host travel.
                // The URL carries the same folder only as a hand-off/diagnostic value; it must never
                // be allowed to redirect a verified map/GameMode pair to another external .v3d world.
                TryWorldCandidate(
                    Multiplayer->GetRequestedWorldFolder(),
                    TEXT("validated launch descriptor"));
                TryWorldCandidate(
                    Multiplayer->GetSelectedWorldFolderName(),
                    TEXT("validated world selection"));

                if (!UrlWorldCandidate.IsEmpty())
                {
                    FString NormalizedUrlWorld;
                    if (!TryNormalizeWorldFolderName(UrlWorldCandidate, NormalizedUrlWorld, true))
                    {
                        UE_LOG(LogTemp, Warning,
                            TEXT("[WorldTravel] Ignoring invalid World= URL option on a validated launch. Value=%s"),
                            *UrlWorldCandidate.Left(256));
                    }
                    else if (!ResolvedWorldName.IsEmpty()
                        && !NormalizedUrlWorld.Equals(ResolvedWorldName, ESearchCase::CaseSensitive))
                    {
                        UE_LOG(LogTemp, Error,
                            TEXT("[WorldTravel] World hand-off mismatch ignored. Map=%s DescriptorFolder=%s URLFolder=%s"),
                            *World->GetOutermost()->GetName(),
                            *ResolvedWorldName,
                            *NormalizedUrlWorld);
                    }
                }
            }
            else
            {
                bLaunchDescriptorMismatch = true;
                UE_LOG(LogTemp, Error,
                    TEXT("[WorldTravel] Launch descriptor map mismatch. Active=%s Requested=%s Folder=%s"),
                    *World->GetOutermost()->GetName(),
                    *RequestedWorld.ToSoftObjectPath().ToString(),
                    *Multiplayer->GetRequestedWorldFolder());
            }
        }
    }

    if (bLaunchDescriptorMismatch)
    {
        // Do not continue with a fallback folder: that can load a valid .v3d archive into the wrong
        // UWorld and makes the entire scene appear corrupted even though the underlying assets are fine.
        FailWorldStartup(FString::Printf(
            TEXT("World startup refused: active map does not match the pending launch descriptor. Active=%s Requested=%s"),
            *World->GetOutermost()->GetName(),
            *Multiplayer->GetRequestedWorldAsset().ToSoftObjectPath().ToString()));
        return;
    }

    if (!bMatchedLaunchDescriptor)
    {
        // Network-client/server travel has no local launch descriptor, so the server-provided URL
        // remains the authoritative hand-off in that path.
        if (!UrlWorldCandidate.IsEmpty())
        {
            TryWorldCandidate(UrlWorldCandidate, TEXT("URL option"));
        }

    }
    TryWorldCandidate(InConfigGameMode->WorldFolderName, TEXT("game mode default"));

    if (ResolvedWorldName.IsEmpty())
    {
        const FString MapFolderName = UWorld::RemovePIEPrefix(
            FPaths::GetBaseFilename(World->GetMapName()), nullptr);
        TryWorldCandidate(MapFolderName, TEXT("PIE map folder"));
    }

    CurrentWorldName = MoveTemp(ResolvedWorldName);
    if (!CurrentWorldName.IsEmpty() && IsValid(Multiplayer))
    {
        Multiplayer->SetSelectedWorldFolderName(CurrentWorldName);
    }
    if (bMatchedLaunchDescriptor && IsValid(Multiplayer)) Multiplayer->ClearRequestedWorld();

    const FString ResolvedWorldRoot = GetWorldRootPath();
    UE_LOG(LogTemp, Display,
        TEXT("Resolved runtime world root. SelectedWorld=%s Root=%s Source=%s"),
        CurrentWorldName.IsEmpty() ? TEXT("<empty>") : *CurrentWorldName,
        *ResolvedWorldRoot,
        ResolutionSource.IsEmpty() ? TEXT("<none>") : *ResolutionSource);

    if (ResolvedWorldRoot.IsEmpty())
    {
        FailWorldStartup(TEXT("World startup failed: no explicit world folder could be resolved."));
        return;
    }

    if (World->GetNetMode() != NM_Standalone && World->GetNetMode() != NM_Client)
    {
        AMultiplayerWorldStateActor::SpawnOrUpdateForWorld(this, CurrentWorldName);
    }

    if (!ValidateResolvedGameMode())
    {
        FailWorldStartup(TEXT("World startup refused: the destination map's World Settings GameMode is missing or invalid."));
        return;
    }
    EnsureRuntimeComponents();

    if (bManagerStarted)
    {
        return;
    }
    bManagerStarted = true;
    bWorldStartupContinued = false;

    SetWorldLoading(true);
    SetLoadingStatus(0.01f);
    if (!IsCurrentStartup()) return;
    ShowLoadingWidget();
    if (!IsCurrentStartup()) return; // Configured WBP Construct can replace the session.

    UModelDatabaseSubsystem* ModelDatabase = GetGameInstance()
        ? GetGameInstance()->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    if (ModelDatabase)
    {
        TWeakObjectPtr<UGameManagerSubSystem> WeakThis(this);
        const TWeakObjectPtr<AActor> StartupOwner = SessionOwner;
        ModelDatabase->InitializeForWorld(GetWorldRootPath(), FModelDatabaseReady::CreateLambda(
            [WeakThis, StartupOwner](const bool bSuccess, const FString& Error)
            {
                UGameManagerSubSystem* StrongThis = WeakThis.Get();
                if (!IsValid(StrongThis) || !StrongThis->bManagerStarted
                    || !StartupOwner.IsValid() || StrongThis->SessionOwner != StartupOwner)
                {
                    return;
                }
                if (!bSuccess)
                {
                    StrongThis->FailWorldStartup(FString::Printf(
                        TEXT("Failed to open the world model index: %s"), *Error));
                    return;
                }
                UModelDatabaseSubsystem* ReadyDatabase = StrongThis->GetGameInstance()
                    ? StrongThis->GetGameInstance()->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
                if (!ReadyDatabase || !ReadyDatabase->IsBuiltWorld())
                {
                    StrongThis->FailWorldStartup(
                        TEXT("World startup failed: runtime uses V3Ds/*.v3dx or V3Ds/*.v3d. Build the project first from the Editor UI in MainWorld."));
                    return;
                }
                StrongThis->ContinueWorldStartupAfterDatabase();
            }));
    }
    else
    {
        FailWorldStartup(TEXT("World startup failed: the model database subsystem is unavailable."));
    }

    UE_LOG(LogTemp, Display, TEXT("[Gameplay] Session active. Owner=%s GameMode=%s"),
        *GetNameSafe(SessionOwner.Get()),
        ConfigGameMode.IsValid() ? *GetNameSafe(ConfigGameMode.Get()) : TEXT("<client>"));
    NotifyStateChanged();
}

void UGameManagerSubSystem::ContinueWorldStartupAfterDatabase()
{
    check(IsInGameThread());
    if (!bManagerStarted || bWorldStartupContinued) return;
    FScopedSimulatorLoadCheckpoint Checkpoint(TEXT("Continue world startup after archive index"));

    UModelDatabaseSubsystem* Database = GetGameInstance()
        ? GetGameInstance()->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    if (!Database || !Database->IsBuiltWorld())
    {
        FailWorldStartup(
            TEXT("World startup failed: no verified .v3d archive is open."));
        return;
    }

    bWorldStartupContinued = true;
    // The archive directory is now verified. Phase 1 static streaming maps into 10..75%,
    // Phase 2 dynamic/saved scene into 75..84%, and Phase 3 player/spawn into 84..96%.
    SetLoadingStatus(FMath::Max(LoadingStatus, 0.10f));
    RefreshBuiltModelLists();
    BuildAvailableItems();
    InitializeToolbarSlotsIfNeeded();
    ApplySelectedToolbarItem(false);
    UWorld* World = GetWorld();
    auto* Chunks = World ? World->GetSubsystem<UWorldObjectStreamingSubsystem>() : nullptr;
    if (!Chunks)
    {
        FailWorldStartup(TEXT("World-object streaming is unavailable"));
        return;
    }
    const float ObjectRadiusMeters = IsValid(GameSettings)
        ? GameSettings->GetEffectiveObjectStreamingRadiusMeters() : 512.0f;
    const TWeakObjectPtr<UGameManagerSubSystem> WeakThis(this);
    const TWeakObjectPtr<AActor> StartupOwner = SessionOwner;
    Chunks->Start(GetWorldRootPath(), ObjectRadiusMeters, [WeakThis, StartupOwner](bool bReady, FString Error)
    {
        UGameManagerSubSystem* Manager = WeakThis.Get();
        if (!Manager || !Manager->bManagerStarted || !StartupOwner.IsValid()
            || Manager->SessionOwner != StartupOwner) return;
        if (!bReady)
        {
            Manager->FailWorldStartup(TEXT("World save could not be opened: ") + Error);
            return;
        }
        Manager->ContinueWorldStartupAfterSaveOpen();
    });
}

void UGameManagerSubSystem::ContinueWorldStartupAfterSaveOpen()
{
    InitializeRuntimeWorldState();
    NotifyToolbarChanged();
    // Phase 2 of LoadWorldAsync() enables dynamic spawns and invokes LoadSavedScene() once static meshes are ready.
    if (bAutoSaveScene && SceneAutoSaveIntervalSeconds >= 5.0f)
    {
        if (UWorld* AutoSaveWorld = GetWorld(); IsValid(AutoSaveWorld))
        {
            AutoSaveWorld->GetTimerManager().SetTimer(
                SceneAutoSaveTimerHandle,
                this,
                &UGameManagerSubSystem::AutoSaveScene,
                SceneAutoSaveIntervalSeconds,
                true);
        }
    }
}

void UGameManagerSubSystem::FailWorldStartup(const FString& Message)
{
    check(IsInGameThread());
    ++WorldLoadGeneration;
    CancelScriptLoadCheck();

    CancelGameplayAssetPreload();
    LastSaveMessage = Message;
    FSimulatorFileServices::WriteStartupLog(TEXT("ERROR: ") + Message);
    UE_LOG(LogTemp, Error, TEXT("%s"), *Message);

    // Never destroy WorldEnvManager here. Its dependency-free atmosphere is intentionally kept
    // visible so a source/config error produces a usable diagnostic scene rather than a black map.
    bWorldLoadCompleted = false;
    HideLoadingWidget();
    SetWorldLoading(false);
    NotifyStateChanged();
}

void UGameManagerSubSystem::StopGameplaySession(
    const EEndPlayReason::Type EndPlayReason,
    const AV3DSimulatorGameplayGameModeBase* RequestingGameMode)
{
    // An old map actor can finish EndPlay after the destination map has already started its own
    // manager. Never let that stale callback tear down the destination world's streaming session.
    if (RequestingGameMode && SessionOwner.IsValid() && SessionOwner.Get() != RequestingGameMode)
    {
        UE_LOG(LogTemp, Display,
            TEXT("[Gameplay] Ignored stale GameplayGameMode EndPlay. Requester=%s Active=%s"),
            *GetNameSafe(RequestingGameMode),
            *GetNameSafe(SessionOwner.Get()));
        return;
    }

    CancelGameplayAssetPreload();
    CancelProjectBuild();
    CompactTrackedEntityReferences();

    const bool bHadActiveRuntimeWorld = bManagerStarted
        || bRuntimeWorldStateInitialized
        || IsValid(StreamSubSystem)
        || IsValid(WorldEnvManagerActor)
        || IsValid(OceanActor)
        || IsValid(LoadingWidgetInstance.Get())
        || SpawnedStatics.Num() > 0
        || SpawnedVehicles.Num() > 0
        || IsValid(EquippedWeapon);

    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(SceneAutoSaveTimerHandle);
        World->GetTimerManager().ClearTimer(WorldDataSaveTimerHandle);
        World->GetTimerManager().ClearAllTimersForObject(this);
        if (UV3DScriptSubsystem* ScriptSub = World->GetSubsystem<UV3DScriptSubsystem>())
        {
            ScriptSub->NotifyWorldShutdownBegin();
            ScriptSub->UnloadAllWorldScripts();
            ScriptSub->ClearScriptModules();
            ScriptSub->OnChatMessage.Clear();
        }
    }

    if (bHadActiveRuntimeWorld && bSaveSceneOnEndPlay && !bMenuTravelSaveCompleted
        && EndPlayReason != EEndPlayReason::Destroyed)
    {
        // Fallback for editor shutdown or travel paths that did not run the pre-travel commit.
        SaveScene();
        CommitPlayerStateBeforeSuspend();
        bMenuTravelSaveCompleted = true;
    }

    if (bMenuTravelStatePrepared)
    {
        // The source folder remains valid through the pre-travel commit and teardown fallback.
        CurrentWorldName.Reset();
        if (UMultiplayerWorldSubSystem* Multiplayer = UMultiplayerWorldSubSystem::Get(this))
        {
            Multiplayer->SetSelectedWorldFolderName(FString());
        }
    }

    ReleaseMainWorldRuntimeMemory(false);
}

void UGameManagerSubSystem::PrepareForMenuLevelTravelRequest()
{
    if (bMenuTravelStatePrepared)
    {
        SetGamePaused(false);
        return;
    }

    // Commit while every tracked actor is still alive. EndPlay ordering is not deterministic: a
    // Static object or vehicle can be destroyed before the manager receives its own EndPlay callback,
    // so every live object is snapshotted before its owning chunk is released.
    WorldNameBeforeMenuTravel = CurrentWorldName;
    const bool bEntitySaveCompleted = SaveScene();
    CommitPlayerStateBeforeSuspend();

    bMenuTravelStatePrepared = true;
    // A failed/blocked save intentionally leaves the last committed .dat generation untouched. Do not retry
    // from actor teardown, where the snapshot is less trustworthy than it is at this point.
    bMenuTravelSaveCompleted = true;
    UE_LOG(LogTemp, Display,
        TEXT("Pre-travel runtime save finished. World=%s EntitySave=%s"),
        *WorldNameBeforeMenuTravel,
        bEntitySaveCompleted ? TEXT("success") : TEXT("preserved-previous-generation"));
    // Snapshot the live window mode right before OpenLevel so returning to MainWorld
    // never drops out of fullscreen (including macOS native fullscreen Spaces).
    bWasFullscreenBeforeMenuTravel = false;
    SavedWindowModeBeforeMenuTravel = EWindowMode::Windowed;
#if WITH_EDITOR
    if (!GIsEditor && !IsRunningCommandlet() && GEngine)
#else
    if (!IsRunningCommandlet() && GEngine)
#endif
    {
        EWindowMode::Type LiveMode = EWindowMode::Windowed;
        if (GEngine->GameViewport && GEngine->GameViewport->GetWindow().IsValid())
        {
            LiveMode = GEngine->GameViewport->GetWindow()->GetWindowMode();
        }
        else if (const UGameUserSettings* UserSettings = GEngine->GetGameUserSettings())
        {
            LiveMode = UserSettings->GetFullscreenMode();
        }
        SavedWindowModeBeforeMenuTravel = LiveMode;
        bWasFullscreenBeforeMenuTravel = (LiveMode != EWindowMode::Windowed);
        if (UGameSettings* LocalSettings = GetGameSettings())
        {
            if (bWasFullscreenBeforeMenuTravel)
            {
                LocalSettings->bFullscreen = true;
            }
            else if (LocalSettings->bFullscreen)
            {
                bWasFullscreenBeforeMenuTravel = true;
                SavedWindowModeBeforeMenuTravel = EWindowMode::WindowedFullscreen;
            }
        }
    }

    RequestPostLoadRuntimeMemoryCleanup();
    SetGamePaused(false);
}

void UGameManagerSubSystem::RestoreFullscreenAfterMenuTravelIfNeeded(const bool bClearAfterCheck)
{
#if WITH_EDITOR
    if (GIsEditor)
    {
        if (bClearAfterCheck) bWasFullscreenBeforeMenuTravel = false;
        return;
    }
#endif
    if (IsRunningCommandlet() || !GEngine || !bWasFullscreenBeforeMenuTravel)
    {
        if (bClearAfterCheck)
        {
            bWasFullscreenBeforeMenuTravel = false;
        }
        return;
    }

    if (GFrameCounter > 0
        && IsValid(GEngine->GameViewport)
        && GEngine->GameViewport->Viewport
        && GEngine->GameViewport->Viewport->GetSizeXY().X > 0
        && GEngine->GameViewport->Viewport->GetSizeXY().Y > 0
        && GEngine->GameViewport->GetWindow().IsValid())
    {
        const EWindowMode::Type LiveMode = GEngine->GameViewport->GetWindow()->GetWindowMode();
        if (LiveMode == EWindowMode::Windowed)
        {
            if (UGameSettings* LocalSettings = GetGameSettings())
            {
                LocalSettings->bFullscreen = true;
                LocalSettings->ApplyDisplayModeSettings(true);
            }
            else if (UGameUserSettings* UserSettings = GEngine->GetGameUserSettings())
            {
                const EWindowMode::Type TargetMode = (SavedWindowModeBeforeMenuTravel != EWindowMode::Windowed)
                    ? SavedWindowModeBeforeMenuTravel
                    : EWindowMode::WindowedFullscreen;
                UserSettings->SetFullscreenMode(TargetMode);
                UserSettings->ApplyResolutionSettings(false);
                UserSettings->ConfirmVideoMode();
            }
        }
    }

    if (bClearAfterCheck)
    {
        bWasFullscreenBeforeMenuTravel = false;
    }
}

void UGameManagerSubSystem::RequestWorldSelectionMenuOnNextMainWorld()
{
    bOpenWorldSelectionMenuOnNextMainWorld = true;
}

bool UGameManagerSubSystem::ConsumeWorldSelectionMenuRequest()
{
    const bool bShouldOpenWorldSelection = bOpenWorldSelectionMenuOnNextMainWorld;
    FinalizeWorldSelectionTravelState();
    return bShouldOpenWorldSelection;
}

void UGameManagerSubSystem::ClearWorldSelectionMenuRequest()
{
    FinalizeWorldSelectionTravelState();
}

void UGameManagerSubSystem::ReleaseMainWorldRuntimeMemory(bool bForceGarbageCollection)
{
    CancelGameplayAssetPreload();
    bRuntimeAssetsPreloaded = false;
    bUsingBootstrapLoadingWidget = false;
    if (GetWorld()) if (auto* Environment = GetWorld()->GetSubsystem<UWorldEnvironmentSubsystem>()) Environment->Reset();
    if (UWorldSurfaceSubsystem* Surfaces = UWorldSurfaceSubsystem::Get(this)) Surfaces->Reset();
    if (GetWorld()) if (auto* Scripts = GetWorld()->GetSubsystem<USimulationScriptSubsystem>()) Scripts->Reset();
    // GameInstance subsystems survive level travel, so every UPROPERTY reference held here can keep
    // gameplay-world actors, streamed built assets, and async-load state reachable.
    bWorldLoadCompleted = false;
    HideLoadingWidget();
    SetWorldLoading(false);
    SetGamePaused(false);

    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(SceneAutoSaveTimerHandle);
        World->GetTimerManager().ClearTimer(WorldDataSaveTimerHandle);
        World->GetTimerManager().ClearAllTimersForObject(this);
    }

    StopWorldSystems();
    DestroyTrackedRuntimeActors();
    ReleaseMaterialDefaultAsset();

    ClearPlacementGridMesh();
    ClearPlacementSilhouette();
    if (IsValid(PlacementGridComponent))
    {
        PlacementGridComponent->SetMaterial(0, nullptr);
        if (AActor* OwnerActor = PlacementGridComponent->GetOwner(); IsValid(OwnerActor))
        {
            OwnerActor->RemoveInstanceComponent(PlacementGridComponent);
        }
        PlacementGridComponent->UnregisterComponent();
        PlacementGridComponent->DestroyComponent();
        PlacementGridComponent = nullptr;
    }

    Root = nullptr;
    ConfigGameMode = nullptr;
    SessionOwner = nullptr;
    ClearTransientRuntimeReferences();
    ResetWorldRuntimeReferences();

    bManagerStarted = false;
    bRuntimeWorldStateInitialized = false;
    bWorldLoadCompleted = false;
    bSpawnedWorldEnvManager = false;
    bIsWorldLoading = false;
    bIsGamePaused = false;
    LoadingStatus = 0.0f;

    if (bForceGarbageCollection)
    {
        RequestRuntimeGarbageCollection(TEXT("ReleaseMainWorldRuntimeMemory"));
        bPendingMainWorldRuntimePurge = false;
    }
}

void UGameManagerSubSystem::DestroyTrackedRuntimeActors()
{
    APawn* CurrentPlayerPawn = UGameplayStatics::GetPlayerPawn(this, 0);

    auto DestroyActorIfValid = [CurrentPlayerPawn](AActor* Actor)
    {
        if (IsValid(Actor) && !Actor->IsActorBeingDestroyed() && Actor != CurrentPlayerPawn)
        {
            Actor->Destroy();
        }
    };

    DestroyActorIfValid(EquippedWeapon.Get());

    for (const TWeakObjectPtr<AStaticActor>& StaticReference : SpawnedStatics)
    {
        DestroyActorIfValid(StaticReference.Get());
    }
    for (const TWeakObjectPtr<AVehiclePawn>& VehicleReference : SpawnedVehicles)
    {
        AVehiclePawn* Vehicle = VehicleReference.Get();
        if (IsValid(Vehicle))
        {
            if (Vehicle->IsOccupied())
            {
                Vehicle->ExitVehicle();
            }
            DestroyActorIfValid(Vehicle);
        }
    }

    if (ACharacterController* PlayerCharacter = Cast<ACharacterController>(CurrentPlayerPawn))
    {
        PlayerCharacter->PrepareForPawnReplacement();
    }

    EquippedWeapon = nullptr;
    SpawnedStatics.Empty();
    SpawnedVehicles.Empty();
    SpawnedProps.Empty();
}

void UGameManagerSubSystem::CompactTrackedEntityReferences()
{
    const int32 RemovedStatics = SpawnedStatics.RemoveAllSwap(
        [](const TWeakObjectPtr<AStaticActor>& Reference)
        {
            const AStaticActor* Actor = Reference.Get();
            return !IsValid(Actor) || Actor->IsActorBeingDestroyed();
        },
        EAllowShrinking::No);

    const int32 RemovedVehicles = SpawnedVehicles.RemoveAllSwap(
        [](const TWeakObjectPtr<AVehiclePawn>& Reference)
        {
            const AVehiclePawn* Actor = Reference.Get();
            return !IsValid(Actor) || Actor->IsActorBeingDestroyed();
        },
        EAllowShrinking::No);

    // Avoid reallocating during normal placement churn, but release clearly excessive slack.
    if (RemovedStatics > 0 && SpawnedStatics.Max() > FMath::Max(32, SpawnedStatics.Num() * 2))
    {
        SpawnedStatics.Shrink();
    }
    if (RemovedVehicles > 0 && SpawnedVehicles.Max() > FMath::Max(16, SpawnedVehicles.Num() * 2))
    {
        SpawnedVehicles.Shrink();
    }
}

void UGameManagerSubSystem::ResetWorldRuntimeReferences()
{
    CancelGameplayAssetPreload();
    bRuntimeAssetsPreloaded = false;
    bUsingBootstrapLoadingWidget = false;
    StaticActorClass = nullptr;
    ConfigGameMode.Reset();
    SessionOwner.Reset();
    PlayerActor = nullptr;
    CurrentCamera = nullptr;
    PostProcess = nullptr;
    CurrentWorldData = nullptr;
    ActiveWorldData = nullptr;
    WorldEnvManagerActor = nullptr;
    OceanActor = nullptr;
    StreamSubSystem = nullptr;
    LoadingWidgetInstance = nullptr;
}

void UGameManagerSubSystem::RequestRuntimeGarbageCollection(const TCHAR* Reason) const
{
    if (IsGarbageCollecting())
    {
        return;
    }

    // Do not run a synchronous full GC while a menu level is still finishing its load.
    // FlushRenderingCommands + CollectGarbage can look like a hard stop around the editor/game
    // loading-progress phase when a large glTF world has just been released. Queue the purge instead.
    if (GEngine)
    {
        GEngine->ForceGarbageCollection(true);
        UE_LOG(LogTemp, Display, TEXT("[Gameplay] Runtime memory cleanup queued: %s"), Reason ? Reason : TEXT("Unknown"));
        return;
    }

    CollectGarbage(RF_NoFlags, true);
    UE_LOG(LogTemp, Display, TEXT("[Gameplay] Runtime memory cleanup completed: %s"), Reason ? Reason : TEXT("Unknown"));
}

void UGameManagerSubSystem::RequestPostLoadRuntimeMemoryCleanup()
{
    bPendingMainWorldRuntimePurge = true;
}

void UGameManagerSubSystem::HandlePostLoadMapRuntimeCleanup(UWorld* LoadedWorld)
{
    if (LoadedWorld)
    {
        // Give placed actors and the configured PlayerController their normal BeginPlay/next-tick
        // opportunity first. The second tick performs cleanup/configuration validation and the
        // client-only render-session initialization. Authority startup is owned only by GameMode::BeginPlay.
        const TWeakObjectPtr<UWorld> WeakLoadedWorld(LoadedWorld);
        LoadedWorld->GetTimerManager().SetTimerForNextTick(
            FTimerDelegate::CreateWeakLambda(this, [this, WeakLoadedWorld]()
            {
                UWorld* StrongLoadedWorld = WeakLoadedWorld.Get();
                if (!IsValid(StrongLoadedWorld) || StrongLoadedWorld != GetWorld())
                {
                    return;
                }

                RunPostLoadRuntimeMemoryCleanup();
                StrongLoadedWorld->GetTimerManager().SetTimerForNextTick(
                    FTimerDelegate::CreateWeakLambda(this, [this, WeakLoadedWorld]()
                    {
                        if (UWorld* CurrentLoadedWorld = WeakLoadedWorld.Get();
                            IsValid(CurrentLoadedWorld) && CurrentLoadedWorld == GetWorld())
                        {
                            ValidatePostLoadGameplayLifecycle(CurrentLoadedWorld);
                        }
                    }));
            }));
        return;
    }

    RunPostLoadRuntimeMemoryCleanup();
}

void UGameManagerSubSystem::ValidatePostLoadGameplayLifecycle(UWorld* LoadedWorld)
{
    check(IsInGameThread());
    if (!IsValid(LoadedWorld) || LoadedWorld != GetWorld() || !LoadedWorld->IsGameWorld())
    {
        return;
    }

    // MainWorld is UI-only. A pending return-to-menu request must never be mistaken for gameplay.
    if (bMenuTravelStatePrepared || bWorldSelectionMenuTravelInProgress
        || bOpenWorldSelectionMenuOnNextMainWorld)
    {
        return;
    }

    // A dependency preload owns this destination already. Do not adopt/spawn an environment
    // with stale class defaults or create a second client startup while its packages are pending.
    if (bGameplayAssetPreloadPending && SessionOwner.IsValid()
        && !SessionOwner->IsActorBeingDestroyed() && SessionOwner->GetWorld() == LoadedWorld)
    {
        return;
    }
    if (bManagerStarted && SessionOwner.IsValid() && SessionOwner->GetWorld() == LoadedWorld)
    {
        SpawnWorldEnvManager();
        return;
    }

    // Authority/standalone initialization belongs exclusively to the configured gameplay
    // GameMode's BeginPlay. PostLoadMap must never become a second lifecycle owner.
    if (Cast<AV3DSimulatorGameplayGameModeBase>(LoadedWorld->GetAuthGameMode()))
    {
        return;
    }

    // Clients never own GameMode. They start their render/session side from the local controller;
    // the authoritative world key is subsequently reinforced by AMultiplayerWorldStateActor.
    if (LoadedWorld->GetNetMode() == NM_Client)
    {
        if (APlayerController* PC = LoadedWorld->GetFirstPlayerController())
        {
            StartClientGameplaySession(PC);
        }
        return;
    }

    // A world that resolves to a real .v3d but does not use the gameplay GameMode classes is a
    // configuration error. Do not spawn a substitute manager actor; GameMode is now the lifecycle owner.
    FString Candidate;
    const TCHAR* WorldOption = LoadedWorld->URL.GetOption(TEXT("World="), nullptr);
    if (WorldOption && FCString::Strlen(WorldOption) > 0)
    {
        Candidate = FString(WorldOption);
    }
    if (Candidate.IsEmpty())
    {
        Candidate = CurrentWorldName;
    }
    FString Normalized;
    if (TryNormalizeWorldFolderName(Candidate, Normalized, true))
    {
        UE_LOG(LogTemp, Error,
            TEXT("Gameplay world '%s' resolved .v3d '%s' but its active GameMode is not derived from AV3DSimulatorGameplayGameModeBase. Assign SingleplayGameMode or MultiplayGameMode in World Settings / travel override."),
            *GetNameSafe(LoadedWorld), *Normalized);
    }
}

void UGameManagerSubSystem::RunPostLoadRuntimeMemoryCleanup()
{
    if (!bPendingMainWorldRuntimePurge)
    {
        return;
    }

    UWorld* CurrentWorld = GetWorld();
    const bool bNewWorldEnvManagerIsActive = (bManagerStarted || bGameplayAssetPreloadPending)
        && SessionOwner.IsValid() && !SessionOwner->IsActorBeingDestroyed()
        && SessionOwner->GetWorld() == CurrentWorld;
    if (bNewWorldEnvManagerIsActive)
    {
        // PostLoadMap runs before/around BeginPlay depending on the travel path. A deferred cleanup
        // from the previous map must never stop the streaming session just started by this world.
        bPendingMainWorldRuntimePurge = false;
        UE_LOG(LogTemp, Display,
            TEXT("[Gameplay] Deferred post-load purge skipped because the destination world manager is active: %s"),
            *GetNameSafe(CurrentWorld));
        return;
    }

    bPendingMainWorldRuntimePurge = false;

    // GameInstance subsystems survive OpenLevel. Clear only stale streaming state. If another startup
    // path already attached the subsystem to the destination world, preserving it is safer than
    // treating a persistent subsystem as old-world state.
    UWorldSceneStreamingSubsystem* GlobalStreamSubSystem = nullptr;
    if (UGameInstance* GameInstance = GetGameInstance())
    {
        GlobalStreamSubSystem = GameInstance->GetSubsystem<UWorldSceneStreamingSubsystem>();
    }
    if (GlobalStreamSubSystem && !GlobalStreamSubSystem->IsActiveForWorld(CurrentWorld))
    {
        GlobalStreamSubSystem->StopWorldStreaming();
    }

    HideLoadingWidget();
    ClearPlacementGridMesh();
    ClearPlacementSilhouette();
    ReleaseMaterialDefaultAsset();
    ClearTransientRuntimeReferences();
    ResetWorldRuntimeReferences();

    RequestRuntimeGarbageCollection(TEXT("PostLoadMapRuntimeCleanup"));
}


void UGameManagerSubSystem::InitializeWorldSystems(UWorldData* InWorldData, const FString& InWorldRoot, const FString& InInitialPlayerName)
{
    ActiveWorldData = InWorldData;
    ApplyLevelSettings();

    // Keep gameplay-owned world actors centralized here: water and streamed world actors are not rendering concerns.
    SpawnOcean();
    StartGameplayWorldStreaming(InWorldRoot, InInitialPlayerName);
}

void UGameManagerSubSystem::StopWorldSystems()
{
    ++WorldLoadGeneration;
    CancelScriptLoadCheck();
    if (UWorldObjectStreamingSubsystem* Chunks = GetWorld()
        ? GetWorld()->GetSubsystem<UWorldObjectStreamingSubsystem>() : nullptr)
    {
        Chunks->Stop();
    }
    HideLoadingWidget();

    // Stop the streaming subsystem before destroying this manager so spawned stream actors release their assets cleanly.
    if (IsValid(StreamSubSystem))
    {
        StreamSubSystem->StopWorldStreaming();
        StreamSubSystem = nullptr;
    }
    else if (UWorldSceneStreamingSubsystem* GlobalStreamSubSystem = UWorldSceneStreamingSubsystem::Get(this))
    {
        // GameInstance subsystems persist after map travel. If our cached pointer was already cleared,
        // still force-stop the global streaming subsystem so built assets cannot stay resident.
        GlobalStreamSubSystem->StopWorldStreaming();
    }

    if (IsValid(OceanActor))
    {
        OceanActor->Destroy();
        OceanActor = nullptr;
    }

    if (IsValid(WorldEnvManagerActor))
    {
        WorldEnvManagerActor->StopRendering();
        if (bSpawnedWorldEnvManager)
        {
            WorldEnvManagerActor->Destroy();
        }
        WorldEnvManagerActor = nullptr;
    }

    bSpawnedWorldEnvManager = false;
    if (GetWorld()) if (auto* Environment = GetWorld()->GetSubsystem<UWorldEnvironmentSubsystem>()) Environment->Reset();
    ActivePlayerData = nullptr;
    bCurrentLevelCheatsEnabled = false;
    ActiveWorldData = nullptr;
    SetWorldData(nullptr);
}

bool UGameManagerSubSystem::AreWorldSystemsReady() const
{
    const bool bStreamingReady = !IsValid(StreamSubSystem) || StreamSubSystem->IsInitialWorldReady();
    const bool bEntityRestoreResolved = bSavedSceneLoaded || bSavedSceneLoadFailed;
    return bStreamingReady && bEntityRestoreResolved;
}

float UGameManagerSubSystem::GetWorldSystemsLoadingStatus() const
{
    // Expose the manager-composed value rather than the raw model-stream value. The latter reaches
    // 100% before the reserved initial chunk restoration node and caused Blueprint loading bars to
    // display completion while saved actors were still pending.
    return bWorldLoadCompleted ? 1.0f : FMath::Clamp(LoadingStatus, 0.0f, 0.99f);
}

void UGameManagerSubSystem::InitializeRuntimeWorldState()
{
    if (bRuntimeWorldStateInitialized)
    {
        return;
    }
    // The subsystem survives OpenLevel, while the initial player transform is scoped to one world.
    // Reset its source/applied markers before reading the current .dat player data.
    ResetInitialPlayerTransformState();
    bRuntimeWorldStateInitialized = true;
    bWorldLoadCompleted = false;
    WorldSystemsStallStartedAt = 0.0;

    SetWorldLoading(true);
    SetLoadingStatus(FMath::Max(LoadingStatus, 0.10f));

    // Loading UI, world data, world rendering, water, and .v3d streaming now start from one owner.
    ShowLoadingWidget();
    LoadWorldData();
}

void UGameManagerSubSystem::SpawnWorldEnvManager()
{
    UWorld* World = GetWorld();
    if (!World)
    {
        return;
    }
    if (IsValid(WorldEnvManagerActor))
    {
        if (WorldEnvManagerActor->GetWorld() == World)
        {
            WorldEnvManagerActor->PrepareForWorldLoading();
            return;
        }

        // GameInstance subsystems survive map travel. Never mistake an actor that is still
        // finishing EndPlay in the source map for the destination world's environment manager.
        WorldEnvManagerActor = nullptr;
        bSpawnedWorldEnvManager = false;
    }

    FScopedSimulatorLoadCheckpoint Checkpoint(TEXT("Spawn or adopt world environment"));

    UClass* EffectiveWorldEnvManagerClass = WorldEnvManagerClass.Get();
    if (!FV3DRuntimeSafety::IsInstantiableClass(EffectiveWorldEnvManagerClass, AWorldEnvManager::StaticClass()))
    {
        EffectiveWorldEnvManagerClass = AWorldEnvManager::StaticClass();
    }

    AWorldEnvManager* AnyExistingManager = nullptr;
    for (TActorIterator<AWorldEnvManager> It(World); It; ++It)
    {
        AWorldEnvManager* ExistingWorldEnvManager = *It;
        if (!IsValid(ExistingWorldEnvManager))
        {
            continue;
        }
        if (ExistingWorldEnvManager->IsA(EffectiveWorldEnvManagerClass))
        {
            WorldEnvManagerActor = ExistingWorldEnvManager;
            bSpawnedWorldEnvManager = false;
            ExistingWorldEnvManager->PrepareForWorldLoading();
            UE_LOG(LogTemp, Display,
                TEXT("Using placed WorldEnvManager before world-data I/O. Actor=%s Class=%s"),
                *GetNameSafe(ExistingWorldEnvManager),
                *GetNameSafe(ExistingWorldEnvManager->GetClass()));
            return;
        }
        if (!IsValid(AnyExistingManager))
        {
            AnyExistingManager = ExistingWorldEnvManager;
        }
    }

    // A placed native/Blueprint environment is preferable to creating a duplicate merely because
    // the manager's configured subclass changed. Its component contract is defined by the native
    // base class and remains sufficient for the procedural fallback sky.
    if (IsValid(AnyExistingManager))
    {
        WorldEnvManagerActor = AnyExistingManager;
        bSpawnedWorldEnvManager = false;
        AnyExistingManager->PrepareForWorldLoading();
        UE_LOG(LogTemp, Warning,
            TEXT("Using placed WorldEnvManager '%s' because no placed actor matched configured class '%s'."),
            *GetNameSafe(AnyExistingManager),
            *GetNameSafe(EffectiveWorldEnvManagerClass));
        return;
    }

    FActorSpawnParameters Params;
    Params.Owner = SessionOwner.Get();
    Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
    WorldEnvManagerActor = World->SpawnActor<AWorldEnvManager>(EffectiveWorldEnvManagerClass, FTransform::Identity, Params);

    // A stale/missing Blueprint generated class must not remove the entire sky. Retry with the
    // native class, which owns all required components and needs no content asset to render.
    if (!IsValid(WorldEnvManagerActor)
        && EffectiveWorldEnvManagerClass != AWorldEnvManager::StaticClass())
    {
        UE_LOG(LogTemp, Error,
            TEXT("Configured WorldEnvManager class failed to spawn; retrying native fallback. Class=%s"),
            *GetNameSafe(EffectiveWorldEnvManagerClass));
        WorldEnvManagerActor = World->SpawnActor<AWorldEnvManager>(
            AWorldEnvManager::StaticClass(), FTransform::Identity, Params);
    }
    bSpawnedWorldEnvManager = IsValid(WorldEnvManagerActor);
    if (bSpawnedWorldEnvManager)
    {
        WorldEnvManagerActor->PrepareForWorldLoading();
        UE_LOG(LogTemp, Display,
            TEXT("WorldEnvManager spawned before world-data I/O. Actor=%s Class=%s"),
            *GetNameSafe(WorldEnvManagerActor),
            *GetNameSafe(WorldEnvManagerActor->GetClass()));
    }
    else
    {
        UE_LOG(LogTemp, Error,
            TEXT("WorldEnvManager could not be spawned; procedural sky is unavailable for this world."));
    }
}

bool UGameManagerSubSystem::CheckWorldSystemsLoaded()
{
    // Reserve the final progress node for initial chunk validation and actor restoration. Without
    // this reservation the streaming subsystem could publish 100% and hide the loading screen
    // before saved Static objects/vehicles had actually been recreated in the destination world.
    constexpr float EntityRestoreProgressStart = 0.96f;

    if (!IsValid(StreamSubSystem))
    {
        SetLoadingStatus(EntityRestoreProgressStart);
        return true;
    }

    // Readiness can start the selected-player load, so evaluate it before sampling progress. The
    // streaming subsystem counts cached, calculated, duplicate, invalid, and distance-skipped model
    // nodes. Map that complete node graph into 0..96%, leaving one truthful final restoration node.
    const bool bSystemsReady = StreamSubSystem->IsInitialWorldReady();
    const float Percent = StreamSubSystem->GetLoadingStatus();
    constexpr float RuntimeProgressStart = 0.84f;
    SetLoadingStatus(FMath::Max(
        LoadingStatus,
        FMath::Lerp(
            RuntimeProgressStart,
            EntityRestoreProgressStart,
            FMath::Clamp(Percent, 0.0f, 1.0f))));
    return bSystemsReady;
}

void UGameManagerSubSystem::LoadWorldData()
{
    check(IsInGameThread());
    const FString RequestedRoot = GetWorldRootPath();
    const TWeakObjectPtr<AActor> StartupOwner = SessionOwner;
    UModelDatabaseSubsystem* Database = GetGameInstance()
        ? GetGameInstance()->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    const TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> ArchiveReader =
        Database ? Database->GetArchiveReader() : nullptr;
    if (!ArchiveReader.IsValid())
    {
        FailWorldStartup(TEXT("World startup failed: no .v3d reader is available for project.json."));
        return;
    }
    TSet<FName> BuiltinPhysNames;
    if (const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
    {
        for (const auto& Pair : Registry->BuiltinPhysicalMaterials)
        {
            const FString Trimmed = Pair.Key.TrimStartAndEnd();
            if (!Trimmed.IsEmpty()) BuiltinPhysNames.Add(FName(*Trimmed));
        }
    }
    TWeakObjectPtr<UGameManagerSubSystem> WeakThis(this);
    const bool bQueued = FSafeFileIO::RunTrackedWorker([WeakThis, ArchiveReader, RequestedRoot, StartupOwner, BuiltinPhysNames = MoveTemp(BuiltinPhysNames)]()
    {
        FSafeJsonLimits Limits;
        Limits.MaxFileBytes = 64ll * 1024ll * 1024ll;
        Limits.bAllowBackupRecovery = false;
        FString ConfigText;
        FString ConfigError;
        FSafeJsonLoadResult Config;
        if (ArchiveReader->ReadWorldConfig(ConfigText, ConfigError))
        {
            Config = FSafeFileIO::ParseJsonText(ConfigText, TEXT(".v3d/project.json"), Limits);
        }
        else
        {
            Config.Status = ESafeFileIOStatus::ReadFailed;
            Config.Path = ArchiveReader->GetArchivePath() + TEXT("#project.json");
            Config.Error = MoveTemp(ConfigError);
        }
        FV3DProjectScripts Scripts;
        FV3DWorldSurfaceConfig SurfaceConfig;
        FString ScriptError;
        if (Config.IsSuccess())
        {
            if (!ArchiveReader->ReadProjectScripts(Scripts, ScriptError)) Config.Status = ESafeFileIOStatus::ReadFailed;
            else if (!Scripts.Parse(SurfaceConfig, ScriptError, &BuiltinPhysNames)) Config.Status = ESafeFileIOStatus::ValidationFailed;
            if (!ScriptError.IsEmpty()) Config.Error = TEXT("Project scripts: ") + ScriptError;
        }
        TMap<FString, TArray<uint8>> CompiledLuaScripts = MoveTemp(Scripts.CompiledLuaScripts);
        FSafeFileIO::DispatchTrackedGameThread(
            [WeakThis, RequestedRoot, StartupOwner, Config = MoveTemp(Config),
                SurfaceConfig = MoveTemp(SurfaceConfig),
                CompiledLuaScripts = MoveTemp(CompiledLuaScripts)]() mutable
            {
                UGameManagerSubSystem* StrongThis = WeakThis.Get();
                if (!IsValid(StrongThis) || !StrongThis->bManagerStarted
                    || !StartupOwner.IsValid() || StrongThis->SessionOwner != StartupOwner
                    || StrongThis->GetWorldRootPath() != RequestedRoot) return;

                // project.json is immutable author/world configuration. Mutable time/player state is
                // range-read from the state record in the single .dat commit log.
                TFunction<void(bool, bool, FWorldRuntimeState, FString)> ApplyLoadedState =
                    [WeakThis, RequestedRoot, StartupOwner, Config = MoveTemp(Config),
                        SurfaceConfig = MoveTemp(SurfaceConfig),
                        CompiledLuaScripts = MoveTemp(CompiledLuaScripts)](
                        const bool bStateLoaded,
                        const bool bStateMissing,
                        FWorldRuntimeState State,
                        FString StateError) mutable
                {
                    UGameManagerSubSystem* Manager = WeakThis.Get();
                    if (!IsValid(Manager) || !Manager->bManagerStarted
                        || !StartupOwner.IsValid() || Manager->SessionOwner != StartupOwner
                        || Manager->GetWorldRootPath() != RequestedRoot) return;

                    if (!Config.IsSuccess() || !Config.JsonObject.IsValid())
                    {
                        Manager->FailWorldStartup(FString::Printf(
                            TEXT("World startup failed: canonical project.json could not be read. Path=%s Reason=%s"),
                            *Config.Path, *Config.Error));
                        return;
                    }

                    FV3DSimulatorProjectConfig RuntimeProjectConfig;
                    FString ProjectConfigError;
                    if (!V3DSimulatorProjectConfig::Parse(
                            Config.JsonObject,
                            FPaths::GetCleanFilename(RequestedRoot),
                            RuntimeProjectConfig,
                            ProjectConfigError)
                        || RuntimeProjectConfig.ProjectType != EV3DSimulatorProjectType::World)
                    {
                        Manager->FailWorldStartup(FString::Printf(
                            TEXT("World startup failed: archive project.json is not a canonical World project config. Reason=%s"),
                            *ProjectConfigError));
                        return;
                    }

                    UWorldSurfaceSubsystem* Surfaces = UWorldSurfaceSubsystem::Get(Manager);
                    FString SurfaceError;
                    if (!Surfaces || !Surfaces->Configure(MoveTemp(SurfaceConfig), SurfaceError))
                    {
                        Manager->FailWorldStartup(TEXT("World surface configuration failed: ") + SurfaceError);
                        return;
                    }

                    // Refresh per-play client optimization cache cleanly before world streaming begins.
                    V3DSimulatorPaths::ResetRuntimeCache();
                    Manager->ActiveWorldData = NewObject<UWorldData>(Manager);
                    Manager->ActivePlayerData = NewObject<UPlayerData>(Manager);
                    if (!IsValid(Manager->ActiveWorldData)
                        || !IsValid(Manager->ActivePlayerData))
                    {
                        Manager->FailWorldStartup(
                            TEXT("World startup failed: runtime world state could not be allocated."));
                        return;
                    }

                    if (!UWorldData::DeserializeData(
                            Manager->ActiveWorldData, Config.JsonObject))
                    {
                        Manager->FailWorldStartup(
                            TEXT("World startup failed: canonical project.json could not be applied."));
                        return;
                    }
                    // Apply optional basic world property overrides saved from World Selection (.worldprops.json).
                    {
                        const FString WorldKey = FPaths::GetCleanFilename(RequestedRoot);
                        const FString OverridePath = FPaths::Combine(V3DSimulatorPaths::WorldsRoot(), WorldKey + TEXT(".worldprops.json"));
                        if (FPlatformFileManager::Get().GetPlatformFile().FileExists(*OverridePath))
                        {
                            const FSafeJsonLoadResult OverrideRes = FSafeFileIO::LoadJsonBlocking(OverridePath);
                            if (OverrideRes.IsSuccess() && V3DSimulatorJsonMetadata::IsSupportedVersion(OverrideRes.JsonObject))
                            {
                                const TSharedPtr<FJsonObject>& Ov = OverrideRes.JsonObject;
                                FString OvName;
                                if (Ov->TryGetStringField(TEXT("WorldName"), OvName) && !OvName.TrimStartAndEnd().IsEmpty())
                                {
                                    Manager->ActiveWorldData->WorldName = OvName.TrimStartAndEnd();
                                }
                                FString OvMode;
                                if (Ov->TryGetStringField(TEXT("WorldGameMode"), OvMode) && !OvMode.IsEmpty())
                                {
                                    Manager->ActiveWorldData->Gameplay.WorldGameMode = OvMode;
                                }
                                Ov->TryGetBoolField(TEXT("bCheatsEnabled"), Manager->ActiveWorldData->Gameplay.bCheatsEnabled);
                                Ov->TryGetBoolField(TEXT("bCreativeRagdollEnabled"), Manager->ActiveWorldData->Gameplay.bCreativeRagdollEnabled);
                                Ov->TryGetBoolField(TEXT("bAllowProjectAssets"), Manager->ActiveWorldData->bAllowProjectAssets);
                                Ov->TryGetBoolField(V3DSimulatorJsonMetadata::AllowPlayerSwitching, Manager->ActiveWorldData->bAllowPlayerSwitching);
                                FString OvDefaultChar;
                                if (Ov->TryGetStringField(V3DSimulatorJsonMetadata::DefaultPlayerCharacter, OvDefaultChar))
                                {
                                    Manager->ActiveWorldData->DefaultPlayerCharacter = OvDefaultChar.TrimStartAndEnd();
                                }
                                FString OvWorldIcon;
                                if (Ov->TryGetStringField(V3DSimulatorJsonMetadata::WorldIcon, OvWorldIcon))
                                {
                                    Manager->ActiveWorldData->WorldIcon = OvWorldIcon.TrimStartAndEnd();
                                }
                                double OvTimeSpeed = Manager->ActiveWorldData->TimeSpeed;
                                if (Ov->TryGetNumberField(TEXT("TimeSpeed"), OvTimeSpeed) && FMath::IsFinite(OvTimeSpeed))
                                {
                                    Manager->ActiveWorldData->TimeSpeed = static_cast<float>(FMath::Clamp(OvTimeSpeed, 0.0, 100.0));
                                }
                                double OvMaxHealth = Manager->ActiveWorldData->Gameplay.PlayerMaxHealth;
                                if (Ov->TryGetNumberField(TEXT("PlayerMaxHealth"), OvMaxHealth) && FMath::IsFinite(OvMaxHealth))
                                {
                                    Manager->ActiveWorldData->Gameplay.PlayerMaxHealth = static_cast<float>(FMath::Clamp(OvMaxHealth, 1.0, 100000.0));
                                }
                                double OvMassKg = Manager->ActiveWorldData->Gameplay.PlayerMassKg;
                                if (Ov->TryGetNumberField(TEXT("PlayerMassKg"), OvMassKg) && FMath::IsFinite(OvMassKg))
                                {
                                    Manager->ActiveWorldData->Gameplay.PlayerMassKg = static_cast<float>(FMath::Clamp(OvMassKg, 1.0, 10000.0));
                                }
                                double OvStrength = Manager->ActiveWorldData->Gameplay.PlayerStrength;
                                if (Ov->TryGetNumberField(TEXT("PlayerStrength"), OvStrength) && FMath::IsFinite(OvStrength))
                                {
                                    Manager->ActiveWorldData->Gameplay.PlayerStrength = static_cast<float>(FMath::Clamp(OvStrength, 0.0, 100.0));
                                }
                            }
                        }
                    }
                    if (!bStateLoaded)
                    {
                        Manager->FailWorldStartup(TEXT("World save state could not be restored: ") + StateError);
                        return;
                    }
                    if (!bStateMissing)
                    {
                        Manager->ActiveWorldData->WorldTime = State.WorldTime;
                        Manager->ActiveWorldData->Player = State.SelectedPlayer;
                        Manager->ActivePlayerData->Players = MoveTemp(State.Players);
                        if (State.bHasWeatherState)
                        {
                            Manager->ActiveWorldData->Weather.bEnabled = State.bWeatherEnabled;
                            if (!State.WeatherPreset.IsEmpty())
                            {
                                Manager->ActiveWorldData->Weather.Preset = State.WeatherPreset;
                            }
                            Manager->ActiveWorldData->Weather.Intensity = State.WeatherIntensity;
                        }
                    }
                    else
                    {
                        Manager->bPendingInitialWorldDataSave = true;
                        Manager->bPendingInitialPlayerDataSave = true;
                    }

                    Manager->SetWorldData(Manager->ActiveWorldData);
                    UWorld* ManagerWorld = Manager->GetWorld();
                    if (!ManagerWorld)
                    {
                        Manager->FailWorldStartup(TEXT("World startup failed: world became unavailable during configuration."));
                        return;
                    }
                    if (auto* Scripts = ManagerWorld->GetSubsystem<USimulationScriptSubsystem>())
                        Scripts->Configure({});
                    FString EnvironmentError;
                    UWorldEnvironmentSubsystem* EnvironmentSubsystem = ManagerWorld->GetSubsystem<UWorldEnvironmentSubsystem>();
                    if (!EnvironmentSubsystem || !EnvironmentSubsystem->Configure(Config.JsonObject, EnvironmentError))
                    {
                        Manager->FailWorldStartup(EnvironmentError);
                        return;
                    }
                    Manager->LoadPlayerData();
                    Manager->ApplyLevelSettings();
                    // Load world Lua scripts once world data & settings are applied so `system.main().awake()`
                    // runs immediately on world launch with valid WorldData/bLuaPrintToChat, while
                    // `system.main().start()` and `tick()` stay deferred until world loading finishes.
                    Manager->ActiveProjectJsonObject = Config.JsonObject;
                    if (UV3DScriptSubsystem* ScriptSub = ManagerWorld->GetSubsystem<UV3DScriptSubsystem>())
                    {
                        ScriptSub->UnloadAllWorldScripts();
                        ScriptSub->NotifyWorldLoadBegin();
                        ScriptSub->SetProjectConfigJson(Config.JsonObject);
                        if (const UWorldData* LoadedWorldData = Manager->GetWorldData())
                        {
                            ScriptSub->SetPrintToChatEnabled(LoadedWorldData->Gameplay.bLuaPrintToChat);
                        }
                        // Merge compiled Lua scripts from mounted .v3dx modules (in dependency order) before world scripts.
                        TArray<TPair<FString, TArray<uint8>>> ModuleLuaScripts;
                        if (UGameInstance* ModGI = ManagerWorld->GetGameInstance())
                        {
                            if (const UModelDatabaseSubsystem* ModDB = ModGI->GetSubsystem<UModelDatabaseSubsystem>();
                                IsValid(ModDB) && ModDB->IsReady())
                            {
                                ModDB->CollectMountedModuleLuaScripts(ModuleLuaScripts);
                            }
                        }
                        if (CompiledLuaScripts.Num() > 0 || ModuleLuaScripts.Num() > 0)
                        {
                            // Pre-register all module and world Lua scripts so require() works regardless of load order.
                            for (const auto& ModPair : ModuleLuaScripts)
                            {
                                if (!ModPair.Value.IsEmpty())
                                {
                                    ScriptSub->RegisterScriptModuleBinary(ModPair.Key, ModPair.Value);
                                }
                            }
                            for (const auto& ModPair : CompiledLuaScripts)
                            {
                                if (!ModPair.Value.IsEmpty())
                                {
                                    ScriptSub->RegisterScriptModuleBinary(ModPair.Key, ModPair.Value);
                                }
                            }
                            ScriptSub->OnChatMessage.Clear();
                            TWeakObjectPtr<UWorld> WeakScriptWorld(ManagerWorld);
                            ScriptSub->OnChatMessage.AddLambda([WeakScriptWorld](const FString& ChatMsg)
                            {
                                if (UWorld* W = WeakScriptWorld.Get())
                                {
                                    for (FConstPlayerControllerIterator It = W->GetPlayerControllerIterator(); It; ++It)
                                    {
                                        if (APlayerCharacterController* PC = Cast<APlayerCharacterController>(It->Get()); IsValid(PC))
                                        {
                                            PC->ClientSimulationCommandResult(ChatMsg);
                                        }
                                    }
                                }
                            });
                            for (const auto& ModPair : ModuleLuaScripts)
                            {
                                if (!ModPair.Value.IsEmpty())
                                {
                                    FString ScriptLoadErr;
                                    if (!ScriptSub->LoadWorldScriptBinary(FName(*ModPair.Key), ModPair.Value, ScriptLoadErr))
                                    {
                                        UE_LOG(LogTemp, Warning, TEXT("[Lua] Failed to load module script '%s': %s"),
                                            *ModPair.Key, *ScriptLoadErr);
                                    }
                                }
                            }
                            TArray<FString> ScriptKeys;
                            CompiledLuaScripts.GetKeys(ScriptKeys);
                            ScriptKeys.Sort();
                            FString MainEntryKey;
                            for (const FString& CandidateKey : ScriptKeys)
                            {
                                if (CandidateKey.Equals(TEXT("scripts/main.luac"), ESearchCase::IgnoreCase)
                                    || CandidateKey.Equals(TEXT("main"), ESearchCase::IgnoreCase)
                                    || CandidateKey.EndsWith(TEXT("/main.luac"), ESearchCase::IgnoreCase))
                                {
                                    MainEntryKey = CandidateKey;
                                    break;
                                }
                            }
                            if (!MainEntryKey.IsEmpty())
                            {
                                // All scripts are already pre-registered for require(); run only the main entry VM to avoid idle VM overhead.
                                if (const TArray<uint8>* Bytes = CompiledLuaScripts.Find(MainEntryKey); Bytes && !Bytes->IsEmpty())
                                {
                                    FString ScriptLoadErr;
                                    if (!ScriptSub->LoadWorldScriptBinary(FName(*MainEntryKey), *Bytes, ScriptLoadErr))
                                    {
                                        UE_LOG(LogTemp, Warning, TEXT("[Lua] Failed to load world script '%s': %s"),
                                            *MainEntryKey, *ScriptLoadErr);
                                    }
                                }
                            }
                            else
                            {
                                for (const FString& ScriptKey : ScriptKeys)
                                {
                                    if (const TArray<uint8>* Bytes = CompiledLuaScripts.Find(ScriptKey); Bytes && !Bytes->IsEmpty())
                                    {
                                        FString ScriptLoadErr;
                                        if (!ScriptSub->LoadWorldScriptBinary(FName(*ScriptKey), *Bytes, ScriptLoadErr))
                                        {
                                            UE_LOG(LogTemp, Warning, TEXT("[Lua] Failed to load world script '%s': %s"),
                                                *ScriptKey, *ScriptLoadErr);
                                        }
                                    }
                                }
                            }
                        }
                    }
                    Manager->SpawnWorldEnvManager();
                    if (IsValid(Manager->WorldEnvManagerActor))
                    {
                        Manager->WorldEnvManagerActor->InitializeRendering(
                            Manager->ActiveWorldData);
                    }
                    Manager->InitializeWorldSystems(
                        Manager->ActiveWorldData,
                        Manager->GetWorldRootPath(),
                        Manager->ActivePlayerId);

                    // StartGameplayWorldStreaming reports terminal startup rejection through
                    // FailWorldStartup. Do not start the next-tick poll after that failure or the
                    // loading transaction would live forever even though its overlay is hidden.
                    if (Manager->bIsWorldLoading)
                    {
                        Manager->LoadWorldAsync();
                    }
                };

                UWorldObjectStreamingSubsystem* Chunks = StrongThis->GetWorld()
                    ? StrongThis->GetWorld()->GetSubsystem<UWorldObjectStreamingSubsystem>() : nullptr;
                if (Chunks && Chunks->IsRunning())
                {
                    Chunks->LoadRuntimeStateAsync(MoveTemp(ApplyLoadedState));
                }
                else
                {
                    ApplyLoadedState(false, true, FWorldRuntimeState(),
                        TEXT("the .dat streamer is unavailable"));
                }
            });
    });
    if (!bQueued)
    {
        FailWorldStartup(
            TEXT("World startup failed: project.json cannot be read because asynchronous file I/O is shutting down."));
    }
}

void UGameManagerSubSystem::LoadPlayerData()
{
    check(IsInGameThread());
    bInitialPlayerDataLoadCompleted = false;
    if (!IsValid(ActivePlayerData)) ActivePlayerData = NewObject<UPlayerData>(this);
    if (!IsValid(ActivePlayerData))
    {
        bInitialPlayerDataLoadCompleted = true;
        return;
    }
    ActivePlayerId = TEXT("Player");
    PendingRestoreVehicleUUID.Invalidate();
    VehicleRestoreRetryCount = 0;
    const FWorldPlayerRecord* Existing = ActivePlayerData->FindPlayer(ActivePlayerId);
    if (Existing && IsFiniteWorldLocation(Existing->Location) && Existing->Location.GetAbsMax() <= 1.0e7)
    {
        PlayerLocation = Existing->Location;
        InitialPlayerLocationSource = EInitialPlayerLocationSource::EntityArchive;
        LoadedInitialPlayerRotation = Existing->Rotation.GetNormalized();
        bHasLoadedInitialPlayerRotation = IsFiniteRotation(LoadedInitialPlayerRotation);
        if (Existing->CustomJson.IsValid())
        {
            bool bWasInVehicle = false;
            FString SavedVehicleUuidStr;
            if (Existing->CustomJson->TryGetBoolField(TEXT("IsInVehicle"), bWasInVehicle)
                && bWasInVehicle
                && Existing->CustomJson->TryGetStringField(TEXT("VehicleEntityUUID"), SavedVehicleUuidStr))
            {
                FGuid ParsedUuid;
                if (FGuid::Parse(SavedVehicleUuidStr, ParsedUuid) && ParsedUuid.IsValid())
                {
                    PendingRestoreVehicleUUID = ParsedUuid;
                }
            }
        }
    }
    else
    {
        FWorldPlayerRecord& Created = ActivePlayerData->FindOrAddPlayer(ActivePlayerId);
        Created.DisplayName = ActivePlayerId;
        bPendingInitialPlayerDataSave = true;
    }
    bInitialPlayerDataLoadCompleted = true;
    // Defer initial player transform resolution on Host/Singleplayer until Static meshes & Dynamic actors finish loading.
    if (const UWorld* World = GetWorld(); !World || World->GetNetMode() == NM_Client || !bIsWorldLoading)
    {
        TryResolveInitialPlayerTransform();
    }
}

void UGameManagerSubSystem::ResetInitialPlayerTransformState()
{
    if (UWorld* RetryWorld = InitialPlayerTransformRetryWorld.Get())
    {
        RetryWorld->GetTimerManager().ClearTimer(InitialPlayerTransformRetryTimer);
    }
    InitialPlayerTransformRetryTimer.Invalidate();
    InitialPlayerTransformRetryWorld.Reset();

    InitialPlayerLocationSource = EInitialPlayerLocationSource::None;
    LoadedInitialPlayerRotation = FRotator::ZeroRotator;
    bHasLoadedInitialPlayerRotation = false;
    bInitialPlayerDataLoadCompleted = false;
    bInitialPlayerTransformResolved = false;
    bInitialPlayerTransformRetryScheduled = false;
    InitialPlayerTransformRetryCount = 0;
    bPendingInitialControlRotation = false;
    bPendingInitialWorldDataSave = false;
    bPendingInitialPlayerDataSave = false;

    // A Character may already have begun play. Keep its PlayerStart location as a provisional
    // seed, but do not finalize it until LoadPlayerData proves that no valid save supersedes it.
    AActor* RegisteredPlayer = PlayerActor.Get();
    if (IsValid(RegisteredPlayer) && RegisteredPlayer->GetWorld() != GetWorld())
    {
        PlayerActor = nullptr;
        RegisteredPlayer = nullptr;
    }
    const FVector RegisteredLocation = IsValid(RegisteredPlayer)
        ? RegisteredPlayer->GetActorLocation()
        : FVector::ZeroVector;
    PlayerLocation = IsFiniteWorldLocation(RegisteredLocation)
        ? RegisteredLocation
        : FVector::ZeroVector;
}

void UGameManagerSubSystem::ScheduleInitialPlayerTransformRetry()
{
    check(IsInGameThread());
    if (bInitialPlayerTransformRetryScheduled || bInitialPlayerTransformResolved) return;
    UWorld* World = GetWorld();
    if (!IsValid(World) || World->HasAnyFlags(RF_BeginDestroyed | RF_FinishDestroyed)) return;
    constexpr float InitialSpawnPollIntervalSeconds = 0.05f;
    bInitialPlayerTransformRetryScheduled = true;
    InitialPlayerTransformRetryWorld = World;
    TWeakObjectPtr<UGameManagerSubSystem> WeakThis(this);
    World->GetTimerManager().SetTimer(
        InitialPlayerTransformRetryTimer,
        FTimerDelegate::CreateLambda([WeakThis]()
        {
            if (UGameManagerSubSystem* StrongThis = WeakThis.Get())
            {
                StrongThis->bInitialPlayerTransformRetryScheduled = false;
                StrongThis->TryResolveInitialPlayerTransform();
            }
        }), InitialSpawnPollIntervalSeconds, false);
}

bool UGameManagerSubSystem::PrepareInitialPlayerSpawnArea(const FVector& WorldLocation)
{
    check(IsInGameThread());
    UWorld* World = GetWorld();
    if (!IsValid(World) || World->HasAnyFlags(RF_BeginDestroyed | RF_FinishDestroyed)
        || !IsFiniteWorldLocation(WorldLocation)) return false;

    bool bChunkReady = true;
    if (UWorldObjectStreamingSubsystem* Chunks = World->GetSubsystem<UWorldObjectStreamingSubsystem>())
    {
        if (!Chunks->IsRunning()) return false;
        Chunks->SetPriorityStreamingFocus(WorldLocation);
        bChunkReady = Chunks->IsAreaLoaded(WorldLocation);
    }

    UWorldSceneStreamingSubsystem* Scenes = IsValid(StreamSubSystem)
        ? StreamSubSystem.Get()
        : UWorldSceneStreamingSubsystem::Get(this);
    if (!IsValid(Scenes) || !Scenes->IsActiveForWorld(World))
    {
        return false;
    }
    Scenes->SetPriorityStreamingFocus(WorldLocation);
    return bChunkReady && Scenes->IsLocationReady(WorldLocation);
}

bool UGameManagerSubSystem::ResolveInitialGroundProbeRange(
    const FVector& DesiredLocation,
    double& OutBottomZ,
    double& OutTopZ) const
{
    if (!IsFiniteWorldLocation(DesiredLocation)) return false;
    constexpr double FallbackProbeCm = 500000.0;
    OutBottomZ = static_cast<double>(DesiredLocation.Z) - FallbackProbeCm;
    OutTopZ = static_cast<double>(DesiredLocation.Z) + FallbackProbeCm;
    UWorldSceneStreamingSubsystem* Scenes = IsValid(StreamSubSystem)
        ? StreamSubSystem.Get() : UWorldSceneStreamingSubsystem::Get(const_cast<UGameManagerSubSystem*>(this));
    double SceneBottomZ = 0.0;
    double SceneTopZ = 0.0;
    if (IsValid(Scenes) && Scenes->GetVerticalBoundsAtXY(DesiredLocation, SceneBottomZ, SceneTopZ))
    {
        constexpr double BoundsPaddingCm = 200.0;
        OutBottomZ = SceneBottomZ - BoundsPaddingCm;
        OutTopZ = SceneTopZ + BoundsPaddingCm;
    }
    if (IsValid(ActiveWorldData) && ActiveWorldData->bOcean && FMath::IsFinite(ActiveWorldData->OceanHeightCm))
    {
        OutTopZ = FMath::Max(OutTopZ, ActiveWorldData->OceanHeightCm + 200.0);
    }
    return FMath::IsFinite(OutBottomZ) && FMath::IsFinite(OutTopZ) && OutTopZ > OutBottomZ;
}

void UGameManagerSubSystem::ClearInitialPlayerSpawnFocus()
{
    check(IsInGameThread());
    if (UWorld* World = GetWorld())
    {
        if (UWorldObjectStreamingSubsystem* Chunks = World->GetSubsystem<UWorldObjectStreamingSubsystem>())
        {
            Chunks->ClearPriorityStreamingFocus();
        }
    }
    if (UWorldSceneStreamingSubsystem* Scenes = IsValid(StreamSubSystem)
            ? StreamSubSystem.Get()
            : UWorldSceneStreamingSubsystem::Get(this))
    {
        Scenes->ClearPriorityStreamingFocus();
    }
}

bool UGameManagerSubSystem::FindNearestGroundSpawnLocation(
    AActor* Player,
    const FVector& DesiredLocation,
    FVector& OutLocation) const
{
    check(IsInGameThread());
    OutLocation = DesiredLocation;
    UWorld* World = GetWorld();
    if (!IsValid(World) || World->HasAnyFlags(RF_BeginDestroyed | RF_FinishDestroyed)
        || !IsValid(Player) || !IsFiniteWorldLocation(DesiredLocation))
    {
        return false;
    }
    double BottomZ = 0.0, TopZ = 0.0;
    if (!ResolveInitialGroundProbeRange(DesiredLocation, BottomZ, TopZ)) return false;
    FCollisionQueryParams Params(SCENE_QUERY_STAT(InitialPlayerGround), true, Player);
    Params.bReturnPhysicalMaterial = false;
    Params.bFindInitialOverlaps = false;
    const FVector TraceStart(DesiredLocation.X, DesiredLocation.Y, TopZ);
    const FVector TraceEnd(DesiredLocation.X, DesiredLocation.Y, BottomZ);
    FHitResult Hit;
    FCollisionObjectQueryParams GroundObjectTypes;
    GroundObjectTypes.AddObjectTypesToQuery(ECC_WorldStatic);
    GroundObjectTypes.AddObjectTypesToQuery(ECC_WorldDynamic);
    bool bHit = World->LineTraceSingleByObjectType(Hit, TraceStart, TraceEnd, GroundObjectTypes, Params)
        && Hit.bBlockingHit && IsFiniteWorldLocation(Hit.ImpactPoint) && Hit.ImpactNormal.Z >= 0.20f;
    if (!bHit)
    {
        // Sphere sweep fallback prevents missing thin mesh seams or narrow ledges during initial ground detection.
        bHit = World->SweepSingleByObjectType(
            Hit, TraceStart, TraceEnd, FQuat::Identity, GroundObjectTypes, FCollisionShape::MakeSphere(28.0f), Params)
            && Hit.bBlockingHit && IsFiniteWorldLocation(Hit.ImpactPoint) && Hit.ImpactNormal.Z >= 0.20f;
    }
    float VerticalClearance = 2.0f;
    if (const ACharacter* Character = Cast<ACharacter>(Player))
    {
        if (const UCapsuleComponent* Capsule = Character->GetCapsuleComponent()) VerticalClearance += Capsule->GetScaledCapsuleHalfHeight();
    }
    if (bHit)
    {
        double SpawnSurfaceZ = static_cast<double>(Hit.ImpactPoint.Z);
        if (IsValid(ActiveWorldData) && ActiveWorldData->bOcean && FMath::IsFinite(ActiveWorldData->OceanHeightCm)
            && SpawnSurfaceZ < ActiveWorldData->OceanHeightCm)
        {
            SpawnSurfaceZ = ActiveWorldData->OceanHeightCm;
        }
        OutLocation = FVector(DesiredLocation.X, DesiredLocation.Y, SpawnSurfaceZ + static_cast<double>(VerticalClearance));
        return IsFiniteWorldLocation(OutLocation);
    }
    if (IsValid(ActiveWorldData) && ActiveWorldData->bOcean && FMath::IsFinite(ActiveWorldData->OceanHeightCm))
    {
        OutLocation = FVector(DesiredLocation.X, DesiredLocation.Y, ActiveWorldData->OceanHeightCm + static_cast<double>(VerticalClearance));
        return IsFiniteWorldLocation(OutLocation);
    }
    return false;
}

void UGameManagerSubSystem::TryResolveInitialPlayerTransform()
{
    AActor* RegisteredPlayer = PlayerActor.Get();
    UWorld* World = GetWorld();
    if (bInitialPlayerTransformResolved
        || !bInitialPlayerDataLoadCompleted
        || !IsValid(RegisteredPlayer))
    {
        return;
    }

    if (!World || RegisteredPlayer->GetWorld() != World)
    {
        PlayerActor = nullptr;
        return;
    }

    if (World->GetNetMode() == NM_Client)
    {
        bInitialPlayerTransformResolved = true;
        bPendingInitialControlRotation = false;
        return;
    }

    FVector ResolvedLocation = RegisteredPlayer->GetActorLocation();
    FRotator ResolvedRotation = RegisteredPlayer->GetActorRotation();
    bool bShouldRestoreSavedControlRotation = false;
    if (!IsFiniteWorldLocation(ResolvedLocation))
    {
        UE_LOG(LogTemp, Error,
            TEXT("[PlayerSpawn] Cannot seed the initial player transform from invalid Pawn location %s."),
            *ResolvedLocation.ToString());
        return;
    }
    if (!IsFiniteRotation(ResolvedRotation))
    {
        ResolvedRotation = FRotator::ZeroRotator;
    }

    if (InitialPlayerLocationSource != EInitialPlayerLocationSource::None)
    {
        ResolvedLocation = PlayerLocation;
        if (bHasLoadedInitialPlayerRotation)
        {
            ResolvedRotation = LoadedInitialPlayerRotation;
            bShouldRestoreSavedControlRotation = true;
        }
    }

    double GroundProbeBottomZ = 0.0;
    double GroundProbeTopZ = 0.0;
    const bool bHasGroundProbeRange = ResolveInitialGroundProbeRange(ResolvedLocation, GroundProbeBottomZ, GroundProbeTopZ);
    const FVector GroundProbeFocus = bHasGroundProbeRange ? FVector(ResolvedLocation.X, ResolvedLocation.Y, GroundProbeTopZ) : ResolvedLocation;
    constexpr int32 MaxStalledSpawnRetries = 160; // ~8 seconds of zero streaming progress before fallback
    const bool bSpawnAreaReady = PrepareInitialPlayerSpawnArea(GroundProbeFocus);
    if (!bSpawnAreaReady)
    {
        // Only count toward timeout when world streaming has actually stalled; large worlds
        // that are actively streaming meshes must finish loading the spawn ground cleanly.
        const float CurrentProgress = GetWorldSystemsLoadingStatus();
        if (LastInitialSpawnProgressSample < 0.0f
            || FMath::Abs(CurrentProgress - LastInitialSpawnProgressSample) > 1.0e-4f)
        {
            LastInitialSpawnProgressSample = CurrentProgress;
            InitialPlayerTransformRetryCount = 0;
        }
        if (++InitialPlayerTransformRetryCount < MaxStalledSpawnRetries)
        {
            ScheduleInitialPlayerTransformRetry();
            return;
        }
        const bool bFromSavedArchive = (InitialPlayerLocationSource == EInitialPlayerLocationSource::EntityArchive);
        UE_LOG(LogTemp, Warning,
            TEXT("[PlayerSpawn] Spawn area did not become ready after %d retries (%s); proceeding with safe fallback spawn."),
            InitialPlayerTransformRetryCount,
            bFromSavedArchive ? TEXT("saved spawn timed out") : TEXT("world streaming still in progress"));
        if (bFromSavedArchive)
        {
            const FVector FallbackStart = RegisteredPlayer->GetActorLocation();
            ResolvedLocation = IsFiniteWorldLocation(FallbackStart) ? FallbackStart : FVector(0.0, 0.0, 200.0);
            InitialPlayerLocationSource = EInitialPlayerLocationSource::None;
        }
        bPendingInitialPlayerDataSave = true;
    }
    FVector GroundedLocation = ResolvedLocation;
    if (InitialPlayerLocationSource != EInitialPlayerLocationSource::EntityArchive
        && FindNearestGroundSpawnLocation(RegisteredPlayer, ResolvedLocation, GroundedLocation))
    {
        if (bSpawnAreaReady && !PrepareInitialPlayerSpawnArea(GroundedLocation))
        {
            if (++InitialPlayerTransformRetryCount < MaxStalledSpawnRetries)
            {
                ScheduleInitialPlayerTransformRetry();
                return;
            }
        }
        ResolvedLocation = GroundedLocation;
    }

    // Apply the resolved transform for both saved spawns and fresh PlayerStart spawns. The latter
    // normally changes only Z, ensuring the capsule begins immediately above the nearest floor.
    FRotator PawnRotation = ResolvedRotation;
    if (bShouldRestoreSavedControlRotation && Cast<ACharacterController>(RegisteredPlayer))
    {
        // View pitch/roll belong to the controller, never to the upright collision capsule.
        const FVector Up = RegisteredPlayer->GetActorUpVector();
        const FVector Forward = FVector::VectorPlaneProject(ResolvedRotation.Vector(), Up).GetSafeNormal();
        PawnRotation = Forward.IsNearlyZero() ? RegisteredPlayer->GetActorRotation()
            : FRotationMatrix::MakeFromXZ(Forward, Up).Rotator();
    }
    const bool bApplied = RegisteredPlayer->SetActorLocationAndRotation(
        ResolvedLocation,
        PawnRotation,
        false,
        nullptr,
        ETeleportType::TeleportPhysics);
    if (!bApplied)
    {
        UE_LOG(LogTemp, Error,
            TEXT("[PlayerSpawn] Failed to apply the streamed/grounded initial transform to %s; "
                 "preserving its actual transform instead."),
            *GetNameSafe(RegisteredPlayer));

        const FVector ActualLocation = RegisteredPlayer->GetActorLocation();
        const FRotator ActualRotation = RegisteredPlayer->GetActorRotation();
        if (!IsFiniteWorldLocation(ActualLocation))
        {
            ScheduleInitialPlayerTransformRetry();
            return;
        }
        ResolvedLocation = ActualLocation;
        ResolvedRotation = IsFiniteRotation(ActualRotation)
            ? ActualRotation.GetNormalized()
            : FRotator::ZeroRotator;
        bShouldRestoreSavedControlRotation = false;
    }

    if (bShouldRestoreSavedControlRotation)
    {
        // Keep this pending even when the controller already exists: this function can run
        // from OnPossess, before FinishRestartPlayer performs its final PlayerStart override.
        bPendingInitialControlRotation = true;
        if (const APawn* Pawn = Cast<APawn>(RegisteredPlayer))
        {
            if (AController* Controller = Pawn->GetController())
            {
                Controller->SetControlRotation(ResolvedRotation);
            }
        }
    }

    PlayerLocation = ResolvedLocation;
    bInitialPlayerTransformResolved = true;
    bInitialPlayerTransformRetryScheduled = false;
    InitialPlayerTransformRetryCount = 0;
    LastInitialSpawnProgressSample = -1.0f;
    if (InitialPlayerTransformRetryWorld.Get() == World) World->GetTimerManager().ClearTimer(InitialPlayerTransformRetryTimer);
    InitialPlayerTransformRetryTimer.Invalidate();
    InitialPlayerTransformRetryWorld.Reset();
    ClearInitialPlayerSpawnFocus();

    if (bPendingInitialControlRotation)
    {
        World->GetTimerManager().SetTimerForNextTick(
            FTimerDelegate::CreateWeakLambda(this, [this]()
            {
                if (UWorld* CurrentWorld = GetWorld())
                {
                    ApplyPendingInitialPlayerControlRotation(
                        CurrentWorld->GetFirstPlayerController());
                }
            }));
    }

    if (IsValid(ActiveWorldData))
    {
        ActiveWorldData->PlayerLocation = ResolvedLocation;
    }
    if (IsValid(ActivePlayerData))
    {
        FWorldPlayerRecord& PlayerRecord = ActivePlayerData->FindOrAddPlayer(ActivePlayerId);
        PlayerRecord.Location = ResolvedLocation;
        PlayerRecord.Rotation = ResolvedRotation;
    }

    if (!bIsWorldLoading || World->GetNetMode() == NM_Client)
    {
        EnsurePlayerMovementUnlocked(RegisteredPlayer);
    }
    else
    {
        EnsurePlayerMovementLockedForLoading(RegisteredPlayer);
    }
    FlushPendingInitialTransformSaves();
}

void UGameManagerSubSystem::EnsurePlayerMovementUnlocked(AActor* Player)
{
    if (!IsValid(Player) || Player->IsActorBeingDestroyed()) return;
    if (UWorld* World = Player->GetWorld())
    {
        if (UStreamingMovementGateSubsystem* Gate = World->GetSubsystem<UStreamingMovementGateSubsystem>())
        {
            Gate->ForceThawActor(Player, 4.0);
        }
    }
    if (UCharacterComponent* CharComp = Player->FindComponentByClass<UCharacterComponent>())
    {
        CharComp->SetStreamingMovementSuspended(false);
    }
    if (ACharacter* Character = Cast<ACharacter>(Player))
    {
        if (USkeletalMeshComponent* Mesh = Character->GetMesh(); IsValid(Mesh))
        {
            Mesh->bPauseAnims = false;
            Mesh->bNoSkeletonUpdate = false;
        }
        if (UCharacterMovementComponent* Movement = Character->GetCharacterMovement(); IsValid(Movement))
        {
            Movement->SetActive(true);
            Movement->SetComponentTickEnabled(true);
            if (Movement->MovementMode == MOVE_None)
            {
                Movement->SetMovementMode(Movement->CurrentFloor.IsWalkableFloor() ? MOVE_Walking : MOVE_Falling);
            }
            if (Movement->Velocity.ContainsNaN())
            {
                Movement->Velocity = FVector::ZeroVector;
            }
        }
    }
    if (const APawn* Pawn = Cast<APawn>(Player))
    {
        if (APlayerCharacterController* PC = Cast<APlayerCharacterController>(Pawn->GetController()); IsValid(PC))
        {
            PC->SetGameplayInputSuppressed(false);
        }
    }
}

void UGameManagerSubSystem::EnsurePlayerMovementLockedForLoading(AActor* Player)
{
    if (!IsValid(Player) || Player->IsActorBeingDestroyed()) return;
    if (UCharacterComponent* CharComp = Player->FindComponentByClass<UCharacterComponent>())
    {
        CharComp->SetStreamingMovementSuspended(true);
    }
    if (ACharacter* Character = Cast<ACharacter>(Player))
    {
        if (UCharacterMovementComponent* Movement = Character->GetCharacterMovement(); IsValid(Movement))
        {
            Movement->StopMovementImmediately();
            Movement->SetMovementMode(MOVE_None);
            Movement->SetComponentTickEnabled(false);
        }
    }
}

UMaterialInstanceDynamic* UGameManagerSubSystem::EnsurePlacementPreviewMaterial()
{
    const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    if (!IsValid(Registry))
    {
        Registry = GetDefault<UV3DSimulatorAssetRegistry>();
    }

    // 1. Custom PlacementGuideMaterial registered in AssetRegistry (supports both HLSL shader-based
    //    wireframe materials such as /Plugin/ShaderLibrary/Wireframe.ush and bWireframe materials).
    // 2. Fallback to UE built-in WireframeMaterial (/Engine/EngineDebugMaterials/WireframeMaterial.WireframeMaterial).
    // 3. Fallback to PlacementGridMaterial / translucent only if neither is available.
    bool bUsingCustomGuideMaterial = false;
    UMaterialInterface* BaseMat = PlacementGuideMaterial.Get();
    if (!IsValid(BaseMat) && IsValid(Registry))
    {
        BaseMat = Registry->ResolvePlacementGuideMaterial();
        if (IsValid(BaseMat))
        {
            PlacementGuideMaterial = BaseMat;
        }
    }
    if (IsValid(BaseMat))
    {
        bUsingCustomGuideMaterial = true;
    }
    else
    {
        BaseMat = UMaterial::GetDefaultMaterial(MD_Surface);
        if (IsValid(BaseMat))
        {
            PlacementGuideMaterial = BaseMat;
        }
        if (!IsValid(BaseMat))
        {
            BaseMat = PlacementGridMaterial.Get();
            if (!IsValid(BaseMat) && IsValid(Registry))
            {
                BaseMat = Registry->ResolvePlacementGridMaterial();
                if (IsValid(BaseMat))
                {
                    PlacementGridMaterial = BaseMat;
                }
            }
        }
        if (!IsValid(BaseMat) && IsValid(Registry))
        {
            if (!Registry->V3DMaterials.MI_Translucent.IsNull())
            {
                BaseMat = Registry->V3DMaterials.MI_Translucent.LoadSynchronous();
            }
            if (!IsValid(BaseMat))
            {
                BaseMat = Registry->ResolveFallbackTranslucentMaterial();
            }
        }
    }

    if (!IsValid(BaseMat))
    {
        return nullptr;
    }
    if (IsValid(PlacementPreviewMaterial) && PlacementPreviewMaterial->Parent == BaseMat)
    {
        return PlacementPreviewMaterial;
    }

    PlacementPreviewMaterial = UMaterialInstanceDynamic::Create(BaseMat, this);
    // Preserve the authored custom wireframe/guide material parameters; only tint generic fallback materials.
    if (IsValid(PlacementPreviewMaterial) && !bUsingCustomGuideMaterial)
    {
        const UMaterial* BaseUMat = BaseMat->GetMaterial();
        const bool bIsWireframe = IsValid(BaseUMat) && BaseUMat->Wireframe;
        const FLinearColor GhostColor = bIsWireframe
            ? FLinearColor(0.15f, 0.92f, 1.0f, 1.0f)
            : FLinearColor(0.20f, 0.85f, 1.0f, 0.38f);
        const FLinearColor EmissiveColor(0.15f, 0.85f, 1.0f, 1.0f);
        PlacementPreviewMaterial->SetVectorParameterValue(TEXT("Color"), GhostColor);
        PlacementPreviewMaterial->SetVectorParameterValue(TEXT("BaseColor"), GhostColor);
        PlacementPreviewMaterial->SetVectorParameterValue(TEXT("baseColorFactor"), GhostColor);
        PlacementPreviewMaterial->SetVectorParameterValue(TEXT("EmissiveColor"), EmissiveColor);
        PlacementPreviewMaterial->SetVectorParameterValue(TEXT("emissiveFactor"), EmissiveColor);
        PlacementPreviewMaterial->SetScalarParameterValue(TEXT("Opacity"), 0.38f);
        PlacementPreviewMaterial->SetScalarParameterValue(TEXT("Alpha"), 0.38f);
    }
    return PlacementPreviewMaterial;
}

void UGameManagerSubSystem::FlushPendingInitialTransformSaves()
{
    if (bPendingInitialPlayerDataSave) SavePlayerData();
    else if (bPendingInitialWorldDataSave) SaveWorldData();
}

bool UGameManagerSubSystem::CaptureCurrentPlayerTransformForPersistence()
{
    if (!IsInGameThread()) return false;
    UWorld* World = GetWorld();
    if (!IsValid(World) || World->GetNetMode() == NM_Client) return false;
    // Prefer the PlayerController's currently possessed pawn (e.g. AVehiclePawn when riding)
    // over cached PlayerActor, which may still reference the hidden on-foot character pawn.
    AActor* LivePlayer = nullptr;
    if (APlayerController* PrimaryController = World->GetFirstPlayerController())
    {
        APawn* PrimaryPawn = PrimaryController->GetPawn();
        if (IsValid(PrimaryPawn) && !PrimaryPawn->IsActorBeingDestroyed() && PrimaryPawn->GetWorld() == World)
        {
            LivePlayer = PrimaryPawn;
            PlayerActor = PrimaryPawn;
        }
    }
    if (!IsValid(LivePlayer))
    {
        AActor* CachedPlayer = PlayerActor.Get();
        if (IsValid(CachedPlayer) && !CachedPlayer->IsActorBeingDestroyed() && CachedPlayer->GetWorld() == World)
        {
            LivePlayer = CachedPlayer;
        }
    }
    if (!IsValid(LivePlayer)) return false;
    const FVector LiveLocation = LivePlayer->GetActorLocation();
    const APawn* LivePawn = Cast<APawn>(LivePlayer);
    const FRotator LiveRotation = LivePawn && LivePawn->GetController()
        ? LivePawn->GetController()->GetControlRotation() : LivePlayer->GetActorRotation();
    if (!IsFiniteWorldLocation(LiveLocation)) return false;
    PlayerLocation = LiveLocation;
    if (IsValid(ActiveWorldData)) ActiveWorldData->PlayerLocation = LiveLocation;
    if (IsValid(ActivePlayerData))
    {
        FWorldPlayerRecord& PlayerRecord = ActivePlayerData->FindOrAddPlayer(ActivePlayerId);
        PlayerRecord.Location = LiveLocation;
        if (IsFiniteRotation(LiveRotation)) PlayerRecord.Rotation = LiveRotation.GetNormalized();
        if (!PlayerRecord.CustomJson.IsValid())
        {
            PlayerRecord.CustomJson = MakeShared<FJsonObject>();
        }
        const AVehiclePawn* RidingVehicle = Cast<AVehiclePawn>(LivePawn);
        FGuid RidingVehicleUuid;
        if (IsValid(RidingVehicle))
        {
            if (const UWorldObjectStreamingSubsystem* Chunks = World->GetSubsystem<UWorldObjectStreamingSubsystem>())
            {
                RidingVehicleUuid = Chunks->GetEntityUUID(const_cast<AVehiclePawn*>(RidingVehicle));
            }
        }
        if (IsValid(RidingVehicle) && RidingVehicleUuid.IsValid())
        {
            PlayerRecord.CustomJson->SetBoolField(TEXT("IsInVehicle"), true);
            PlayerRecord.CustomJson->SetStringField(
                TEXT("VehicleEntityUUID"),
                RidingVehicleUuid.ToString(EGuidFormats::DigitsWithHyphensLower));
        }
        else if (PendingRestoreVehicleUUID.IsValid())
        {
            // Preserve pending vehicle boarding state while the saved vehicle finishes streaming in.
            PlayerRecord.CustomJson->SetBoolField(TEXT("IsInVehicle"), true);
            PlayerRecord.CustomJson->SetStringField(
                TEXT("VehicleEntityUUID"),
                PendingRestoreVehicleUUID.ToString(EGuidFormats::DigitsWithHyphensLower));
        }
        else
        {
            PlayerRecord.CustomJson->SetBoolField(TEXT("IsInVehicle"), false);
            PlayerRecord.CustomJson->SetStringField(TEXT("VehicleEntityUUID"), FString());
        }
    }
    return true;
}

FWorldRuntimeState UGameManagerSubSystem::BuildRuntimeStateSnapshot() const
{
    FWorldRuntimeState Snapshot;
    Snapshot.WorldTime = ActiveWorldData->WorldTime;
    Snapshot.SelectedPlayer = FPaths::GetCleanFilename(ActiveWorldData->Player);
    Snapshot.Players = ActivePlayerData->Players;
    if (UGameInstance* GI = GetGameInstance())
    {
        if (const UWeatherSubsystem* Weather = GI->GetSubsystem<UWeatherSubsystem>())
        {
            Snapshot.bHasWeatherState = true;
            Snapshot.bWeatherEnabled = Weather->IsWeatherActive();
            Snapshot.WeatherPreset = Weather->GetCurrentWeatherPreset();
            Snapshot.WeatherIntensity = Weather->GetCurrentWeatherIntensity();
        }
    }
    return Snapshot;
}

bool UGameManagerSubSystem::SaveWorldData()
{
    check(IsInGameThread());
    if (const UWorld* World = GetWorld(); World && World->GetNetMode() == NM_Client) return false;
    if (!bInitialPlayerTransformResolved || !bInitialPlayerDataLoadCompleted) return false;
    if (!IsValid(ActiveWorldData) || !IsValid(ActivePlayerData) || !FMath::IsFinite(ActiveWorldData->WorldTime)) return false;
    UWorldObjectStreamingSubsystem* Chunks = GetWorld()
        ? GetWorld()->GetSubsystem<UWorldObjectStreamingSubsystem>() : nullptr;
    if (!Chunks || !Chunks->IsRunning()) return false;
    const bool bQueued = Chunks->SaveRuntimeStateAsync(BuildRuntimeStateSnapshot(), [](FSafeFileWriteResult Result)
    {
        if (!Result.IsSuccess() && Result.Status != ESafeFileIOStatus::ShuttingDown
            && Result.Status != ESafeFileIOStatus::Superseded)
            UE_LOG(LogTemp, Error, TEXT(".dat transactional save failed. Path=%s Reason=%s"), *Result.Path, *Result.Error);
    });
    if (bQueued) bPendingInitialWorldDataSave = false;
    return bQueued;
}

bool UGameManagerSubSystem::SavePlayerData()
{
    check(IsInGameThread());
    if (const UWorld* World = GetWorld(); World && World->GetNetMode() == NM_Client) return false;
    if (!IsValid(ActivePlayerData) || !bInitialPlayerTransformResolved || !bInitialPlayerDataLoadCompleted) return false;

    // A newly possessed pawn can have a valid location before the cached transform is initialized.
    CaptureCurrentPlayerTransformForPersistence();
    if (!IsFiniteWorldLocation(PlayerLocation)) return false;
    FWorldPlayerRecord& PlayerRecord = ActivePlayerData->FindOrAddPlayer(ActivePlayerId);
    PlayerRecord.Location = PlayerLocation;
    SyncSurvivalInventoryToPlayerData();
    const bool bQueued = SaveWorldData();
    if (bQueued) bPendingInitialPlayerDataSave = false;
    return bQueued;
}

void UGameManagerSubSystem::SetSelectedPlayerForRuntime(const FString& PlayerId)
{
    if (!IsValid(ActiveWorldData))
    {
        return;
    }

    FString SafeName = FPaths::GetCleanFilename(PlayerId);
    SafeName.TrimStartAndEndInline();
    if (SafeName.Contains(TEXT("..")) || SafeName.Contains(TEXT("/")) || SafeName.Contains(TEXT("\\")))
    {
        UE_LOG(LogTemp, Warning,
            TEXT("Rejected unsafe selected-player name: %s"),
            *PlayerId);
        return;
    }

    ActiveWorldData->Player = SafeName;
    ActivePlayerId = TEXT("Player"); // Avatar choice is not the save identity.
    if (IsValid(ActivePlayerData))
    {
        ActivePlayerData->FindOrAddPlayer(ActivePlayerId);
    }
    SaveWorldData();
}

bool UGameManagerSubSystem::ValidateResolvedGameMode() const
{
    const UWorld* World = GetWorld();
    if (!IsValid(World)) return false;
    const AWorldSettings* WorldSettings = World->GetWorldSettings();
    UClass* MapGameModeClass = IsValid(WorldSettings) ? WorldSettings->DefaultGameMode.Get() : nullptr;
    const FString MapGameModePath = IsValid(MapGameModeClass) ? MapGameModeClass->GetPathName() : FString();
    if (World->GetNetMode() == NM_Client) return true;
    if (!IsValid(MapGameModeClass))
    {
        UE_LOG(LogTemp, Error, TEXT("[WorldSettings] Gameplay map %s has no explicit GameMode Override. Set it in World Settings; project/AssetRegistry fallbacks are intentionally not used."), *World->GetMapName());
        return false;
    }
    if (!MapGameModeClass->IsChildOf(AV3DSimulatorGameplayGameModeBase::StaticClass()))
    {
        UE_LOG(LogTemp, Error, TEXT("[WorldSettings] Gameplay map %s has an invalid GameMode Override: %s. It must derive from AV3DSimulatorGameplayGameModeBase."), *World->GetMapName(), *MapGameModePath);
        return false;
    }
    const AGameModeBase* ActiveGameMode = World->GetAuthGameMode();
    if (!IsValid(ActiveGameMode)) return false;
    UClass* ActiveGameModeClass = ActiveGameMode->GetClass();
    const FString ActiveGameModePath = IsValid(ActiveGameModeClass) ? ActiveGameModeClass->GetPathName() : FString(TEXT("<invalid>"));
    if (!ActiveGameModePath.Equals(MapGameModePath, ESearchCase::CaseSensitive))
    {
        UE_LOG(LogTemp, Error, TEXT("[WorldSettings] Active GameMode does not match the destination map's World Settings. Map=%s Expected=%s Active=%s"), *World->GetMapName(), *MapGameModePath, *ActiveGameModePath);
        return false;
    }
    return true;
}

void UGameManagerSubSystem::ApplyLevelSettings()
{
    ApplyGameplaySettings();

    if (UGameInstance* GameInstance = GetGameInstance())
    {
        if (UWeatherSubsystem* Weather = GameInstance->GetSubsystem<UWeatherSubsystem>())
        {
            Weather->ConfigureWeatherAssets(RainWeatherActorClass, WeatherSurfaceDecalMaterial);
            Weather->SetWeatherCamera(CurrentCamera.Get());
            Weather->ConfigureFromWorldData(ActiveWorldData);
        }
    }
}

void UGameManagerSubSystem::ApplyGameplaySettings()
{
    bCurrentLevelCheatsEnabled = IsValid(ActiveWorldData) && ActiveWorldData->Gameplay.bCheatsEnabled;
    bCreativeRagdollEnabled = IsValid(ActiveWorldData) ? ActiveWorldData->Gameplay.bCreativeRagdollEnabled : true;
    AMultiplayerWorldStateActor::UpdateCreativeRagdollEnabledForWorld(GetWorld(), bCreativeRagdollEnabled);

    // UGameManagerSubSystem survives OpenLevel. Resolve the mode from a clean per-map baseline on
    // every world load; otherwise an unrecognized key can leave the previous world's mode active.
    const EPlayMode ConfiguredDefault = PlayMode;
    const FString RuntimeModeKey = IsValid(ActiveWorldData)
        ? ActiveWorldData->Gameplay.WorldGameMode
        : FString();
    bool bRecognizedModeKey = false;
    PlayMode = ResolveRuntimePlayModeKey(RuntimeModeKey, ConfiguredDefault, bRecognizedModeKey);

    if (!bRecognizedModeKey)
    {
        UE_LOG(LogTemp, Warning,
            TEXT("[RuntimePlayMode] Unknown Runtime Play Mode Key '%s' in project.json. Using GameplayGameMode default '%s'."),
            *RuntimeModeKey,
            ConfiguredDefault == EPlayMode::Creator ? TEXT("Creator") : TEXT("RealLife"));
    }

    UE_LOG(LogTemp, Display,
        TEXT("[RuntimePlayMode] Runtime play mode resolved. Key=%s Active=%s"),
        RuntimeModeKey.IsEmpty() ? TEXT("<default>") : *RuntimeModeKey,
        PlayMode == EPlayMode::Creator ? TEXT("Creator") : TEXT("RealLife"));

    if (bCurrentLevelCheatsEnabled)
    {
        if (APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr)
        {
            PC->EnableCheats();
        }
    }
}

void UGameManagerSubSystem::SaveWorldDataDelayed()
{
    UWorld* World = GetWorld();
    if (World && World->GetNetMode() == NM_Client)
    {
        return;
    }

    SavePlayerData();

    if (!World || !bManagerStarted)
    {
        return;
    }

    // Bind the timer to this UObject instead of capturing raw this in a lambda.
    // ClearAllTimersForObject(this) can now reliably cancel the save loop during PIE shutdown.
    World->GetTimerManager().SetTimer(
        WorldDataSaveTimerHandle,
        this,
        &UGameManagerSubSystem::SaveWorldDataDelayed,
        10.0f,
        false);
}

void UGameManagerSubSystem::CancelScriptLoadCheck()
{
    if (UWorld* TimerWorld = ScriptLoadTimerWorld.Get())
        TimerWorld->GetTimerManager().ClearTimer(ScriptWorldLoadCompleteTimerHandle);
    ScriptWorldLoadCompleteTimerHandle.Invalidate();
    ScriptLoadTimerWorld.Reset();
    StablePlayableFrames = 0;
    ScriptLoadCheckStartedAt = 0.0;
}

bool UGameManagerSubSystem::IsScriptWorldPlayable(UWorld* World) const
{
    if (!IsValid(World) || !bManagerStarted) return false;
    // LoadWorldAsync() has already completed Static/Dynamic/Player phases and called SetWorldLoading(false).
    // Do not re-gate on background chunk/LOD streaming flags or transient input-recovery timers, which
    // otherwise reset StablePlayableFrames indefinitely when the player moves or distant meshes stream.
    if (bIsWorldLoading || !bWorldLoadCompleted || bSavedSceneLoadInProgress || bGameplayAssetPreloadPending)
    {
        return false;
    }
    const ENetMode Mode = World->GetNetMode();
    if (Mode != NM_DedicatedServer)
    {
        if (FV3DSimulatorModule::IsLoadingScreenPlaying()
            || (IsValid(LoadingWidgetInstance.Get()) && LoadingWidgetInstance->IsInViewport() && LoadingWidgetInstance->IsVisible())
            || ULoadingHUDWidget::IsAnyVisibleInWorld(World))
        {
            return false;
        }
        const UMultiplayerWorldSubSystem* MP = UMultiplayerWorldSubSystem::Get(World);
        if (IsValid(MP) && MP->CanCancelConnection()) return false;
    }
    return true;
}

void UGameManagerSubSystem::CheckScriptLoadComplete(TWeakObjectPtr<UWorld> ExpectedWorld, uint64 ExpectedGeneration)
{
    UWorld* World = ExpectedWorld.Get();
    if (!World || World != GetWorld() || ExpectedGeneration != WorldLoadGeneration
        || !bManagerStarted || !bWorldLoadCompleted || bIsWorldLoading) return;

    const bool bPlayable = IsScriptWorldPlayable(World);
    if (LastPlayableFrame != GFrameCounter)
    {
        LastPlayableFrame = GFrameCounter;
        StablePlayableFrames = bPlayable ? (StablePlayableFrames + 1) : 0;
    }

    const bool bTimedOut = ScriptLoadCheckStartedAt > 0.0
        && (FPlatformTime::Seconds() - ScriptLoadCheckStartedAt) >= 2.0
        && !FV3DSimulatorModule::IsLoadingScreenPlaying()
        && !ULoadingHUDWidget::IsAnyVisibleInWorld(World);

    if (StablePlayableFrames < 2 && !bTimedOut)
    {
        ScriptWorldLoadCompleteTimerHandle = World->GetTimerManager().SetTimerForNextTick(
            FTimerDelegate::CreateUObject(this, &UGameManagerSubSystem::CheckScriptLoadComplete,
                ExpectedWorld, ExpectedGeneration));
        return;
    }
    ScriptWorldLoadCompleteTimerHandle.Invalidate();
    ScriptLoadTimerWorld.Reset();
    ScriptLoadCheckStartedAt = 0.0;
    if (UV3DScriptSubsystem* Scripts = World->GetSubsystem<UV3DScriptSubsystem>(); IsValid(Scripts))
    {
        Scripts->NotifyWorldLoadComplete();
    }
}

void UGameManagerSubSystem::LoadWorldAsync()
{
    // An already-queued next-tick callback can outlive a terminal startup failure or travel.
    if (bWorldLoadCompleted || !bManagerStarted || !bIsWorldLoading)
    {
        return;
    }

    if (IsValid(StreamSubSystem) && StreamSubSystem->HasStartupFailed())
    {
        FailWorldStartup(TEXT("World scene streaming reported a terminal startup failure. See the preceding loading diagnostic."));
        return;
    }
    if (UWorldObjectStreamingSubsystem* Chunks = GetWorld()
        ? GetWorld()->GetSubsystem<UWorldObjectStreamingSubsystem>() : nullptr)
    {
        if (!Chunks->GetInitialLoadFailure().IsEmpty())
        {
            bSavedSceneLoadFailed = true;
            bSavedSceneLoadInProgress = false;
            FailWorldStartup(Chunks->GetInitialLoadFailure());
            return;
        }
    }

    const double Now = FPlatformTime::Seconds();
    if (Now >= NextWorldLoadDiagnosticAt)
    {
        NextWorldLoadDiagnosticAt = Now + 5.0;
        const UWorldObjectStreamingSubsystem* Chunks = GetWorld()
            ? GetWorld()->GetSubsystem<UWorldObjectStreamingSubsystem>() : nullptr;
        UE_LOG(LogTemp, Display, TEXT("[WorldLoading] %.1f%% | %s | %s | saved=%d failed=%d"),
            LoadingStatus * 100.0f,
            IsValid(StreamSubSystem) ? *StreamSubSystem->DescribeStartupWait() : TEXT("Scenes unavailable"),
            Chunks ? *Chunks->DescribeLoadingState() : TEXT("Chunks unavailable"),
            bSavedSceneLoaded, bSavedSceneLoadFailed);
    }

    UWorld* World = GetWorld();
    const bool bIsHostOrSingleplayer = (!World || World->GetNetMode() != NM_Client);
    UWorldObjectStreamingSubsystem* Chunks = World ? World->GetSubsystem<UWorldObjectStreamingSubsystem>() : nullptr;

    // Keep player frozen on Host/Singleplayer throughout all loading phases.
    if (bIsHostOrSingleplayer && IsValid(PlayerActor.Get()))
    {
        EnsurePlayerMovementLockedForLoading(PlayerActor.Get());
    }

    // Phase 1: Static Meshes must finish loading first so ground collision exists.
    const bool bStaticReady = !IsValid(StreamSubSystem) || StreamSubSystem->AreInitialModelsReady();
    if (!bStaticReady)
    {
        const float StaticPct = IsValid(StreamSubSystem) ? FMath::Clamp(StreamSubSystem->GetLoadingStatus(), 0.0f, 1.0f) : 1.0f;
        SetLoadingStatus(FMath::Max(LoadingStatus, FMath::Lerp(0.10f, 0.75f, StaticPct)));
        if (World)
        {
            World->GetTimerManager().SetTimerForNextTick(this, &UGameManagerSubSystem::LoadWorldAsync);
        }
        return;
    }

    // Phase 2: Static meshes are ready -> allow DynamicActor & Vehicle spawning and wait for initial chunks.
    if (Chunks && Chunks->IsRunning() && !Chunks->AreDynamicSpawnsAllowed())
    {
        Chunks->SetDynamicSpawnsAllowed(true);
    }
    if (!bSavedSceneLoaded && !bSavedSceneLoadInProgress && !bSavedSceneLoadFailed)
    {
        LoadSavedScene();
    }
    if (!bIsWorldLoading) return; // A synchronous failure must not be overwritten with 100%.

    const bool bDynamicReady = (bSavedSceneLoaded || bSavedSceneLoadFailed)
        && (!Chunks || !Chunks->IsRunning() || Chunks->IsInitialAreaReady());
    if (!bDynamicReady)
    {
        SetLoadingStatus(FMath::Max(LoadingStatus, 0.84f));
        if (World)
        {
            World->GetTimerManager().SetTimerForNextTick(this, &UGameManagerSubSystem::LoadWorldAsync);
        }
        return;
    }

    // Phase 3: Static + Dynamic are both ready -> load Player character and resolve grounded spawn transform.
    if (IsValid(StreamSubSystem) && !StreamSubSystem->IsInitialPlayerLoadAllowed())
    {
        StreamSubSystem->SetAllowInitialPlayerLoad(true);
    }
    const bool bDedicated = World && World->GetNetMode() == NM_DedicatedServer;
    if (!bDedicated && !bInitialPlayerTransformResolved && bInitialPlayerDataLoadCompleted)
    {
        TryResolveInitialPlayerTransform();
    }

    bool bSpawnLocationReady = true;
    if (bInitialPlayerTransformResolved && IsValid(StreamSubSystem) && IsValid(PlayerActor.Get()))
    {
        const FVector SpawnLoc = PlayerActor->GetActorLocation();
        bSpawnLocationReady = StreamSubSystem->IsLocationReady(SpawnLoc);
        if (!bSpawnLocationReady)
        {
            StreamSubSystem->SetPriorityStreamingFocus(SpawnLoc);
        }
        else
        {
            StreamSubSystem->ClearPriorityStreamingFocus();
        }
    }
    const float ProgressBeforePhase3 = LoadingStatus;
    bool bPlayerPhaseReady = CheckWorldSystemsLoaded()
        && (bInitialPlayerTransformResolved || !bIsHostOrSingleplayer || bDedicated)
        && bSpawnLocationReady;
    if (!bPlayerPhaseReady)
    {
        // Reset stall timer whenever streaming progress is still advancing so large worlds never
        // exit the loading screen prematurely while meshes/characters are still loading.
        if (WorldSystemsStallStartedAt <= 0.0 || FMath::Abs(LoadingStatus - ProgressBeforePhase3) > 1.0e-4f)
        {
            WorldSystemsStallStartedAt = Now;
        }
        else if (Now - WorldSystemsStallStartedAt >= 30.0)
        {
            UE_LOG(LogTemp, Warning,
                TEXT("[WorldLoading] Player load phase stalled at %.1f%% for 30s with no progress; entering world. %s | %s"),
                LoadingStatus * 100.0f,
                IsValid(StreamSubSystem) ? *StreamSubSystem->DescribeStartupWait() : TEXT("Scenes unavailable"),
                Chunks ? *Chunks->DescribeLoadingState() : TEXT("Chunks unavailable"));
            WorldSystemsStallStartedAt = 0.0;
            bPlayerPhaseReady = true;
        }
    }
    else
    {
        WorldSystemsStallStartedAt = 0.0;
    }

    if (!bPlayerPhaseReady)
    {
        SetLoadingStatus(FMath::Max(LoadingStatus, 0.95f));
        if (World)
        {
            World->GetTimerManager().SetTimerForNextTick(this, &UGameManagerSubSystem::LoadWorldAsync);
        }
        return;
    }

    // All phases complete (Static -> Dynamic -> Player): resume simulation on Host/Singleplayer.
    bWorldLoadCompleted = true;
    SetLoadingStatus(1.0f);
    if (Chunks && bIsHostOrSingleplayer)
    {
        Chunks->SetLoadingSimulationSuspended(false);
    }
    if (PendingRestoreVehicleUUID.IsValid())
    {
        TryRestorePlayerVehicleBoarding();
    }
    // SetWorldLoading(false) removes the loading overlay, applies gameplay input, and unlocks player
    // movement. Wait for 3 distinct rendered frames (GFrameCounter advancing) in a verified playable
    // state (loading screen completely dismissed, streaming & chunks ready, gameplay input active,
    // player movement unlocked) before firing Lua start() / system.main().start().
    const uint64 ExpectedGeneration = WorldLoadGeneration;
    SetWorldLoading(false);
    // UI callbacks can initiate another load or travel synchronously.
    if (!IsValid(World) || GetWorld() != World || ExpectedGeneration != WorldLoadGeneration
        || !bManagerStarted || !bWorldLoadCompleted || bIsWorldLoading) return;

    CancelScriptLoadCheck();
    ScriptLoadTimerWorld = World;
    LastPlayableFrame = GFrameCounter;
    ScriptLoadCheckStartedAt = FPlatformTime::Seconds();
    ScriptWorldLoadCompleteTimerHandle = World->GetTimerManager().SetTimerForNextTick(
        FTimerDelegate::CreateUObject(this, &UGameManagerSubSystem::CheckScriptLoadComplete,
            ScriptLoadTimerWorld, ExpectedGeneration));
    if (bIsHostOrSingleplayer)
    {
        SaveWorldDataDelayed();
    }
}

FString UGameManagerSubSystem::GetRuntimeProjectJsonString() const
{
    if (!ActiveProjectJsonObject.IsValid())
    {
        return FString();
    }
    FString Out;
    const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
    FJsonSerializer::Serialize(ActiveProjectJsonObject.ToSharedRef(), Writer);
    return Out;
}

bool UGameManagerSubSystem::ApplyRuntimeProjectConfig(const TSharedPtr<FJsonObject>& ProjectJson, FString& OutError)
{
    if (!ProjectJson.IsValid())
    {
        OutError = TEXT("Invalid project.json object.");
        return false;
    }

    ActiveProjectJsonObject = ProjectJson;

    UWorldData* Data = IsValid(ActiveWorldData) ? ActiveWorldData.Get() : CurrentWorldData.Get();
    if (IsValid(Data))
    {
        if (!UWorldData::DeserializeData(Data, ProjectJson))
        {
            OutError = TEXT("Failed to apply project.json to runtime WorldData.");
            return false;
        }
    }

    UWorld* World = GetWorld();
    if (IsValid(World))
    {
        if (UWorldEnvironmentSubsystem* EnvSub = World->GetSubsystem<UWorldEnvironmentSubsystem>())
        {
            FString EnvErr;
            if (!EnvSub->Configure(ProjectJson, EnvErr))
            {
                OutError = EnvErr;
                return false;
            }
        }
        if (UV3DScriptSubsystem* ScriptSub = World->GetSubsystem<UV3DScriptSubsystem>())
        {
            ScriptSub->SetProjectConfigJson(ProjectJson);
            if (IsValid(Data))
            {
                ScriptSub->SetPrintToChatEnabled(Data->Gameplay.bLuaPrintToChat);
            }
        }
    }

    ApplyLevelSettings();
    ApplyGameplaySettings();
    return true;
}

bool UGameManagerSubSystem::SetWorldTimeSeconds(const double Seconds)
{
    if (!IsInGameThread() || !IsValid(ActiveWorldData) || !FMath::IsFinite(Seconds))
    {
        return false;
    }
    if (const UWorld* World = GetWorld(); World && World->GetNetMode() == NM_Client)
    {
        return false;
    }

    // Keep astronomical/sky calculations in a numerically useful range even if a malformed console
    // or future chat command supplies an extreme double. WorldTime is stored as float.
    constexpr double MaxSafeWorldTimeSeconds = 1.0e12;
    ActiveWorldData->WorldTime = static_cast<float>(FMath::Clamp(Seconds, 0.0, MaxSafeWorldTimeSeconds));
    return true;
}

bool UGameManagerSubSystem::AddWorldTimeSeconds(const double DeltaSeconds)
{
    if (!IsValid(ActiveWorldData) || !FMath::IsFinite(DeltaSeconds))
    {
        return false;
    }
    return SetWorldTimeSeconds(static_cast<double>(ActiveWorldData->WorldTime) + DeltaSeconds);
}

bool UGameManagerSubSystem::SetWorldDay(const double DayNumber)
{
    if (!IsValid(ActiveWorldData) || !FMath::IsFinite(DayNumber) || DayNumber < 0.0)
    {
        return false;
    }

    const double SecondsPerDay = FMath::Max(1.0, static_cast<double>(ActiveWorldData->OneDayTime));
    const double CurrentSeconds = FMath::Max(0.0, static_cast<double>(ActiveWorldData->WorldTime));
    const double TimeOfDay = FMath::Fmod(CurrentSeconds, SecondsPerDay);
    return SetWorldTimeSeconds(DayNumber * SecondsPerDay + TimeOfDay);
}

void UGameManagerSubSystem::UpdateWorldTime(float DeltaSeconds)
{
    if (!IsValid(ActiveWorldData) || bIsWorldLoading)
    {
        return;
    }

    if (const UWorld* World = GetWorld())
    {
        if (World->GetNetMode() == NM_Client)
        {
            return;
        }
    }

    if (!FMath::IsFinite(DeltaSeconds) || !FMath::IsFinite(ActiveWorldData->TimeSpeed))
    {
        return;
    }

    constexpr double MaxSafeWorldTimeSeconds = 1.0e12;
    const double AdvancedTime = static_cast<double>(ActiveWorldData->WorldTime) +
        static_cast<double>(DeltaSeconds) * static_cast<double>(ActiveWorldData->TimeSpeed);
    ActiveWorldData->WorldTime = static_cast<float>(FMath::Clamp(AdvancedTime, 0.0, MaxSafeWorldTimeSeconds));

    // Player transforms live only in WorldName.dat. Keep the in-memory mirrors current so the
    // next periodic binary save has an immutable validated snapshot.
    if (!bInitialPlayerTransformResolved) return;
    const FVector CurrentLocation = GetPlayerLocation();
    ActiveWorldData->PlayerLocation = CurrentLocation;
    if (IsValid(ActivePlayerData))
    {
        FWorldPlayerRecord& PlayerRecord = ActivePlayerData->FindOrAddPlayer(ActivePlayerId);
        PlayerRecord.Location = CurrentLocation;
        if (const AActor* Player = PlayerActor.Get())
        {
            const APawn* Pawn = Cast<APawn>(Player);
            PlayerRecord.Rotation = Pawn && Pawn->GetController()
                ? Pawn->GetController()->GetControlRotation() : Player->GetActorRotation();
        }
    }
}

bool UGameManagerSubSystem::HasLoadingWidget() const
{
    return IsValid(LoadingWidgetInstance.Get());
}

void UGameManagerSubSystem::SetLoadingWidget(UUserWidget* InWidget)
{
    if (LoadingWidgetInstance == InWidget)
    {
        return;
    }
    if (IsValid(LoadingWidgetInstance.Get()))
    {
        LoadingWidgetInstance->SetVisibility(ESlateVisibility::Collapsed);
        LoadingWidgetInstance->RemoveFromParent();
    }
    LoadingWidgetInstance = InWidget;
    bUsingBootstrapLoadingWidget = false;
    if (IsValid(LoadingWidgetInstance.Get()))
    {
        LoadingWidgetInstance->SetVisibility(bIsWorldLoading
            ? ESlateVisibility::Visible
            : ESlateVisibility::Collapsed);
    }
}

void UGameManagerSubSystem::ShowLoadingWidget(const bool bUseNativeBootstrap)
{
    UV3DSimulatorAssetRegistry* Registry = bUseNativeBootstrap ? nullptr
        : UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    UClass* PreferredClass = IsValid(Registry) ? Registry->LoadingWidgetClass.Get() : nullptr;
    if (bUsingBootstrapLoadingWidget && !bUseNativeBootstrap
        && FV3DRuntimeSafety::IsInstantiableClass(PreferredClass, ULoadingHUDWidget::StaticClass())
        && IsValid(LoadingWidgetInstance.Get()) && LoadingWidgetInstance->GetClass() != PreferredClass)
    {
        SetLoadingWidget(nullptr);
    }
    if (IsValid(LoadingWidgetInstance.Get()) && !LoadingWidgetInstance->IsA<ULoadingHUDWidget>())
    {
        LoadingWidgetInstance->RemoveFromParent();
        LoadingWidgetInstance = nullptr;
    }
    if (!IsValid(LoadingWidgetInstance.Get()))
    {
        APlayerController* PlayerController = UGameplayStatics::GetPlayerController(this, 0);
        if (IsValid(PlayerController) && PlayerController->IsLocalController())
        {
            UClass* WidgetClass = PreferredClass;
            if (!FV3DRuntimeSafety::IsInstantiableClass(WidgetClass, ULoadingHUDWidget::StaticClass()))
            {
                WidgetClass = ULoadingHUDWidget::StaticClass();
            }
            ULoadingHUDWidget* Widget = CreateWidget<ULoadingHUDWidget>(PlayerController, WidgetClass);
            if (IsValid(Widget))
            {
                Widget->AddToPlayerScreen(100);
                SetLoadingWidget(Widget);
                bUsingBootstrapLoadingWidget = bUseNativeBootstrap;
            }
        }
    }

    if (IsValid(LoadingWidgetInstance.Get()))
    {
        LoadingWidgetInstance->SetVisibility(ESlateVisibility::Visible);
        if (!LoadingWidgetInstance->IsInViewport())
        {
            LoadingWidgetInstance->AddToPlayerScreen(100);
        }
    }

    if (APlayerCharacterController* PlayerController =
            Cast<APlayerCharacterController>(UGameplayStatics::GetPlayerController(this, 0)))
    {
        PlayerController->ApplyLoadingInputMode(LoadingWidgetInstance.Get());
    }
}

void UGameManagerSubSystem::HideLoadingWidget()
{
    if (IsValid(LoadingWidgetInstance.Get()))
    {
        LoadingWidgetInstance->SetVisibility(ESlateVisibility::Collapsed);
        if (LoadingWidgetInstance->IsInViewport())
        {
            LoadingWidgetInstance->RemoveFromParent();
        }
    }
    if (const UWorld* World = GetWorld())
    {
        const UMultiplayerWorldSubSystem* Multiplayer = UMultiplayerWorldSubSystem::Get(this);
        const bool bKeepConnectionOverlay = Multiplayer && Multiplayer->CanCancelConnection();
        if (!bKeepConnectionOverlay)
        {
            ULoadingHUDWidget::DismissInWorld(World);
        }
    }
}

bool UGameManagerSubSystem::ShouldSpawnOcean() const
{
    return IsValid(ActiveWorldData) && ActiveWorldData->bOcean;
}

void UGameManagerSubSystem::SpawnOcean()
{
    if (IsValid(OceanActor))
    {
        return;
    }
    if (!ShouldSpawnOcean())
    {
        UE_LOG(LogTemp, Display,
            TEXT("Global ocean disabled by world config (bOcean=false)."));
        return;
    }

    UWorld* World = GetWorld();
    if (!World)
    {
        return;
    }

    FActorSpawnParameters SpawnParams;
    SpawnParams.Owner = SessionOwner.Get();
    // Water is an overlap volume. Never let existing world collision suppress the global ocean.
    SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
    UClass* OceanClass = WaterClass ? WaterClass.Get() : nullptr;
    if (!FV3DRuntimeSafety::IsInstantiableClass(OceanClass, AWaterActor::StaticClass()))
    {
        OceanClass = AWaterActor::StaticClass();
    }
    if (!IsValid(OceanClass))
    {
        OceanClass = AWaterActor::StaticClass();
    }
    FTransform OceanSpawnTransform = GetHardcodedOceanTransform();
    FVector OceanSpawnLocation = OceanSpawnTransform.GetLocation();
    OceanSpawnLocation.Z = IsValid(ActiveWorldData) && FMath::IsFinite(ActiveWorldData->OceanHeightCm)
        ? ActiveWorldData->OceanHeightCm
        : OceanSpawnLocation.Z;
    OceanSpawnTransform.SetLocation(OceanSpawnLocation);
    OceanTransform = OceanSpawnTransform;
    UE_LOG(LogTemp, Display,
        TEXT("Spawning global ocean. bOcean=true Class=%s Location=%s Scale=%s"),
        *GetNameSafe(OceanClass),
        *OceanSpawnTransform.GetLocation().ToCompactString(),
        *OceanSpawnTransform.GetScale3D().ToCompactString());
    auto SpawnGlobalOceanDeferred =
        [World, &SpawnParams, &OceanSpawnTransform](UClass* Class) -> AActor*
        {
            AActor* DeferredActor = FActorHelper::SpawnActorDeferred<AActor>(
                World, Class, OceanSpawnTransform, SpawnParams);
            if (!IsValid(DeferredActor))
            {
                return nullptr;
            }

            // Set the global-ocean role before BeginPlay. AWaterActor can therefore skip its
            // legacy local underwater post-process material and avoid a synchronous shader load.
            if (AWaterActor* WaterActor = Cast<AWaterActor>(DeferredActor))
            {
                WaterActor->SetGlobalOcean(true);
            }
            DeferredActor->FinishSpawning(OceanSpawnTransform);
            return DeferredActor;
        };

    OceanActor = SpawnGlobalOceanDeferred(OceanClass);
    if (!IsValid(OceanActor) && OceanClass != AWaterActor::StaticClass())
    {
        UE_LOG(LogTemp, Warning,
            TEXT("Configured water actor class failed to spawn ocean; retrying native AWaterActor. Class=%s"),
            *GetNameSafe(OceanClass));
        OceanActor = SpawnGlobalOceanDeferred(AWaterActor::StaticClass());
    }

    if (IsValid(OceanActor))
    {
        OceanActor->SetActorTransform(OceanSpawnTransform, false, nullptr, ETeleportType::TeleportPhysics);
        if (AWaterActor* WaterActor = Cast<AWaterActor>(OceanActor))
        {
            WaterActor->SetGlobalOceanRenderRadius(
                ResolveOceanRenderRadiusCm(this));
        }
        UE_LOG(LogTemp, Display,
            TEXT("Global ocean spawned. Height-based water detection enabled. Class=%s Location=%s Scale=%s"),
            *GetNameSafe(OceanActor->GetClass()),
            *OceanActor->GetActorLocation().ToCompactString(),
            *OceanActor->GetActorScale3D().ToCompactString());
    }
    else
    {
        UE_LOG(LogTemp, Error, TEXT("Global ocean spawn failed even after native AWaterActor fallback."));
    }
}

void UGameManagerSubSystem::UpdateOceanFollow()
{
    // Local view effects are updated even without the global ocean because streamed local water
    // actors and WaterExclusion boxes share the same post-process management path.
    FVector ViewLocation = PlayerLocation;
    if (UWorld* World = GetWorld())
    {
        if (APlayerController* PlayerController = World->GetFirstPlayerController();
            IsValid(PlayerController) && IsValid(PlayerController->PlayerCameraManager))
        {
            ViewLocation = PlayerController->PlayerCameraManager->GetCameraLocation();
        }
        else if (IsValid(CurrentCamera.Get()))
        {
            ViewLocation = CurrentCamera->GetComponentLocation();
        }
    }
    else if (IsValid(CurrentCamera.Get()))
    {
        ViewLocation = CurrentCamera->GetComponentLocation();
    }

    AWaterActor::UpdateLocalViewWaterEffects(this, ViewLocation);

    if (!IsValid(OceanActor))
    {
        return;
    }

    const float TargetOceanRadiusCm = ResolveOceanRenderRadiusCm(this);
    if (AWaterActor* WaterActor = Cast<AWaterActor>(OceanActor))
    {
        // Keep the ocean footprint synchronized with MaxRenderDistanceCm.
        // SetGlobalOceanRenderRadius skips work once this radius has been applied.
        WaterActor->SetGlobalOceanRenderRadius(TargetOceanRadiusCm);
    }

    const FVector CurrentOceanLocation = OceanActor->GetActorLocation();
    // Recenter on a grid proportional to MaxRenderDistanceCm (1.5%, 25m..200m) so the ocean
    // stays stationary during normal walking/driving while keeping its perimeter aligned with
    // the render distance fog fade in every direction.
    const double OceanFollowGridCm = FMath::Clamp(static_cast<double>(TargetOceanRadiusCm) * 0.015, 2500.0, 20000.0);
    const double OceanFollowHorizontalThreshold = OceanFollowGridCm * 0.5;
    const double OceanFollowHorizontalThresholdSq = OceanFollowHorizontalThreshold * OceanFollowHorizontalThreshold;
    FVector DesiredLocation = CurrentOceanLocation;
    DesiredLocation.X = FMath::GridSnap(ViewLocation.X, OceanFollowGridCm);
    DesiredLocation.Y = FMath::GridSnap(ViewLocation.Y, OceanFollowGridCm);
    DesiredLocation.Z = OceanTransform.GetLocation().Z;

    const bool bMovedHorizontally = FVector::DistSquared2D(ViewLocation, CurrentOceanLocation) > OceanFollowHorizontalThresholdSq
        && FVector::DistSquared2D(DesiredLocation, CurrentOceanLocation) > 1.0;
    const bool bMovedVertically = !FMath::IsNearlyEqual(DesiredLocation.Z, CurrentOceanLocation.Z, 1.0);
    if (bMovedHorizontally || bMovedVertically)
    {
        OceanActor->SetActorLocation(DesiredLocation, false, nullptr, ETeleportType::TeleportPhysics);
    }
}

void UGameManagerSubSystem::StartGameplayWorldStreaming(const FString& InWorldRoot, const FString& InInitialPlayerName)
{
    UWorld* World = GetWorld();
    if (!World)
    {
        FailWorldStartup(TEXT("World startup failed: no UWorld is available for streaming."));
        return;
    }

    StreamSubSystem = UWorldSceneStreamingSubsystem::Get(this);
    if (!IsValid(StreamSubSystem))
    {
        FailWorldStartup(TEXT("World startup failed: the world streaming subsystem could not be created."));
        return;
    }

    const bool bRenderOnlyStreaming = UMultiplayerWorldSubSystem::ShouldUseClientRenderOnlyStreaming(this);
    StreamSubSystem->StartWorldStreaming(
        SessionOwner.Get(),
        InWorldRoot,
        InInitialPlayerName,
        bRenderOnlyStreaming);

    // StartWorldStreaming deliberately refuses every non-.v3d source. Convert that
    // refusal into a terminal runtime-start failure here so LoadWorldAsync cannot spin forever.
    if (StreamSubSystem->HasStartupFailed()
        || !StreamSubSystem->IsActiveForWorld(World))
    {
        StreamSubSystem = nullptr;
        FailWorldStartup(
            TEXT("World startup failed: the verified .v3d streaming session could not be started."));
    }
}

void UGameManagerSubSystem::UpdateGameManager(float DeltaSeconds)
{
    UpdateOceanFollow();
    UpdateWorldTime(DeltaSeconds);

    if (PlayMode != EPlayMode::Creator || CurrentMode == EToolMode::None)
    {
        ClearPlacementGridMesh();
        ClearPlacementSilhouette();
        return;
    }

    FHitResult Hit;
    FVector Preview;
    if (TracePlacementLocation(Preview, Hit))
    {
        LastPreviewLocation = CurrentMode == EToolMode::PlaceVehicle
            ? Preview
            : ApplyGridSnap(Preview);
    }

    UpdatePlacementGrid();
    UpdatePlacementSilhouette();
}

void UGameManagerSubSystem::ClearTransientRuntimeReferences()
{
    // Weather is a GameInstance subsystem, so explicitly release its world actor/timer before
    // dropping camera/world references during travel.
    if (UGameInstance* GameInstance = GetGameInstance())
    {
        if (UWeatherSubsystem* Weather = GameInstance->GetSubsystem<UWeatherSubsystem>())
        {
            Weather->ShutdownWeather();
        }
    }

    // GameInstanceSubsystems persist across level travel. Drop every strong reference to
    // gameplay actors, components, streamed assets, UI, and world data so GC can reclaim them.
    PlayerActor = nullptr;
    CurrentCamera = nullptr;
    PostProcess = nullptr;
    CurrentWorldData = nullptr;
    ActiveWorldData = nullptr;
    if (IsValid(LoadingWidgetInstance.Get()))
    {
        LoadingWidgetInstance->SetVisibility(ESlateVisibility::Collapsed);
        LoadingWidgetInstance->RemoveFromParent();
    }
    LoadingWidgetInstance = nullptr;
    StreamSubSystem = nullptr;
    OceanActor = nullptr;
    WorldEnvManagerActor = nullptr;
    Root = nullptr;
    PlacementGridComponent = nullptr;
    PlacementGridMaterial = nullptr;
    PlacementGuideMaterial = nullptr;
    PlacementPreviewMaterial = nullptr;

    // These class references may point at Blueprint packages with large dependency graphs. Revert to
    // lightweight native defaults (or null for optional systems) once the world session is gone.
    StaticActorClass = AStaticActor::StaticClass();
    DynamicActorClass = ADynamicActor::StaticClass();
    VehiclePawnClass = AVehiclePawn::StaticClass();
    WeaponActorClass = AWeaponActor::StaticClass();
    WorldEnvManagerClass = AWorldEnvManager::StaticClass();
    WaterClass = nullptr;
    RainWeatherActorClass = nullptr;
    WeatherSurfaceDecalMaterial = nullptr;
    OceanTransform = FTransform::Identity;

    EquippedWeapon = nullptr;
    SpawnedStatics.Empty();
    SpawnedVehicles.Empty();
    SpawnedProps.Empty();

    // This method is used only at world/session teardown. Empty releases the allocator capacity
    // retained by large worlds instead of carrying it into menus and subsequent level loads.
    StaticReferences.Empty();
    VehicleReferences.Empty();
    WeaponReferences.Empty();
    PropReferences.Empty();
    AvailableItems.Empty();
    ToolbarSlots.Empty();
    bToolbarInitialized = false;

    // Keep CurrentWorldName across ordinary level travel. A confirmed menu return clears it only
    // after StopGameplaySession has finished saving the source gameplay world.
    ResetInitialPlayerTransformState();
    SelectedToolbarSlotIndex = 0;
    CurrentStaticIndex = 0;
    CurrentWeaponIndex = 0;
    CurrentMode = EToolMode::None;
    bSnapToGrid = false;
    bFirstPerson = false;
    bItemListWindowOpen = false;

    LastPreviewLocation = FVector::ZeroVector;
    LastTraceHit = FHitResult();
    bLastTraceBlockingHit = false;
    bLastTraceHasPlacementLocation = false;
    bLastTraceUsedFreeSpace = false;
    LastTraceStart = FVector::ZeroVector;
    LastTraceDirection = FVector::ForwardVector;
    LastSaveMessage.Empty();
    bSavedSceneLoaded = false;
    NextWorldLoadDiagnosticAt = 0.0;
    SavedSceneInitialWaitStartedAt = 0.0;
    bSavedSceneLoadInProgress = false;
    bSavedSceneLoadFailed = false;
    SavedSceneReadinessAttemptCount = 0;
    SavedSceneDataAttemptCount = 0;
    ProjectBuild.PendingModels.Empty();
    ProjectBuild.CompletedModelsData.Empty();
    ProjectBuild.PendingSounds.Empty();
    ProjectBuild.PendingSoundJson.Empty();
    ActiveProjectBuildTask = nullptr;
    ProjectBuild.bInProgress = false;
    ProjectBuild.bCommitInFlight = false;
    bWorldStartupContinued = false;
    ProjectBuild.TotalModels = 0;
    ProjectBuild.CompletedModels = 0;
    ProjectBuild.FailedModels = 0;
    ProjectBuild.NextModelIndex = 0;

    CachedPlacementGridCenter = FVector::ZeroVector;
    CachedPlacementGridRadius = 0.0f;
    bPlacementGridBuilt = false;
}

FString UGameManagerSubSystem::GetWorldRootPath() const
{
    // Revalidate on use as a final defense against stale serialized state or future native callers
    // that bypass SetCurrentWorldName. Directory existence is checked during startup resolution.
    FString WorldName;
    if (!TryNormalizeWorldFolderName(CurrentWorldName, WorldName, false))
    {
        return FString();
    }
    return FPaths::Combine(V3DSimulatorPaths::WorldsRoot(), WorldName);
}
void UGameManagerSubSystem::ScheduleSavedSceneLoadRetry(
    const FString& Reason,
    const bool bWaitingForWorldReadiness)
{
    bSavedSceneLoadInProgress = false;
    if (bSavedSceneLoaded)
    {
        return;
    }

    const int32 AttemptCount = bWaitingForWorldReadiness
        ? SavedSceneReadinessAttemptCount
        : SavedSceneDataAttemptCount;
    const int32 MaximumAttempts = bWaitingForWorldReadiness
        ? MaxSavedSceneReadinessAttempts
        : MaxSavedSceneDataAttempts;

    if (AttemptCount >= MaximumAttempts)
    {
        // Never pretend that restoration completed. In particular, this keeps SaveScene() from
        // replacing an unreadable/non-applied chunk with an empty generation during shutdown.
        bSavedSceneLoadFailed = true;
        UE_LOG(LogTemp, Error,
            TEXT("World-object .dat restore failed after %d attempts. World=%s Phase=%s Reason=%s"),
            AttemptCount,
            *GetWorldRootPath(),
            bWaitingForWorldReadiness ? TEXT("world-readiness") : TEXT("entity-validation/apply"),
            *Reason);
        return;
    }

    UWorld* World = GetWorld();
    if (!World)
    {
        bSavedSceneLoadFailed = true;
        UE_LOG(LogTemp, Error,
            TEXT("World-object .dat load could not be retried because the world is unavailable: %s"),
            *Reason);
        return;
    }

    World->GetTimerManager().ClearTimer(SavedSceneLoadRetryTimerHandle);
    TWeakObjectPtr<UGameManagerSubSystem> WeakThis(this);
    World->GetTimerManager().SetTimer(
        SavedSceneLoadRetryTimerHandle,
        FTimerDelegate::CreateLambda([WeakThis]()
        {
            if (WeakThis.IsValid())
            {
                WeakThis->LoadSavedScene();
            }
        }),
        SavedSceneLoadRetryDelaySeconds,
        false);
    UE_LOG(LogTemp, Warning,
        TEXT("World-object .dat load will retry. Phase=%s Attempt=%d/%d Reason=%s"),
        bWaitingForWorldReadiness ? TEXT("world-readiness") : TEXT("entity-validation/apply"),
        AttemptCount,
        MaximumAttempts,
        *Reason);
}

void UGameManagerSubSystem::RefreshBuiltModelLists()
{
    StaticReferences.Empty();
    VehicleReferences.Empty();
    WeaponReferences.Empty();
    PropReferences.Empty();

    const UModelDatabaseSubsystem* Database = GetGameInstance()
        ? GetGameInstance()->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    if (!Database || !Database->IsReady())
    {
        UE_LOG(LogTemp, Error,
            TEXT("Built model list refresh skipped because the world model index is unavailable."));
        return;
    }

    TArray<FModelDefinition> Definitions;
    Database->GetDefinitions(Definitions);
    for (const FModelDefinition& Definition : Definitions)
    {
        // Static definitions are authored world scenes. Only dynamic models become items;
        // automatic world streaming still reads static definitions directly from the database.
        if (Definition.ModelType != EModelDefinitionType::Dynamic)
        {
            continue;
        }
        if (Definition.IsVehicle())
        {
            VehicleReferences.Add(FGWorldArchive::MakeModelReference(Definition.UUID));
        }
        else if (Definition.IsWeapon())
        {
            WeaponReferences.Add(FGWorldArchive::MakeModelReference(Definition.UUID));
        }
        else if (Definition.IsProp())
        {
            PropReferences.Add(FGWorldArchive::MakeModelReference(Definition.UUID));
        }
    }

    StaticReferences.Sort();
    VehicleReferences.Sort();
    WeaponReferences.Sort();
    PropReferences.Sort();

    CurrentStaticIndex = StaticReferences.Num() > 0
        ? FMath::Clamp(CurrentStaticIndex, 0, StaticReferences.Num() - 1) : 0;
    CurrentWeaponIndex = WeaponReferences.Num() > 0
        ? FMath::Clamp(CurrentWeaponIndex, 0, WeaponReferences.Num() - 1) : 0;
}

FString UGameManagerSubSystem::GetAssetDisplayName(const FString& ModelReference) const
{
    const UModelDatabaseSubsystem* Database = GetGameInstance()
        ? GetGameInstance()->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    FGuid UUID;
    FModelDefinition Definition;
    FString RuntimeReference;
    if (Database && Database->FindUUIDForReference(ModelReference, UUID)
        && Database->Resolve(UUID, Definition, RuntimeReference))
    {
        return Definition.DisplayName.IsEmpty() ? Definition.Name : Definition.DisplayName;
    }

    // Invalid references are displayed as opaque identifiers. Runtime UI never probes project authoring files.
    return FPaths::GetBaseFilename(ModelReference);
}

FToolbarItem UGameManagerSubSystem::MakeToolbarItem(EToolbarItemKind Kind, const FString& DisplayName, const FString& ModelReference, int32 ModelIndex) const
{
    FToolbarItem Item;
    Item.Kind = Kind;
    Item.DisplayName = DisplayName;
    Item.ModelReference = ModelReference;
    Item.ModelIndex = ModelIndex;
    Item.bAvailable = Kind != EToolbarItemKind::None;
    return Item;
}

bool UGameManagerSubSystem::ShouldShowModelInItemList(const FString& ModelReference) const
{
    const UModelDatabaseSubsystem* Database = GetGameInstance()
        ? GetGameInstance()->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    FGuid UUID;
    FModelDefinition Definition;
    FString RuntimeReference;
    if (Database && Database->FindUUIDForReference(ModelReference, UUID)
        && Database->Resolve(UUID, Definition, RuntimeReference))
    {
        return Definition.bShowInItemList;
    }
    return true;
}

void UGameManagerSubSystem::BuildAvailableItems()
{
    AvailableItems.Empty();

    if (PlayMode == EPlayMode::Creator)
    {
        for (int32 Index = 0; Index < VehicleReferences.Num(); ++Index)
        {
            if (!ShouldShowModelInItemList(VehicleReferences[Index])) continue;
            AvailableItems.Add(MakeToolbarItem(
                EToolbarItemKind::Vehicle,
                GetAssetDisplayName(VehicleReferences[Index]),
                VehicleReferences[Index],
                Index));
        }

        for (int32 Index = 0; Index < WeaponReferences.Num(); ++Index)
        {
            if (!ShouldShowModelInItemList(WeaponReferences[Index])) continue;
            AvailableItems.Add(MakeToolbarItem(
                EToolbarItemKind::Weapon,
                GetAssetDisplayName(WeaponReferences[Index]),
                WeaponReferences[Index],
                Index));
        }

        for (int32 Index = 0; Index < PropReferences.Num(); ++Index)
        {
            if (!ShouldShowModelInItemList(PropReferences[Index])) continue;
            AvailableItems.Add(MakeToolbarItem(
                EToolbarItemKind::Prop,
                GetAssetDisplayName(PropReferences[Index]),
                PropReferences[Index],
                Index));
        }
    }

    EnsureSurvivalInventoryInitialized();
    LoadSurvivalInventoryFromPlayerData();
    ReconcileToolbarSlotsWithAvailableItems();
    PreloadAvailableItemIconsAsync();
}

void UGameManagerSubSystem::InitializeToolbarSlotsIfNeeded()
{
    if (ToolbarSlots.Num() != ToolbarSlotCount)
    {
        ToolbarSlots.SetNum(ToolbarSlotCount);
    }

    if (bToolbarInitialized)
    {
        ReconcileToolbarSlotsWithAvailableItems();
        return;
    }

    // Start with an empty hotbar (Minecraft-style) and share its state across Creative and Survival modes.
    for (int32 Slot = 0; Slot < ToolbarSlotCount; ++Slot)
    {
        ToolbarSlots[Slot] = FToolbarItem();
    }

    SelectedToolbarSlotIndex = 0;
    bToolbarInitialized = true;
    ReconcileToolbarSlotsWithAvailableItems();
}

int32 UGameManagerSubSystem::FindAvailableItemIndexMatching(const FToolbarItem& Item) const
{
    for (int32 Index = 0; Index < AvailableItems.Num(); ++Index)
    {
        const FToolbarItem& Candidate = AvailableItems[Index];
        if (Candidate.Kind != Item.Kind)
        {
            continue;
        }

        if (!Item.ModelReference.IsEmpty()
            && Candidate.ModelReference.Equals(Item.ModelReference, ESearchCase::IgnoreCase))
        {
            return Index;
        }
    }

    return INDEX_NONE;
}

void UGameManagerSubSystem::ReconcileToolbarSlotsWithAvailableItems()
{
    if (ToolbarSlots.Num() != ToolbarSlotCount)
    {
        ToolbarSlots.SetNum(ToolbarSlotCount);
    }

    for (int32 Slot = 0; Slot < ToolbarSlotCount; ++Slot)
    {
        FToolbarItem& SlotItem = ToolbarSlots[Slot];
        // Drop legacy static entries instead of leaving a clickable, unavailable world scene.
        if (SlotItem.Kind == EToolbarItemKind::Static)
        {
            SlotItem = FToolbarItem();
            continue;
        }
        const int32 MatchingIndex = FindAvailableItemIndexMatching(SlotItem);
        if (AvailableItems.IsValidIndex(MatchingIndex))
        {
            SlotItem = AvailableItems[MatchingIndex];
        }
        else if (SlotItem.Kind == EToolbarItemKind::None)
        {
            // Keep empty hotbar slots empty rather than auto-populating from catalog.
        }
        else if (SlotItem.Kind != EToolbarItemKind::None)
        {
            FToolbarItem SurvivalResolved;
            if (GetSurvivalItemCountForReference(SlotItem.ModelReference) > 0
                && ResolveToolbarItemByReference(SlotItem.ModelReference, SurvivalResolved))
            {
                SlotItem = SurvivalResolved;
                SlotItem.bAvailable = true;
            }
            else
            {
                SlotItem.bAvailable = false;
            }
        }
    }

    SelectedToolbarSlotIndex = FMath::Clamp(SelectedToolbarSlotIndex, 0, ToolbarSlotCount - 1);
}

void UGameManagerSubSystem::NotifyToolbarChanged()
{
    OnToolbarChanged.Broadcast();
}

void UGameManagerSubSystem::NotifyStateChanged()
{
    OnStateChanged.Broadcast();
    OnMessageChanged.Broadcast(LastSaveMessage);
}

FToolbarItem UGameManagerSubSystem::GetToolbarItemAtSlot(int32 SlotIndex) const
{
    return ToolbarSlots.IsValidIndex(SlotIndex) ? ToolbarSlots[SlotIndex] : FToolbarItem();
}

FToolbarItem UGameManagerSubSystem::GetSelectedToolbarItem() const
{
    return GetToolbarItemAtSlot(SelectedToolbarSlotIndex);
}

FToolbarItem UGameManagerSubSystem::GetAvailableItemAtIndex(int32 Index) const
{
    return AvailableItems.IsValidIndex(Index) ? AvailableItems[Index] : FToolbarItem();
}

bool UGameManagerSubSystem::SelectToolbarSlot(int32 SlotIndex)
{
    if (SlotIndex < 0 || SlotIndex >= ToolbarSlotCount)
    {
        return false;
    }

    SelectedToolbarSlotIndex = SlotIndex;
    ApplySelectedToolbarItem(true);
    return true;
}

void UGameManagerSubSystem::ScrollToolbarSelection(float ScrollValue)
{
    if (FMath::IsNearlyZero(ScrollValue) || ToolbarSlotCount <= 0)
    {
        return;
    }

    const int32 Direction = ScrollValue > 0.0f ? -1 : 1;
    SelectedToolbarSlotIndex = (SelectedToolbarSlotIndex + Direction + ToolbarSlotCount) % ToolbarSlotCount;
    ApplySelectedToolbarItem(true);
}

bool UGameManagerSubSystem::SetToolbarSlotFromAvailableItem(int32 SlotIndex, int32 AvailableItemIndex)
{
    if (!ToolbarSlots.IsValidIndex(SlotIndex) || !AvailableItems.IsValidIndex(AvailableItemIndex))
    {
        LastSaveMessage = TEXT("The item index for the toolbar is invalid.");
        NotifyStateChanged();
        return false;
    }

    ToolbarSlots[SlotIndex] = AvailableItems[AvailableItemIndex];
    SelectedToolbarSlotIndex = SlotIndex;
    ApplySelectedToolbarItem(true);
    return true;
}

bool UGameManagerSubSystem::SwapToolbarSlots(const int32 FromSlotIndex, const int32 ToSlotIndex)
{
    if (!ToolbarSlots.IsValidIndex(FromSlotIndex) || !ToolbarSlots.IsValidIndex(ToSlotIndex) || FromSlotIndex == ToSlotIndex)
    {
        return false;
    }
    Swap(ToolbarSlots[FromSlotIndex], ToolbarSlots[ToSlotIndex]);
    SelectedToolbarSlotIndex = ToSlotIndex;
    SyncSurvivalInventoryToPlayerData();
    ApplySelectedToolbarItem(true);
    return true;
}

bool UGameManagerSubSystem::AssignAvailableItemToToolbarSlot(const int32 AvailableItemIndex, const int32 TargetSlotIndex)
{
    if (PlayMode != EPlayMode::Creator)
    {
        return false;
    }
    if (!ToolbarSlots.IsValidIndex(TargetSlotIndex) || !AvailableItems.IsValidIndex(AvailableItemIndex))
    {
        return false;
    }
    ToolbarSlots[TargetSlotIndex] = AvailableItems[AvailableItemIndex];
    SelectedToolbarSlotIndex = TargetSlotIndex;
    ApplySelectedToolbarItem(true);
    return true;
}

bool UGameManagerSubSystem::AssignSurvivalInventoryItemToToolbarSlot(const int32 SurvivalSlotIndex, const int32 TargetSlotIndex)
{
    EnsureSurvivalInventoryInitialized();
    if (!ToolbarSlots.IsValidIndex(TargetSlotIndex)
        || !SurvivalInventorySlots.IsValidIndex(SurvivalSlotIndex)
        || SurvivalInventorySlots[SurvivalSlotIndex].IsEmpty())
    {
        return false;
    }
    ToolbarSlots[TargetSlotIndex] = SurvivalInventorySlots[SurvivalSlotIndex].Item;
    ToolbarSlots[TargetSlotIndex].bAvailable = true;
    SelectedToolbarSlotIndex = TargetSlotIndex;
    SyncSurvivalInventoryToPlayerData();
    ApplySelectedToolbarItem(true);
    return true;
}

bool UGameManagerSubSystem::SwapSurvivalInventorySlots(const int32 FromSurvivalSlot, const int32 ToSurvivalSlot)
{
    EnsureSurvivalInventoryInitialized();
    if (!SurvivalInventorySlots.IsValidIndex(FromSurvivalSlot)
        || !SurvivalInventorySlots.IsValidIndex(ToSurvivalSlot)
        || FromSurvivalSlot == ToSurvivalSlot)
    {
        return false;
    }
    Swap(SurvivalInventorySlots[FromSurvivalSlot], SurvivalInventorySlots[ToSurvivalSlot]);
    SyncSurvivalInventoryToPlayerData();
    NotifyStateChanged();
    return true;
}

bool UGameManagerSubSystem::ClearToolbarSlot(const int32 SlotIndex)
{
    if (!ToolbarSlots.IsValidIndex(SlotIndex))
    {
        return false;
    }
    if (ToolbarSlots[SlotIndex].Kind == EToolbarItemKind::None && ToolbarSlots[SlotIndex].DisplayName.IsEmpty())
    {
        return false;
    }
    ToolbarSlots[SlotIndex] = FToolbarItem();
    if (SlotIndex == SelectedToolbarSlotIndex)
    {
        ClearPlacementGridMesh();
        ClearPlacementSilhouette();
    }
    SyncSurvivalInventoryToPlayerData();
    NotifyStateChanged();
    return true;
}

bool UGameManagerSubSystem::ThrowAwaySelectedToolbarItem()
{
    if (!ToolbarSlots.IsValidIndex(SelectedToolbarSlotIndex))
    {
        return false;
    }

    const FToolbarItem Selected = ToolbarSlots[SelectedToolbarSlotIndex];
    if (Selected.Kind == EToolbarItemKind::None || Selected.ModelReference.IsEmpty())
    {
        return ClearToolbarSlot(SelectedToolbarSlotIndex);
    }

    // Spawn a pickupable dropped item entity in front of the player.
    if (UWorld* World = GetWorld())
    {
        FVector SpawnLoc = FVector::ZeroVector;
        FVector ThrowDir = FVector::ForwardVector;
        AActor* Thrower = nullptr;
        bool bHasSpawnTransform = false;

        if (APlayerController* PC = World->GetFirstPlayerController())
        {
            APawn* Pawn = PC->GetPawn();
            Thrower = Pawn;
            if (IsValid(Pawn))
            {
                FRotator ViewRot = Pawn->GetActorRotation();
                FVector ViewLoc = Pawn->GetActorLocation() + FVector(0.0f, 0.0f, 55.0f);
                PC->GetPlayerViewPoint(ViewLoc, ViewRot);
                ThrowDir = ViewRot.Vector().GetSafeNormal();
                if (ThrowDir.IsNearlyZero()) ThrowDir = Pawn->GetActorForwardVector().GetSafeNormal();
                SpawnLoc = Pawn->GetActorLocation() + FVector(0.0f, 0.0f, 65.0f) + ThrowDir * 85.0f;
                bHasSpawnTransform = true;
            }
        }

        if (bHasSpawnTransform)
        {
            ADroppedItemActor::SpawnDroppedItem(World, Selected, 1, SpawnLoc, ThrowDir, Thrower);
        }
    }

    if (PlayMode == EPlayMode::RealLife)
    {
        // Decrement 1 from the matching survival inventory slot; clear hotbar slot if none remain.
        EnsureSurvivalInventoryInitialized();
        for (int32 Idx = 0; Idx < SurvivalInventorySlots.Num(); ++Idx)
        {
            if (!SurvivalInventorySlots[Idx].IsEmpty()
                && SurvivalInventorySlots[Idx].Item.ModelReference.Equals(Selected.ModelReference, ESearchCase::IgnoreCase))
            {
                RemoveItemFromSurvivalInventory(Idx, 1);
                break;
            }
        }
        if (GetSurvivalItemCountForReference(Selected.ModelReference) <= 0)
        {
            ClearToolbarSlot(SelectedToolbarSlotIndex);
        }
        else
        {
            NotifyToolbarChanged();
            NotifyStateChanged();
        }
        LastSaveMessage = FString::Printf(TEXT("Dropped %s"), *Selected.DisplayName);
        NotifyStateChanged();
        return true;
    }

    // Creative mode: drop a world entity and clear the selected hotbar slot.
    LastSaveMessage = FString::Printf(TEXT("Dropped %s"), *Selected.DisplayName);
    return ClearToolbarSlot(SelectedToolbarSlotIndex);
}

bool UGameManagerSubSystem::ThrowAwaySurvivalInventorySlot(const int32 SurvivalSlotIndex)
{
    EnsureSurvivalInventoryInitialized();
    if (!SurvivalInventorySlots.IsValidIndex(SurvivalSlotIndex) || SurvivalInventorySlots[SurvivalSlotIndex].IsEmpty())
    {
        return false;
    }

    const FToolbarItem DroppedItem = SurvivalInventorySlots[SurvivalSlotIndex].Item;
    if (UWorld* World = GetWorld())
    {
        FVector SpawnLoc = FVector::ZeroVector;
        FVector ThrowDir = FVector::ForwardVector;
        AActor* Thrower = nullptr;
        bool bHasSpawnTransform = false;

        if (APlayerController* PC = World->GetFirstPlayerController())
        {
            APawn* Pawn = PC->GetPawn();
            Thrower = Pawn;
            if (IsValid(Pawn))
            {
                FRotator ViewRot = Pawn->GetActorRotation();
                FVector ViewLoc = Pawn->GetActorLocation() + FVector(0.0f, 0.0f, 55.0f);
                PC->GetPlayerViewPoint(ViewLoc, ViewRot);
                ThrowDir = ViewRot.Vector().GetSafeNormal();
                if (ThrowDir.IsNearlyZero()) ThrowDir = Pawn->GetActorForwardVector().GetSafeNormal();
                SpawnLoc = Pawn->GetActorLocation() + FVector(0.0f, 0.0f, 65.0f) + ThrowDir * 85.0f;
                bHasSpawnTransform = true;
            }
        }

        if (bHasSpawnTransform)
        {
            ADroppedItemActor::SpawnDroppedItem(World, DroppedItem, 1, SpawnLoc, ThrowDir, Thrower);
        }
    }

    RemoveItemFromSurvivalInventory(SurvivalSlotIndex, 1);
    if (PlayMode == EPlayMode::RealLife && GetSurvivalItemCountForReference(DroppedItem.ModelReference) <= 0)
    {
        for (int32 SlotIdx = 0; SlotIdx < ToolbarSlots.Num(); ++SlotIdx)
        {
            if (ToolbarSlots[SlotIdx].ModelReference.Equals(DroppedItem.ModelReference, ESearchCase::IgnoreCase))
            {
                ClearToolbarSlot(SlotIdx);
            }
        }
    }
    LastSaveMessage = FString::Printf(TEXT("Dropped %s"), *DroppedItem.DisplayName);
    NotifyToolbarChanged();
    NotifyStateChanged();
    return true;
}

void UGameManagerSubSystem::EnsureSurvivalInventoryInitialized()
{
    if (SurvivalInventorySlots.Num() != SurvivalInventorySlotCount)
    {
        SurvivalInventorySlots.SetNum(SurvivalInventorySlotCount);
    }
}

bool UGameManagerSubSystem::ResolveToolbarItemByReference(const FString& ModelReference, FToolbarItem& OutItem) const
{
    if (ModelReference.IsEmpty()) return false;
    for (const FToolbarItem& Candidate : AvailableItems)
    {
        if (Candidate.ModelReference.Equals(ModelReference, ESearchCase::IgnoreCase))
        {
            OutItem = Candidate;
            return true;
        }
    }
    for (int32 Index = 0; Index < VehicleReferences.Num(); ++Index)
    {
        if (VehicleReferences[Index].Equals(ModelReference, ESearchCase::IgnoreCase))
        {
            OutItem = MakeToolbarItem(EToolbarItemKind::Vehicle, GetAssetDisplayName(ModelReference), ModelReference, Index);
            return true;
        }
    }
    for (int32 Index = 0; Index < WeaponReferences.Num(); ++Index)
    {
        if (WeaponReferences[Index].Equals(ModelReference, ESearchCase::IgnoreCase))
        {
            OutItem = MakeToolbarItem(EToolbarItemKind::Weapon, GetAssetDisplayName(ModelReference), ModelReference, Index);
            return true;
        }
    }
    for (int32 Index = 0; Index < PropReferences.Num(); ++Index)
    {
        if (PropReferences[Index].Equals(ModelReference, ESearchCase::IgnoreCase))
        {
            OutItem = MakeToolbarItem(EToolbarItemKind::Prop, GetAssetDisplayName(ModelReference), ModelReference, Index);
            return true;
        }
    }
    return false;
}

bool UGameManagerSubSystem::IsValidItemModelReference(const FString& ModelReference) const
{
    if (ModelReference.IsEmpty())
    {
        return false;
    }

    // Validate UUID against the active model database when it is a v3d:// UUID reference.
    FString Stripped = ModelReference;
    if (Stripped.StartsWith(TEXT("v3d://"), ESearchCase::IgnoreCase))
    {
        Stripped.RightChopInline(6);
    }
    FGuid ParsedUuid;
    if (FGuid::Parse(Stripped, ParsedUuid))
    {
        if (!ParsedUuid.IsValid())
        {
            return false;
        }
        if (const UGameInstance* GI = GetGameInstance())
        {
            if (const UModelDatabaseSubsystem* Database = GI->GetSubsystem<UModelDatabaseSubsystem>())
            {
                FModelDefinition Def;
                FString RuntimeRef;
                if (!Database->ResolveLoadable(ParsedUuid, Def, RuntimeRef))
                {
                    return false;
                }
            }
        }
    }

    FToolbarItem Dummy;
    return ResolveToolbarItemByReference(ModelReference, Dummy);
}

void UGameManagerSubSystem::SyncSurvivalInventoryToPlayerData()
{
    if (!IsValid(ActivePlayerData)) return;
    FWorldPlayerRecord& PlayerRecord = ActivePlayerData->FindOrAddPlayer(ActivePlayerId);
    PlayerRecord.Items.Reset();
    for (const FSurvivalInventorySlot& Slot : SurvivalInventorySlots)
    {
        if (Slot.IsEmpty() || !IsValidItemModelReference(Slot.Item.ModelReference)) continue;
        PlayerRecord.Items.Add(FString::Printf(TEXT("%s|%d"), *Slot.Item.ModelReference, Slot.Count));
    }

    // Also persist the player's hotbar slots and selected slot inside per-player CustomJson.
    if (!PlayerRecord.CustomJson.IsValid())
    {
        PlayerRecord.CustomJson = MakeShared<FJsonObject>();
    }
    TArray<TSharedPtr<FJsonValue>> HotbarArray;
    HotbarArray.Reserve(ToolbarSlots.Num());
    for (const FToolbarItem& SlotItem : ToolbarSlots)
    {
        if (SlotItem.Kind != EToolbarItemKind::None && IsValidItemModelReference(SlotItem.ModelReference))
        {
            HotbarArray.Add(MakeShared<FJsonValueString>(SlotItem.ModelReference));
        }
        else
        {
            HotbarArray.Add(MakeShared<FJsonValueString>(FString()));
        }
    }
    PlayerRecord.CustomJson->SetArrayField(TEXT("Hotbar"), HotbarArray);
    PlayerRecord.CustomJson->SetNumberField(TEXT("SelectedToolbarSlot"), SelectedToolbarSlotIndex);
}

void UGameManagerSubSystem::LoadSurvivalInventoryFromPlayerData()
{
    EnsureSurvivalInventoryInitialized();
    if (!IsValid(ActivePlayerData)) return;
    FWorldPlayerRecord* PlayerRecord = ActivePlayerData->FindPlayer(ActivePlayerId);
    if (!PlayerRecord) return;

    bool bPrunedInvalidUuid = false;

    // 1. Restore survival inventory and automatically prune any entry whose UUID is invalid/missing.
    bool bHasAnyInMemory = false;
    for (const FSurvivalInventorySlot& Slot : SurvivalInventorySlots)
    {
        if (!Slot.IsEmpty()) { bHasAnyInMemory = true; break; }
    }
    if (!bHasAnyInMemory && !PlayerRecord->Items.IsEmpty())
    {
        TArray<FString> ValidatedItems;
        ValidatedItems.Reserve(PlayerRecord->Items.Num());
        int32 WriteIdx = 0;
        for (const FString& Entry : PlayerRecord->Items)
        {
            FString RefPart = Entry;
            int32 Count = 1;
            FString CountPart;
            if (Entry.Split(TEXT("|"), &RefPart, &CountPart) && CountPart.IsNumeric())
            {
                Count = FMath::Clamp(FCString::Atoi(*CountPart), 1, 64);
            }
            FToolbarItem Resolved;
            if (IsValidItemModelReference(RefPart) && ResolveToolbarItemByReference(RefPart, Resolved))
            {
                if (WriteIdx < SurvivalInventorySlots.Num())
                {
                    SurvivalInventorySlots[WriteIdx].Item = Resolved;
                    SurvivalInventorySlots[WriteIdx].Count = Count;
                    ++WriteIdx;
                }
                ValidatedItems.Add(FString::Printf(TEXT("%s|%d"), *Resolved.ModelReference, Count));
            }
            else
            {
                bPrunedInvalidUuid = true;
                UE_LOG(LogTemp, Warning, TEXT("[Inventory] Pruned saved item with invalid/missing UUID: %s"), *RefPart);
            }
        }
        if (bPrunedInvalidUuid)
        {
            PlayerRecord->Items = MoveTemp(ValidatedItems);
        }
    }

    // 2. Restore saved per-player hotbar slots and prune invalid UUIDs automatically.
    if (PlayerRecord->CustomJson.IsValid())
    {
        const TArray<TSharedPtr<FJsonValue>>* HotbarArray = nullptr;
        if (PlayerRecord->CustomJson->TryGetArrayField(TEXT("Hotbar"), HotbarArray) && HotbarArray)
        {
            if (ToolbarSlots.Num() != ToolbarSlotCount)
            {
                ToolbarSlots.SetNum(ToolbarSlotCount);
            }
            TArray<TSharedPtr<FJsonValue>> CleanedHotbar;
            CleanedHotbar.Reserve(ToolbarSlotCount);
            for (int32 SlotIdx = 0; SlotIdx < ToolbarSlotCount; ++SlotIdx)
            {
                FString SavedRef;
                if (HotbarArray->IsValidIndex(SlotIdx) && (*HotbarArray)[SlotIdx].IsValid())
                {
                    (*HotbarArray)[SlotIdx]->TryGetString(SavedRef);
                }
                FToolbarItem Resolved;
                if (!SavedRef.IsEmpty() && IsValidItemModelReference(SavedRef) && ResolveToolbarItemByReference(SavedRef, Resolved))
                {
                    ToolbarSlots[SlotIdx] = Resolved;
                    CleanedHotbar.Add(MakeShared<FJsonValueString>(Resolved.ModelReference));
                }
                else
                {
                    if (!SavedRef.IsEmpty())
                    {
                        bPrunedInvalidUuid = true;
                        UE_LOG(LogTemp, Warning, TEXT("[Inventory] Pruned saved hotbar item with invalid/missing UUID: %s"), *SavedRef);
                    }
                    ToolbarSlots[SlotIdx] = FToolbarItem();
                    CleanedHotbar.Add(MakeShared<FJsonValueString>(FString()));
                }
            }
            if (bPrunedInvalidUuid)
            {
                PlayerRecord->CustomJson->SetArrayField(TEXT("Hotbar"), CleanedHotbar);
            }
            int32 SavedSelectedSlot = 0;
            if (PlayerRecord->CustomJson->TryGetNumberField(TEXT("SelectedToolbarSlot"), SavedSelectedSlot))
            {
                SelectedToolbarSlotIndex = FMath::Clamp(SavedSelectedSlot, 0, FMath::Max(0, ToolbarSlotCount - 1));
            }
            NotifyToolbarChanged();
        }
    }

    if (bPrunedInvalidUuid)
    {
        SaveWorldDataDelayed();
    }
}

void UGameManagerSubSystem::NotifyPlayerVehicleStateChanged(AVehiclePawn* Vehicle, const bool bEntered)
{
    check(IsInGameThread());
    const UWorld* World = GetWorld();
    if (!bEntered && (bMenuTravelStatePrepared || bMenuTravelSaveCompleted || !bManagerStarted || bIsWorldLoading || (World && World->bIsTearingDown)))
    {
        // Never wipe persisted vehicle occupancy during world teardown, menu travel, or shutdown.
        return;
    }
    if (bEntered && IsValid(Vehicle))
    {
        PlayerActor = Vehicle;
    }
    else if (!bEntered && IsValid(World))
    {
        if (const APlayerController* PC = World->GetFirstPlayerController(); IsValid(PC) && IsValid(PC->GetPawn()))
        {
            PlayerActor = PC->GetPawn();
        }
    }
    if (!IsValid(ActivePlayerData)) return;
    FWorldPlayerRecord& PlayerRecord = ActivePlayerData->FindOrAddPlayer(ActivePlayerId);
    if (!PlayerRecord.CustomJson.IsValid())
    {
        PlayerRecord.CustomJson = MakeShared<FJsonObject>();
    }

    FGuid VehicleUuid;
    if (bEntered && IsValid(Vehicle) && IsValid(World))
    {
        if (const UWorldObjectStreamingSubsystem* Chunks = World->GetSubsystem<UWorldObjectStreamingSubsystem>())
        {
            VehicleUuid = Chunks->GetEntityUUID(Vehicle);
        }
    }

    const bool bPersistInVehicle = bEntered && VehicleUuid.IsValid();
    PlayerRecord.CustomJson->SetBoolField(TEXT("IsInVehicle"), bPersistInVehicle);
    PlayerRecord.CustomJson->SetStringField(
        TEXT("VehicleEntityUUID"),
        bPersistInVehicle ? VehicleUuid.ToString(EGuidFormats::DigitsWithHyphensLower) : FString());
    SaveWorldDataDelayed();
}

void UGameManagerSubSystem::TryRestorePlayerVehicleBoarding()
{
    check(IsInGameThread());
    if (!PendingRestoreVehicleUUID.IsValid()) return;

    UWorld* World = GetWorld();
    if (!IsValid(World)) return;

    APlayerController* PC = World->GetFirstPlayerController();
    APawn* CurrentPawn = IsValid(PC) ? PC->GetPawn() : nullptr;
    if (Cast<AVehiclePawn>(CurrentPawn))
    {
        PendingRestoreVehicleUUID.Invalidate();
        return;
    }

    AVehiclePawn* TargetVehicle = nullptr;
    if (UWorldObjectStreamingSubsystem* Chunks = World->GetSubsystem<UWorldObjectStreamingSubsystem>())
    {
        TargetVehicle = Cast<AVehiclePawn>(Chunks->FindLoadedEntity(PendingRestoreVehicleUUID));
    }
    if (!IsValid(TargetVehicle))
    {
        CompactTrackedEntityReferences();
        if (const UWorldObjectStreamingSubsystem* Chunks = World->GetSubsystem<UWorldObjectStreamingSubsystem>())
        {
            for (const TWeakObjectPtr<AVehiclePawn>& VehicleRef : SpawnedVehicles)
            {
                AVehiclePawn* Candidate = VehicleRef.Get();
                if (IsValid(Candidate) && Chunks->GetEntityUUID(Candidate) == PendingRestoreVehicleUUID)
                {
                    TargetVehicle = Candidate;
                    break;
                }
            }
        }
    }

    if (IsValid(TargetVehicle) && TargetVehicle->IsVehicleModelLoaded() && IsValid(PC) && IsValid(CurrentPawn))
    {
        if (TargetVehicle->EnterVehicle(PC, CurrentPawn))
        {
            UE_LOG(LogTemp, Display, TEXT("[VehicleRestore] Restored player into saved vehicle %s."),
                *PendingRestoreVehicleUUID.ToString(EGuidFormats::DigitsWithHyphensLower));
            PendingRestoreVehicleUUID.Invalidate();
            VehicleRestoreRetryCount = 0;
            return;
        }
    }

    constexpr int32 MaxVehicleRestoreRetries = 100; // ~10 seconds while vehicle model finishes async assembly
    if (++VehicleRestoreRetryCount < MaxVehicleRestoreRetries)
    {
        TWeakObjectPtr<UGameManagerSubSystem> WeakThis(this);
        World->GetTimerManager().SetTimer(
            VehicleRestoreRetryTimer,
            FTimerDelegate::CreateLambda([WeakThis]()
            {
                if (UGameManagerSubSystem* Self = WeakThis.Get())
                {
                    Self->TryRestorePlayerVehicleBoarding();
                }
            }),
            0.1f,
            false);
    }
    else
    {
        UE_LOG(LogTemp, Warning, TEXT("[VehicleRestore] Saved vehicle %s was not found or failed to load; spawning player on foot."),
            *PendingRestoreVehicleUUID.ToString(EGuidFormats::DigitsWithHyphensLower));
        PendingRestoreVehicleUUID.Invalidate();
        VehicleRestoreRetryCount = 0;
        NotifyPlayerVehicleStateChanged(nullptr, false);
    }
}

int32 UGameManagerSubSystem::GetSurvivalInventorySlotCount() const
{
    return SurvivalInventorySlotCount;
}

FToolbarItem UGameManagerSubSystem::GetSurvivalInventoryItemAtSlot(const int32 SlotIndex, int32& OutCount) const
{
    if (SurvivalInventorySlots.IsValidIndex(SlotIndex) && !SurvivalInventorySlots[SlotIndex].IsEmpty())
    {
        OutCount = SurvivalInventorySlots[SlotIndex].Count;
        return SurvivalInventorySlots[SlotIndex].Item;
    }
    OutCount = 0;
    return FToolbarItem();
}

int32 UGameManagerSubSystem::GetSurvivalItemCountForReference(const FString& ModelReference) const
{
    if (ModelReference.IsEmpty()) return 0;
    int32 Total = 0;
    for (const FSurvivalInventorySlot& Slot : SurvivalInventorySlots)
    {
        if (!Slot.IsEmpty() && Slot.Item.ModelReference.Equals(ModelReference, ESearchCase::IgnoreCase))
        {
            Total += Slot.Count;
        }
    }
    return Total;
}

bool UGameManagerSubSystem::AddItemToSurvivalInventory(const FToolbarItem& Item, const int32 Count)
{
    if (Item.Kind == EToolbarItemKind::None || Item.ModelReference.IsEmpty() || Count <= 0)
    {
        return false;
    }
    EnsureSurvivalInventoryInitialized();

    FToolbarItem ResolvedItem = Item;
    FToolbarItem Canonical;
    if (ResolveToolbarItemByReference(Item.ModelReference, Canonical))
    {
        ResolvedItem = Canonical;
    }
    ResolvedItem.bAvailable = true;

    constexpr int32 MaxStack = 64;
    int32 Remaining = Count;

    for (FSurvivalInventorySlot& Slot : SurvivalInventorySlots)
    {
        if (Remaining <= 0) break;
        if (!Slot.IsEmpty()
            && Slot.Item.ModelReference.Equals(ResolvedItem.ModelReference, ESearchCase::IgnoreCase)
            && Slot.Count < MaxStack)
        {
            const int32 Space = MaxStack - Slot.Count;
            const int32 Added = FMath::Min(Space, Remaining);
            Slot.Count += Added;
            Remaining -= Added;
        }
    }

    for (FSurvivalInventorySlot& Slot : SurvivalInventorySlots)
    {
        if (Remaining <= 0) break;
        if (Slot.IsEmpty())
        {
            const int32 Added = FMath::Min(MaxStack, Remaining);
            Slot.Item = ResolvedItem;
            Slot.Count = Added;
            Remaining -= Added;
        }
    }

    const bool bAddedAny = (Remaining < Count);
    if (bAddedAny)
    {
        RequestItemIconLoadAsync(ResolvedItem.ModelReference);
        SyncSurvivalInventoryToPlayerData();
        NotifyToolbarChanged();
        NotifyStateChanged();
    }
    return bAddedAny;
}

bool UGameManagerSubSystem::RemoveItemFromSurvivalInventory(const int32 SlotIndex, const int32 Count)
{
    EnsureSurvivalInventoryInitialized();
    if (!SurvivalInventorySlots.IsValidIndex(SlotIndex) || Count <= 0 || SurvivalInventorySlots[SlotIndex].IsEmpty())
    {
        return false;
    }
    FSurvivalInventorySlot& Slot = SurvivalInventorySlots[SlotIndex];
    Slot.Count -= Count;
    if (Slot.Count <= 0)
    {
        Slot.Item = FToolbarItem();
        Slot.Count = 0;
    }
    SyncSurvivalInventoryToPlayerData();
    NotifyToolbarChanged();
    NotifyStateChanged();
    return true;
}

bool UGameManagerSubSystem::SelectSurvivalInventoryItemForCurrentToolbarSlot(const int32 SurvivalSlotIndex, const bool bCloseItemList)
{
    EnsureSurvivalInventoryInitialized();
    if (!ToolbarSlots.IsValidIndex(SelectedToolbarSlotIndex)
        || !SurvivalInventorySlots.IsValidIndex(SurvivalSlotIndex)
        || SurvivalInventorySlots[SurvivalSlotIndex].IsEmpty())
    {
        return false;
    }

    ToolbarSlots[SelectedToolbarSlotIndex] = SurvivalInventorySlots[SurvivalSlotIndex].Item;
    ToolbarSlots[SelectedToolbarSlotIndex].bAvailable = true;
    ApplySelectedToolbarItem(true);
    if (bCloseItemList)
    {
        SetItemListWindowOpen(false);
    }
    return true;
}

bool UGameManagerSubSystem::PickupDroppedItem(const FToolbarItem& Item, const int32 Count)
{
    if (!AddItemToSurvivalInventory(Item, Count))
    {
        return false;
    }

    // In Survival (RealLife) mode, auto-assign to an empty hotbar slot if not already present (Minecraft-style).
    // In Creative mode, picked-up items are stored strictly in the Survival Inventory without disrupting the Creative hotbar.
    if (PlayMode == EPlayMode::RealLife)
    {
        if (ToolbarSlots.Num() != ToolbarSlotCount)
        {
            ToolbarSlots.SetNum(ToolbarSlotCount);
        }
        bool bAlreadyOnHotbar = false;
        int32 FirstEmptySlot = INDEX_NONE;
        for (int32 Slot = 0; Slot < ToolbarSlots.Num(); ++Slot)
        {
            if (ToolbarSlots[Slot].Kind != EToolbarItemKind::None
                && ToolbarSlots[Slot].ModelReference.Equals(Item.ModelReference, ESearchCase::IgnoreCase))
            {
                bAlreadyOnHotbar = true;
                break;
            }
            if (FirstEmptySlot == INDEX_NONE && ToolbarSlots[Slot].Kind == EToolbarItemKind::None)
            {
                FirstEmptySlot = Slot;
            }
        }
        if (!bAlreadyOnHotbar && ToolbarSlots.IsValidIndex(FirstEmptySlot))
        {
            FToolbarItem Canonical = Item;
            ResolveToolbarItemByReference(Item.ModelReference, Canonical);
            Canonical.bAvailable = true;
            ToolbarSlots[FirstEmptySlot] = Canonical;
            if (FirstEmptySlot == SelectedToolbarSlotIndex)
            {
                ApplySelectedToolbarItem(false);
            }
        }
        LastSaveMessage = FString::Printf(TEXT("Picked up %s"), *Item.DisplayName);
    }
    else
    {
        LastSaveMessage = FString::Printf(TEXT("Picked up %s (Survival Inventory)"), *Item.DisplayName);
    }

    NotifyToolbarChanged();
    NotifyStateChanged();
    return true;
}

UTexture2D* UGameManagerSubSystem::GetItemIconTexture(const FToolbarItem& Item)
{
    if (Item.Kind == EToolbarItemKind::None || Item.ModelReference.IsEmpty())
    {
        return nullptr;
    }
    if (TObjectPtr<UTexture2D>* Cached = CachedItemIcons.Find(Item.ModelReference))
    {
        if (IsValid(Cached->Get()))
        {
            return Cached->Get();
        }
    }
    RequestItemIconLoadAsync(Item.ModelReference);
    return nullptr;
}

void UGameManagerSubSystem::RequestItemIconLoadAsync(const FString& ModelReference)
{
    if (ModelReference.IsEmpty() || PendingIconLoads.Contains(ModelReference))
    {
        return;
    }
    if (const TObjectPtr<UTexture2D>* Existing = CachedItemIcons.Find(ModelReference))
    {
        if (IsValid(Existing->Get()))
        {
            return;
        }
    }

    UModelDatabaseSubsystem* Database = GetGameInstance()
        ? GetGameInstance()->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    FGuid UUID;
    if (!Database || !Database->FindUUIDForReference(ModelReference, UUID))
    {
        return;
    }
    const TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> Reader = Database->GetArchiveReaderForModel(UUID);
    if (!Reader.IsValid())
    {
        return;
    }

    if (!FModuleManager::Get().IsModuleLoaded(TEXT("ImageWrapper")))
    {
        FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
    }

    PendingIconLoads.Add(ModelReference);
    TWeakObjectPtr<UGameManagerSubSystem> WeakThis(this);
    FSafeFileIO::RunTrackedWorker([WeakThis, Reader, UUID, ModelReference]()
    {
        FGWorldModelMetadata Metadata;
        FString Error;
        TArray<uint8> BGRA;
        int32 Width = 0, Height = 0;
        if (Reader->ReadModelMetadata(UUID, Metadata, Error))
        {
            if (const TArray<uint8>* PngBytes = Metadata.CustomNodes.Find(FGWorldModelMetadata::CustomNodeKey_ItemIconPng))
            {
                if (!PngBytes->IsEmpty())
                {
                    FV3DItemIconGenerator::DecodePngToBGRA(*PngBytes, BGRA, Width, Height);
                }
            }
        }
        FSafeFileIO::DispatchTrackedGameThread([WeakThis, ModelReference, BGRA = MoveTemp(BGRA), Width, Height]()
        {
            UGameManagerSubSystem* Self = WeakThis.Get();
            if (!IsValid(Self)) return;
            Self->PendingIconLoads.Remove(ModelReference);
            if (!BGRA.IsEmpty() && Width > 0 && Height > 0)
            {
                if (UTexture2D* Tex = FV3DItemIconGenerator::CreateTextureFromBGRA(BGRA, Width, Height, Self))
                {
                    Self->CachedItemIcons.Add(ModelReference, Tex);
                    Self->NotifyToolbarChanged();
                    Self->NotifyStateChanged();
                }
            }
        });
    });
}

void UGameManagerSubSystem::PreloadAvailableItemIconsAsync()
{
    UModelDatabaseSubsystem* Database = GetGameInstance()
        ? GetGameInstance()->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    if (!Database) return;

    struct FIconLoadJob
    {
        FString ModelReference;
        FGuid UUID;
        TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> Reader;
    };

    TArray<FIconLoadJob> Jobs;
    auto EnqueueRef = [&](const FString& Ref)
    {
        if (Ref.IsEmpty() || PendingIconLoads.Contains(Ref)) return;
        if (const TObjectPtr<UTexture2D>* Existing = CachedItemIcons.Find(Ref))
        {
            if (IsValid(Existing->Get())) return;
        }
        FGuid UUID;
        if (!Database->FindUUIDForReference(Ref, UUID)) return;
        const TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> Reader = Database->GetArchiveReaderForModel(UUID);
        if (!Reader.IsValid()) return;
        PendingIconLoads.Add(Ref);
        Jobs.Add({Ref, UUID, Reader});
    };

    for (const FToolbarItem& Item : AvailableItems) EnqueueRef(Item.ModelReference);
    for (const FSurvivalInventorySlot& Slot : SurvivalInventorySlots)
    {
        if (!Slot.IsEmpty()) EnqueueRef(Slot.Item.ModelReference);
    }
    if (Jobs.IsEmpty()) return;

    if (!FModuleManager::Get().IsModuleLoaded(TEXT("ImageWrapper")))
    {
        FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
    }

    TWeakObjectPtr<UGameManagerSubSystem> WeakThis(this);
    FSafeFileIO::RunTrackedWorker([WeakThis, Jobs = MoveTemp(Jobs)]()
    {
        struct FDecodedIcon
        {
            FString ModelReference;
            TArray<uint8> BGRA;
            int32 Width = 0;
            int32 Height = 0;
        };
        TArray<FDecodedIcon> Decoded;
        Decoded.SetNum(Jobs.Num());

        ParallelFor(Jobs.Num(), [&](int32 Index)
        {
            const FIconLoadJob& Job = Jobs[Index];
            Decoded[Index].ModelReference = Job.ModelReference;
            FGWorldModelMetadata Metadata;
            FString Error;
            if (Job.Reader->ReadModelMetadata(Job.UUID, Metadata, Error))
            {
                if (const TArray<uint8>* PngBytes = Metadata.CustomNodes.Find(FGWorldModelMetadata::CustomNodeKey_ItemIconPng))
                {
                    if (!PngBytes->IsEmpty())
                    {
                        FV3DItemIconGenerator::DecodePngToBGRA(
                            *PngBytes, Decoded[Index].BGRA, Decoded[Index].Width, Decoded[Index].Height);
                    }
                }
            }
        });

        FSafeFileIO::DispatchTrackedGameThread([WeakThis, Decoded = MoveTemp(Decoded)]()
        {
            UGameManagerSubSystem* Self = WeakThis.Get();
            if (!IsValid(Self)) return;
            bool bAnyLoaded = false;
            for (const FDecodedIcon& Entry : Decoded)
            {
                Self->PendingIconLoads.Remove(Entry.ModelReference);
                if (!Entry.BGRA.IsEmpty() && Entry.Width > 0 && Entry.Height > 0)
                {
                    if (UTexture2D* Tex = FV3DItemIconGenerator::CreateTextureFromBGRA(Entry.BGRA, Entry.Width, Entry.Height, Self))
                    {
                        Self->CachedItemIcons.Add(Entry.ModelReference, Tex);
                        bAnyLoaded = true;
                    }
                }
            }
            if (bAnyLoaded)
            {
                Self->NotifyToolbarChanged();
                Self->NotifyStateChanged();
            }
        });
    });
}

bool UGameManagerSubSystem::SelectAvailableItemForCurrentToolbarSlot(int32 AvailableItemIndex, bool bCloseItemList)
{
    if (!SetToolbarSlotFromAvailableItem(SelectedToolbarSlotIndex, AvailableItemIndex))
    {
        return false;
    }
    SyncSurvivalInventoryToPlayerData();

    if (bCloseItemList)
    {
        SetItemListWindowOpen(false);
    }
    return true;
}

void UGameManagerSubSystem::ToggleItemListWindow()
{
    SetItemListWindowOpen(!bItemListWindowOpen);
}

void UGameManagerSubSystem::SetItemListWindowOpen(bool bOpen)
{
    if (bItemListWindowOpen == bOpen)
    {
        return;
    }

    bItemListWindowOpen = bOpen;
    LastSaveMessage = bItemListWindowOpen ? TEXT("Item list opened") : TEXT("Item list closed");

    if (APlayerCharacterController* PlayerController = Cast<APlayerCharacterController>(GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr))
    {
        if (bItemListWindowOpen)
        {
            PlayerController->ApplyUIInputMode(PlayerController->GetCreatorHUDWidget());
        }
        else
        {
            PlayerController->ApplyGameInputMode();
        }
    }

    OnItemListWindowChanged.Broadcast(bItemListWindowOpen);
    NotifyStateChanged();
}

void UGameManagerSubSystem::SetPlayMode(EPlayMode NewMode)
{
    if (PlayMode == NewMode)
    {
        return;
    }

    PlayMode = NewMode;
    RefreshBuiltModelLists();
    BuildAvailableItems();
    InitializeToolbarSlotsIfNeeded();
    ApplySelectedToolbarItem(false);
    LastSaveMessage = PlayMode == EPlayMode::Creator ? TEXT("Creator Mode") : TEXT("Real Life Mode");
    if (UWorld* World = GetWorld())
    {
        for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
        {
            if (APlayerCharacterController* PC = Cast<APlayerCharacterController>(It->Get()))
            {
                PC->RefreshAuthoritativePlayerHealthDisplay();
                PC->RefreshSurvivalHUD();
            }
        }
    }
    NotifyToolbarChanged();
    NotifyStateChanged();
}

void UGameManagerSubSystem::ApplySelectedToolbarItem(bool bBroadcastChange)
{
    const FToolbarItem Item = GetSelectedToolbarItem();

    switch (Item.Kind)
    {
    case EToolbarItemKind::Static:
        UnequipCurrentWeapon();
        CurrentMode = EToolMode::None;
        LastSaveMessage = TEXT("Static world models cannot be placed as items.");
        break;
    case EToolbarItemKind::Vehicle:
        UnequipCurrentWeapon();
        CurrentMode = EToolMode::PlaceVehicle;
        LastSaveMessage = TEXT("Vehicle tool: left-click to place a vehicle at the center crosshair.");
        break;
    case EToolbarItemKind::Prop:
        UnequipCurrentWeapon();
        CurrentMode = EToolMode::PlaceProp;
        LastSaveMessage = TEXT("Prop tool: left-click to place a prop at the center crosshair.");
        break;
    case EToolbarItemKind::Weapon:
        if (Item.bAvailable && WeaponReferences.IsValidIndex(Item.ModelIndex))
        {
            CurrentWeaponIndex = Item.ModelIndex;
            EquipCurrentWeapon();
        }
        else
        {
            UnequipCurrentWeapon();
            CurrentMode = EToolMode::None;
            LastSaveMessage = TEXT("Selected weapon is unavailable.");
            NotifyStateChanged();
        }
        if (bBroadcastChange)
        {
            NotifyToolbarChanged();
        }
        return;
    case EToolbarItemKind::None:
    default:
        UnequipCurrentWeapon();
        CurrentMode = EToolMode::None;
        LastSaveMessage = TEXT("The toolbar slot is empty.");
        break;
    }

    if (bBroadcastChange)
    {
        NotifyToolbarChanged();
    }
    NotifyStateChanged();
}

UGameManagerSubSystem* UGameManagerSubSystem::FindGameManager(const UObject* WorldContextObject)
{
    return GetSubSystem(WorldContextObject);
}

void UGameManagerSubSystem::OpenWorldSelectionScreen(
    const UObject* WorldContextObject,
    TSoftObjectPtr<UWorld> MainWorld)
{
    TryOpenWorldSelectionScreen(WorldContextObject, MainWorld);
}

bool UGameManagerSubSystem::TryOpenWorldSelectionScreen(
    const UObject* WorldContextObject,
    TSoftObjectPtr<UWorld> MainWorld)
{
    UWorld* SourceWorld = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
    if (!WorldContextObject || !SourceWorld || MainWorld.IsNull())
    {
        UE_LOG(LogTemp, Error,
            TEXT("[MenuTravel] Cannot open world selection because the context or directly referenced world is invalid."));
        return false;
    }

    if (MainWorld.Get() == SourceWorld)
    {
        UE_LOG(LogTemp, Error,
            TEXT("[MenuTravel] Refused pause Exit because the destination resolves to the active gameplay world."));
        return false;
    }

    UGameManagerSubSystem* Manager = FindGameManager(WorldContextObject);
    if (!IsValid(Manager))
    {
        UE_LOG(LogTemp, Error,
            TEXT("[MenuTravel] Cannot open world selection because the GameInstance manager is unavailable."));
        return false;
    }

    if (Manager->bWorldSelectionMenuTravelInProgress)
    {
        if (Manager->WorldSelectionTravelSourceWorld.Get() == SourceWorld)
        {
            // A WBP and the native pause widget may both receive the same click. The first request
            // owns travel; later listeners should report success without issuing another OpenLevel.
            UE_LOG(LogTemp, Verbose,
                TEXT("[MenuTravel] Equivalent world-selection request is already pending from this world."));
            return true;
        }

        UE_LOG(LogTemp, Warning,
            TEXT("[MenuTravel] Cleared a stale world-selection travel guard left by a previous world."));
        Manager->FinalizeWorldSelectionTravelState();
    }

    // Set both guards before compatibility callbacks. Every later navigation request observes an
    // accepted transition and cannot start a competing OpenLevel.
    Manager->bWorldSelectionMenuTravelInProgress = true;
    Manager->WorldSelectionTravelSourceWorld = SourceWorld;
    Manager->RequestWorldSelectionMenuOnNextMainWorld();
    Manager->PrepareForMenuLevelTravelRequest();

    // MainGameMode clears the pending request only after the destination UI is input-safe.
    // No project editor-module callback participates in travel; runtime teardown owns this transition.
    UE_LOG(LogTemp, Display, TEXT("[MenuTravel] Calling OpenLevelBySoftObjectPtr for world selection."));
    UGameplayStatics::OpenLevelBySoftObjectPtr(WorldContextObject, MainWorld, true, FString());
    return true;
}



AActor* UGameManagerSubSystem::GetCrosshairHitActor() const
{
    return bLastTraceBlockingHit ? LastTraceHit.GetActor() : nullptr;
}

FString UGameManagerSubSystem::GetCurrentStaticName() const
{
    return StaticReferences.IsValidIndex(CurrentStaticIndex)
        ? GetAssetDisplayName(StaticReferences[CurrentStaticIndex]) : TEXT("None");
}

FString UGameManagerSubSystem::GetCurrentWeaponName() const
{
    return WeaponReferences.IsValidIndex(CurrentWeaponIndex)
        ? GetAssetDisplayName(WeaponReferences[CurrentWeaponIndex]) : TEXT("None");
}

void UGameManagerSubSystem::SelectPreviousStatic()
{
    RefreshBuiltModelLists();
    BuildAvailableItems();
    if (StaticReferences.Num() > 0)
    {
        CurrentStaticIndex = (CurrentStaticIndex - 1 + StaticReferences.Num()) % StaticReferences.Num();
        LastSaveMessage = FString::Printf(TEXT("Static selected: %s"), *GetCurrentStaticName());
    }
    else
    {
        LastSaveMessage = TEXT("No built Static models are available.");
    }
    NotifyStateChanged();
}

void UGameManagerSubSystem::SelectNextStatic()
{
    RefreshBuiltModelLists();
    BuildAvailableItems();
    if (StaticReferences.Num() > 0)
    {
        CurrentStaticIndex = (CurrentStaticIndex + 1) % StaticReferences.Num();
        LastSaveMessage = FString::Printf(TEXT("Static selected: %s"), *GetCurrentStaticName());
    }
    else
    {
        LastSaveMessage = TEXT("No built Static models are available.");
    }
    NotifyStateChanged();
}

void UGameManagerSubSystem::SelectStaticPlacementTool()
{
    RefreshBuiltModelLists();
    BuildAvailableItems();
    UnequipCurrentWeapon();
    CurrentMode = EToolMode::None;
    LastSaveMessage = TEXT("Static world models are loaded automatically and cannot be placed as items.");
    NotifyStateChanged();
}

void UGameManagerSubSystem::SelectVehicleTool()
{
    RefreshBuiltModelLists();
    BuildAvailableItems();
    UnequipCurrentWeapon();
    CurrentMode = EToolMode::PlaceVehicle;
    LastSaveMessage = TEXT("Vehicle tool: left-click to place a vehicle at the center crosshair.");
    NotifyStateChanged();
}

void UGameManagerSubSystem::SelectPreviousWeapon()
{
    RefreshBuiltModelLists();
    BuildAvailableItems();
    if (WeaponReferences.Num() > 0)
    {
        CurrentWeaponIndex = (CurrentWeaponIndex - 1 + WeaponReferences.Num()) % WeaponReferences.Num();
        LastSaveMessage = FString::Printf(TEXT("Weapon selected: %s"), *GetCurrentWeaponName());
    }
    else
    {
        LastSaveMessage = TEXT("No built Weapon models are available.");
    }
    NotifyStateChanged();
}

void UGameManagerSubSystem::SelectNextWeapon()
{
    RefreshBuiltModelLists();
    BuildAvailableItems();
    if (WeaponReferences.Num() > 0)
    {
        CurrentWeaponIndex = (CurrentWeaponIndex + 1) % WeaponReferences.Num();
        LastSaveMessage = FString::Printf(TEXT("Weapon selected: %s"), *GetCurrentWeaponName());
    }
    else
    {
        LastSaveMessage = TEXT("No built Weapon models are available.");
    }
    NotifyStateChanged();
}

void UGameManagerSubSystem::UnequipCurrentWeapon()
{
    if (IsValid(EquippedWeapon))
    {
        EquippedWeapon->Destroy();
    }
    EquippedWeapon = nullptr;
}

void UGameManagerSubSystem::EquipCurrentWeapon()
{
    RefreshBuiltModelLists();

    UWorld* const World = GetWorld();
    APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
    if (!IsValid(PC))
    {
        LastSaveMessage = TEXT("PlayerController could not be found.");
        NotifyStateChanged();
        return;
    }

    UnequipCurrentWeapon();

    USceneComponent* AttachTarget = nullptr;
    if (ACharacter* CharacterPawn = Cast<ACharacter>(PC->GetPawn()))
    {
        AttachTarget = CharacterPawn->GetMesh();
    }
    if (!IsValid(AttachTarget))
    {
        AttachTarget = GetCameraComponent<UCameraComponent>();
    }

    if (!IsValid(AttachTarget))
    {
        LastSaveMessage = TEXT("No character mesh or camera is available for weapon attachment.");
        NotifyStateChanged();
        return;
    }

    const bool bHasConfiguredWeaponReference = WeaponReferences.IsValidIndex(CurrentWeaponIndex);
    const FString SelectedWeaponReference = bHasConfiguredWeaponReference ? WeaponReferences[CurrentWeaponIndex] : FString();

    FActorSpawnParameters Params;
    Params.Owner = PC->GetPawn() ? Cast<AActor>(PC->GetPawn()) : SessionOwner.Get();
    Params.Instigator = PC->GetPawn();
    UClass* WeaponSpawnClass = WeaponActorClass ? WeaponActorClass.Get() : AWeaponActor::StaticClass();
    // Retain the validated world across this game-thread operation; the GameInstance subsystem can
    // otherwise be called from menu Blueprint code after its gameplay UWorld has been released.
    AWeaponActor* Weapon = World->SpawnActor<AWeaponActor>(
        WeaponSpawnClass, FTransform::Identity, Params);
    if (!IsValid(Weapon) && WeaponSpawnClass != AWeaponActor::StaticClass())
    {
        UE_LOG(LogTemp, Warning,
            TEXT("Configured weapon actor class failed to spawn; retrying native AWeaponActor. Class=%s"),
            *GetNameSafe(WeaponSpawnClass));
        Weapon = World->SpawnActor<AWeaponActor>(
            AWeaponActor::StaticClass(), FTransform::Identity, Params);
    }

    const bool bEquipped = IsValid(Weapon) && (bHasConfiguredWeaponReference
        ? Weapon->EquipFromModel(SelectedWeaponReference, AttachTarget)
        : Weapon->EquipDefault(AttachTarget));

    if (bEquipped)
    {
        EquippedWeapon = Weapon;
        if (ACharacterController* OwnerChar = Cast<ACharacterController>(PC->GetPawn());
            IsValid(OwnerChar) && !OwnerChar->CanUseEquippedWeapon())
        {
            Weapon->SetTemporarilyStowed(true);
        }
        CurrentMode = EToolMode::Weapon;
        LastSaveMessage = bHasConfiguredWeaponReference
            ? FString::Printf(TEXT("Weapon equipped: %s"), *GetCurrentWeaponName())
            : TEXT("Default test weapon equipped");
    }
    else if (IsValid(Weapon))
    {
        Weapon->Destroy();
        LastSaveMessage = TEXT("Weapon load failed");
    }
    NotifyStateChanged();
}

void UGameManagerSubSystem::ToggleSnap()
{
    bSnapToGrid = !bSnapToGrid;
    LastSaveMessage = bSnapToGrid ? TEXT("Grid Snap enabled") : TEXT("Grid Snap disabled");
    NotifyStateChanged();
}

void UGameManagerSubSystem::SetSnapEnabled(bool bEnabled)
{
    bSnapToGrid = bEnabled;
    LastSaveMessage = bSnapToGrid ? TEXT("Grid Snap enabled") : TEXT("Grid Snap disabled");
    NotifyStateChanged();
}

void UGameManagerSubSystem::SetGridSize(float NewGridSize)
{
    GridSize = FMath::Max(1.0f, NewGridSize);
    LastSaveMessage = FString::Printf(TEXT("Grid Size: %.0f cm"), GridSize);
    NotifyStateChanged();
}

void UGameManagerSubSystem::ToggleFirstPerson()
{
    bFirstPerson = !bFirstPerson;
    if (UGameManagerSubSystem* GameSys = UGameManagerSubSystem::GetSubSystem(GetWorld()))
    {
        if (ACharacterController* Character = GameSys->GetPlayerActor<ACharacterController>())
        {
            Character->SetFirstPersonEnabled(bFirstPerson);
        }
    }
    LastSaveMessage = bFirstPerson ? TEXT("First-person mode enabled") : TEXT("First-person mode disabled");
    NotifyStateChanged();
}

bool UGameManagerSubSystem::TracePlacementLocation(FVector& OutLocation, FHitResult& OutHit)
{
    // Resolve the world and the local player controller because the cursor ray must come from the active camera.
    UWorld* World = GetWorld();
    APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
    if (!IsValid(World) || !IsValid(PC))
    {
        // Fall back to the manager actor location only so callers never read an uninitialized vector.
        OutLocation = GetSessionOwnerLocation();
        // Reset the cached ray to a safe default when there is no player camera.
        LastTraceStart = GetSessionOwnerLocation();
        LastTraceDirection = FVector::ForwardVector;
        // Clear the hit result because no collision query was actually possible.
        OutHit = FHitResult();
        LastTraceHit = FHitResult();
        // Mark both collision and placement as unavailable in this exceptional case.
        bLastTraceBlockingHit = false;
        bLastTraceHasPlacementLocation = false;
        bLastTraceUsedFreeSpace = false;
        return false;
    }

    // Build query parameters for the short collision probe under the center crosshair.
    // This subsystem is not an actor, so ignored actors must be added explicitly below.
    FCollisionQueryParams Params(SCENE_QUERY_STAT(PlacementTrace), true);
    // Ignore the manager configuration actor if one exists, matching the old actor-owned trace behavior.
    if (AActor* OwnerActor = SessionOwner.Get())
    {
        Params.AddIgnoredActor(OwnerActor);
    }
    // Ignore the controlled pawn so first-person cameras do not immediately hit the player capsule.
    if (APawn* Pawn = PC->GetPawn())
    {
        Params.AddIgnoredActor(Pawn);
    }
    if (AActor* PreviewActor = PlacementPreviewActor.Get(); IsValid(PreviewActor))
    {
        Params.AddIgnoredActor(PreviewActor);
    }
    // Ignore the equipped weapon so firing/held weapon meshes do not block placement directly in front of the camera.
    if (IsValid(EquippedWeapon))
    {
        Params.AddIgnoredActor(EquippedWeapon);
    }

    // Start with a harmless fallback ray; it is overwritten by deprojection or camera viewpoint below.
    FVector Start = FVector::ZeroVector;
    FVector Direction = FVector::ForwardVector;
    // Query the viewport size so the center-crosshair ray is independent from the OS mouse cursor position.
    int32 ViewportX = 0;
    int32 ViewportY = 0;
    PC->GetViewportSize(ViewportX, ViewportY);
    if (ViewportX > 0 && ViewportY > 0)
    {
        // Deproject the exact center of the viewport, matching the Minecraft-like crosshair interaction model.
        PC->DeprojectScreenPositionToWorld(static_cast<float>(ViewportX) * 0.5f, static_cast<float>(ViewportY) * 0.5f, Start, Direction);
    }
    else
    {
        // Dedicated/serverless or unusual viewport states can still use the camera viewpoint as a ray source.
        FRotator ViewRotation;
        PC->GetPlayerViewPoint(Start, ViewRotation);
        Direction = ViewRotation.Vector();
    }

    // Normalize the ray direction before multiplying it by centimeter distances.
    Direction = Direction.GetSafeNormal();
    if (Direction.IsNearlyZero())
    {
        // Avoid NaNs and zero-length line traces if the camera returned an invalid direction.
        Direction = FVector::ForwardVector;
    }

    // Cache the raw ray for vertex-nearest-to-ray selection, even when no collision is hit.
    LastTraceStart = Start;
    LastTraceDirection = Direction;
    // Clear last-frame collision state before evaluating the new frame.
    OutHit = FHitResult();
    LastTraceHit = FHitResult();
    bLastTraceBlockingHit = false;
    bLastTraceHasPlacementLocation = false;
    bLastTraceUsedFreeSpace = false;

    // Clamp the free-space point to a hard maximum distance from the camera; 1000 cm equals 10 meters.
    const float SafeFreeSpaceDistance = FMath::Max(1.0f, FreeSpacePlacementDistance);
    // Collision probing is intentionally short and is never allowed to exceed the free-space placement cap.
    const float SafeCollisionDistance = FMath::Clamp(CrosshairCollisionTraceDistance, 0.0f, SafeFreeSpaceDistance);

    // Only perform the expensive/physical blocking test inside the configured short range.
    bool bHit = false;
    if (SafeCollisionDistance > KINDA_SMALL_NUMBER)
    {
        // Anything beyond this end point is treated as empty air, even if a far-away wall exists behind it.
        const FVector CollisionEnd = Start + Direction * SafeCollisionDistance;
        bHit = FPhysicsHelper::Raycast(World, Start, CollisionEnd, Params, OutHit);
    }

    if (bHit)
    {
        // A physical hit wins over free-space placement and places slightly above the blocking surface.
        const FVector SurfaceOffset = OutHit.ImpactNormal.GetSafeNormal() * SurfacePlacementOffset;
        OutLocation = OutHit.ImpactPoint + SurfaceOffset;
        // Cache the hit so Blueprint UI and existing-mesh editing can identify the object under the crosshair.
        LastTraceHit = OutHit;
        bLastTraceBlockingHit = true;
        bLastTraceHasPlacementLocation = true;
        bLastTraceUsedFreeSpace = false;
        return true;
    }

    // No nearby blocking object was hit; resolve the cursor to a free-space point if air placement is enabled.
    OutLocation = Start + Direction * SafeFreeSpaceDistance;
    // Keep LastTraceHit empty because there is no actor/component under the cursor in air placement mode.
    LastTraceHit = FHitResult();
    bLastTraceBlockingHit = false;
    bLastTraceUsedFreeSpace = true;
    bLastTraceHasPlacementLocation = bAllowFreeSpacePlacement;

    // Returning true means callers may create objects/vertices at the air point.
    return bLastTraceHasPlacementLocation;
}

FVector UGameManagerSubSystem::ApplyGridSnap(const FVector& Location) const
{
    if (!bSnapToGrid || GridSize <= KINDA_SMALL_NUMBER)
    {
        return Location;
    }
    return FVector(
        FMath::GridSnap(Location.X, static_cast<double>(GridSize)),
        FMath::GridSnap(Location.Y, static_cast<double>(GridSize)),
        FMath::GridSnap(Location.Z, static_cast<double>(GridSize)));
}

bool UGameManagerSubSystem::ShouldShowPlacementGrid() const
{
    return PlayMode == EPlayMode::Creator
        && bPlacementAimActive
        && bLastTraceHasPlacementLocation
        && !bItemListWindowOpen
        && (CurrentMode == EToolMode::PlaceStatic || CurrentMode == EToolMode::PlaceProp || CurrentMode == EToolMode::PlaceVehicle);
}

void UGameManagerSubSystem::UpdatePlacementGrid()
{
    if (!IsValid(PlacementGridComponent))
    {
        return;
    }

    if (!ShouldShowPlacementGrid())
    {
        ClearPlacementGridMesh();
        return;
    }

    const float Spacing = FMath::Max(1.0f, PlacementGridSpacing);
    // Keep the placement guide extremely small: three 1m cells from the cursor, axes only.
    const float Radius = Spacing * 3.0f;
    const FVector Center(
        FMath::GridSnap(LastPreviewLocation.X, static_cast<double>(Spacing)),
        FMath::GridSnap(LastPreviewLocation.Y, static_cast<double>(Spacing)),
        FMath::GridSnap(LastPreviewLocation.Z, static_cast<double>(Spacing)));

    const float RebuildMoveThreshold = Spacing * 0.5f;
    const bool bNeedsRebuild = !bPlacementGridBuilt
        || FVector::DistSquared(Center, CachedPlacementGridCenter) > FMath::Square(RebuildMoveThreshold)
        || !FMath::IsNearlyEqual(Radius, CachedPlacementGridRadius, 1.0f);

    if (bNeedsRebuild)
    {
        RebuildPlacementGridMesh(Center, Radius);
    }

    PlacementGridComponent->SetHiddenInGame(false);
    PlacementGridComponent->SetVisibility(true, true);
}

void UGameManagerSubSystem::ClearPlacementSilhouette()
{
    if (ADynamicActor* PreviewActor = PlacementPreviewActor.Get(); IsValid(PreviewActor))
    {
        PreviewActor->Destroy();
    }
    PlacementPreviewActor.Reset();
    if (AActor* VehiclePreview = PlacementVehiclePreviewActor.Get(); IsValid(VehiclePreview))
    {
        VehiclePreview->Destroy();
    }
    PlacementVehiclePreviewActor.Reset();
    PlacementPreviewModelReference.Empty();
    PlacementPreviewStyledMeshCount = 0;
}

void UGameManagerSubSystem::ApplySilhouetteStyleToPreviewActor(ADynamicActor* PreviewActor)
{
    if (!IsValid(PreviewActor))
    {
        return;
    }

    EnsurePlacementPreviewMaterial();

    if (IsValid(PlacementPreviewMaterial))
    {
        PreviewActor->SetPreviewMaterialOverride(PlacementPreviewMaterial);
    }

    TInlineComponentArray<UMeshComponent*> MeshComps(PreviewActor);
    bool bAllMaterialsApplied = (MeshComps.Num() == PlacementPreviewStyledMeshCount && PlacementPreviewStyledMeshCount > 0);
    if (bAllMaterialsApplied && IsValid(PlacementPreviewMaterial))
    {
        for (UMeshComponent* MeshComp : MeshComps)
        {
            if (!IsValid(MeshComp) || !MeshComp->IsVisible()) continue;
            const int32 NumMats = FMath::Max(1, MeshComp->GetNumMaterials());
            for (int32 MatIdx = 0; MatIdx < NumMats; ++MatIdx)
            {
                if (MeshComp->GetMaterial(MatIdx) != PlacementPreviewMaterial)
                {
                    bAllMaterialsApplied = false;
                    break;
                }
            }
            if (!bAllMaterialsApplied) break;
        }
    }
    if (bAllMaterialsApplied)
    {
        return;
    }

    constexpr int32 PlacementSilhouetteMaxTriangles = 20000;
    int64 TotalTriangles = 0;
    FBox CombinedLocalBounds(ForceInit);
    const FTransform ActorToWorld = PreviewActor->GetActorTransform();
    const FTransform WorldToActor = ActorToWorld.Inverse();

    UProceduralMeshComponent* ExistingBoundsBox = nullptr;
    for (UMeshComponent* MeshComp : MeshComps)
    {
        if (!IsValid(MeshComp)) continue;
        if (UProceduralMeshComponent* ProcComp = Cast<UProceduralMeshComponent>(MeshComp);
            ProcComp && ProcComp->GetFName() == TEXT("PlacementPreviewBoundsBox"))
        {
            ExistingBoundsBox = ProcComp;
            continue;
        }
        if (const UStaticMeshComponent* StaticComp = Cast<UStaticMeshComponent>(MeshComp))
        {
            if (const UStaticMesh* StaticMesh = StaticComp->GetStaticMesh())
            {
                if (const FStaticMeshRenderData* RenderData = StaticMesh->GetRenderData();
                    RenderData && RenderData->LODResources.Num() > 0)
                {
                    TotalTriangles += RenderData->LODResources[0].GetNumTriangles();
                }
            }
        }
        const FBoxSphereBounds CompBounds = MeshComp->CalcBounds(MeshComp->GetComponentTransform() * WorldToActor);
        if (!CompBounds.Origin.ContainsNaN() && !CompBounds.BoxExtent.ContainsNaN())
        {
            CombinedLocalBounds += CompBounds.GetBox();
        }
    }

    const bool bUseBoundsBoxOnly = TotalTriangles > PlacementSilhouetteMaxTriangles && CombinedLocalBounds.IsValid;
    int32 StyledCount = 0;
    for (UMeshComponent* MeshComp : MeshComps)
    {
        if (!IsValid(MeshComp) || MeshComp == ExistingBoundsBox) continue;
        MeshComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        MeshComp->SetCollisionResponseToAllChannels(ECR_Ignore);
        MeshComp->SetGenerateOverlapEvents(false);
        MeshComp->SetCastShadow(false);
        MeshComp->SetReceivesDecals(false);
        MeshComp->SetCanEverAffectNavigation(false);
        if (bUseBoundsBoxOnly)
        {
            MeshComp->SetHiddenInGame(true);
            MeshComp->SetVisibility(false, true);
        }
        else
        {
            MeshComp->SetHiddenInGame(false);
            MeshComp->SetVisibility(true, true);
            MeshComp->SetRenderCustomDepth(true);
            if (IsValid(PlacementPreviewMaterial))
            {
                const int32 NumMats = FMath::Max(1, MeshComp->GetNumMaterials());
                for (int32 MatIdx = 0; MatIdx < NumMats; ++MatIdx)
                {
                    MeshComp->SetMaterial(MatIdx, PlacementPreviewMaterial);
                }
            }
        }
        ++StyledCount;
    }

    if (bUseBoundsBoxOnly)
    {
        if (!IsValid(ExistingBoundsBox))
        {
            ExistingBoundsBox = NewObject<UProceduralMeshComponent>(PreviewActor, TEXT("PlacementPreviewBoundsBox"));
            if (IsValid(ExistingBoundsBox))
            {
                ExistingBoundsBox->SetupAttachment(PreviewActor->GetRootComponent());
                ExistingBoundsBox->RegisterComponent();
                ExistingBoundsBox->SetCollisionEnabled(ECollisionEnabled::NoCollision);
                ExistingBoundsBox->SetCollisionResponseToAllChannels(ECR_Ignore);
                ExistingBoundsBox->SetGenerateOverlapEvents(false);
                ExistingBoundsBox->SetCastShadow(false);
                ExistingBoundsBox->SetReceivesDecals(false);
                ExistingBoundsBox->SetCanEverAffectNavigation(false);
                ExistingBoundsBox->SetRenderCustomDepth(true);

                const FVector Min = CombinedLocalBounds.Min;
                const FVector Max = CombinedLocalBounds.Max;
                const TArray<FVector> BoxVerts = {
                    FVector(Min.X, Min.Y, Min.Z), FVector(Max.X, Min.Y, Min.Z),
                    FVector(Max.X, Max.Y, Min.Z), FVector(Min.X, Max.Y, Min.Z),
                    FVector(Min.X, Min.Y, Max.Z), FVector(Max.X, Min.Y, Max.Z),
                    FVector(Max.X, Max.Y, Max.Z), FVector(Min.X, Max.Y, Max.Z)
                };
                const TArray<int32> BoxTris = {
                    0, 2, 1, 0, 3, 2, // Bottom
                    4, 5, 6, 4, 6, 7, // Top
                    0, 1, 5, 0, 5, 4, // Front
                    2, 3, 7, 2, 7, 6, // Back
                    0, 4, 7, 0, 7, 3, // Left
                    1, 2, 6, 1, 6, 5  // Right
                };
                TArray<FVector> Normals;
                Normals.Init(FVector::UpVector, BoxVerts.Num());
                TArray<FVector2D> UV0;
                UV0.Init(FVector2D::ZeroVector, BoxVerts.Num());
                TArray<FColor> Colors;
                Colors.Init(FColor(50, 216, 255, 100), BoxVerts.Num());
                TArray<FProcMeshTangent> Tangents;
                ExistingBoundsBox->CreateMeshSection(0, BoxVerts, BoxTris, Normals, UV0, Colors, Tangents, false);
                if (IsValid(PlacementPreviewMaterial))
                {
                    ExistingBoundsBox->SetMaterial(0, PlacementPreviewMaterial);
                }
            }
        }
        if (IsValid(ExistingBoundsBox))
        {
            ExistingBoundsBox->SetHiddenInGame(false);
            ExistingBoundsBox->SetVisibility(true, true);
        }
        ++StyledCount;
    }
    else if (IsValid(ExistingBoundsBox))
    {
        ExistingBoundsBox->SetHiddenInGame(true);
        ExistingBoundsBox->SetVisibility(false, true);
    }

    PlacementPreviewStyledMeshCount = StyledCount;
}

void UGameManagerSubSystem::UpdatePlacementSilhouette()
{
    UWorld* const World = GetWorld();
    const FToolbarItem Item = GetSelectedToolbarItem();
    const bool bPlaceable = PlayMode == EPlayMode::Creator
        && bPlacementAimActive
        && !bItemListWindowOpen
        && bLastTraceHasPlacementLocation
        && Item.bAvailable
        && !Item.ModelReference.IsEmpty()
        && (Item.Kind == EToolbarItemKind::Prop || Item.Kind == EToolbarItemKind::Vehicle);

    if (!bPlaceable || !IsValid(World) || !World->IsGameWorld())
    {
        ClearPlacementSilhouette();
        return;
    }

    APlayerController* const PC = World->GetFirstPlayerController();
    const FRotator PreviewRot(0.0f, IsValid(PC) ? PC->GetControlRotation().Yaw : 0.0f, 0.0f);
    const FVector PreviewLoc = (Item.Kind == EToolbarItemKind::Vehicle)
        ? (LastPreviewLocation + FVector(0.0f, 0.0f, 20.0f))
        : LastPreviewLocation;

    // Vehicles are rejected by ADynamicActor::LoadDynamic(), so render a dedicated lightweight
    // translucent bounding-box guide mesh directly for vehicle placement previews.
    if (Item.Kind == EToolbarItemKind::Vehicle)
    {
        if (ADynamicActor* OldDynamic = PlacementPreviewActor.Get(); IsValid(OldDynamic))
        {
            OldDynamic->Destroy();
            PlacementPreviewActor.Reset();
        }

        AActor* VehiclePreview = PlacementVehiclePreviewActor.Get();
        if (!IsValid(VehiclePreview) || PlacementPreviewModelReference != Item.ModelReference)
        {
            if (IsValid(VehiclePreview))
            {
                VehiclePreview->Destroy();
            }
            PlacementVehiclePreviewActor.Reset();

            FActorSpawnParameters Params;
            Params.Owner = SessionOwner.Get();
            Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
            Params.ObjectFlags = RF_Transient;
            VehiclePreview = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform(PreviewRot, PreviewLoc), Params);
            if (!IsValid(VehiclePreview))
            {
                return;
            }

            UProceduralMeshComponent* BoxMesh = NewObject<UProceduralMeshComponent>(VehiclePreview, TEXT("VehiclePlacementGuideBox"));
            if (!IsValid(BoxMesh))
            {
                VehiclePreview->Destroy();
                return;
            }
            VehiclePreview->SetRootComponent(BoxMesh);
            BoxMesh->RegisterComponent();
            BoxMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
            BoxMesh->SetCollisionResponseToAllChannels(ECR_Ignore);
            BoxMesh->SetGenerateOverlapEvents(false);
            BoxMesh->SetCastShadow(false);
            BoxMesh->SetReceivesDecals(false);
            BoxMesh->SetCanEverAffectNavigation(false);
            BoxMesh->SetRenderCustomDepth(true);

            // Standard vehicle footprint guide box (approx. 3.6m x 1.8m x 1.35m, resting on ground).
            const FVector Min(-180.0f, -90.0f, 0.0f);
            const FVector Max(180.0f, 90.0f, 135.0f);
            const TArray<FVector> BoxVerts = {
                FVector(Min.X, Min.Y, Min.Z), FVector(Max.X, Min.Y, Min.Z),
                FVector(Max.X, Max.Y, Min.Z), FVector(Min.X, Max.Y, Min.Z),
                FVector(Min.X, Min.Y, Max.Z), FVector(Max.X, Min.Y, Max.Z),
                FVector(Max.X, Max.Y, Max.Z), FVector(Min.X, Max.Y, Max.Z)
            };
            const TArray<int32> BoxTris = {
                0, 2, 1, 0, 3, 2,
                4, 5, 6, 4, 6, 7,
                0, 1, 5, 0, 5, 4,
                2, 3, 7, 2, 7, 6,
                0, 4, 7, 0, 7, 3,
                1, 2, 6, 1, 6, 5
            };
            TArray<FVector> Normals;
            Normals.Init(FVector::UpVector, BoxVerts.Num());
            TArray<FVector2D> UV0;
            UV0.Init(FVector2D::ZeroVector, BoxVerts.Num());
            TArray<FColor> Colors;
            Colors.Init(FColor(50, 216, 255, 110), BoxVerts.Num());
            TArray<FProcMeshTangent> Tangents;
            BoxMesh->CreateMeshSection(0, BoxVerts, BoxTris, Normals, UV0, Colors, Tangents, false);

            EnsurePlacementPreviewMaterial();
            if (IsValid(PlacementPreviewMaterial))
            {
                BoxMesh->SetMaterial(0, PlacementPreviewMaterial);
            }

            PlacementVehiclePreviewActor = VehiclePreview;
            PlacementPreviewModelReference = Item.ModelReference;
        }

        VehiclePreview->SetActorHiddenInGame(false);
        VehiclePreview->SetActorLocationAndRotation(LastPreviewLocation, PreviewRot, false, nullptr, ETeleportType::TeleportPhysics);
        return;
    }

    if (AActor* OldVehiclePreview = PlacementVehiclePreviewActor.Get(); IsValid(OldVehiclePreview))
    {
        OldVehiclePreview->Destroy();
        PlacementVehiclePreviewActor.Reset();
    }

    ADynamicActor* PreviewActor = PlacementPreviewActor.Get();
    if (!IsValid(PreviewActor) || PlacementPreviewModelReference != Item.ModelReference)
    {
        ClearPlacementSilhouette();

        UModelDatabaseSubsystem* Database = GetGameInstance()
            ? GetGameInstance()->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
        FGuid UUID;
        FModelDefinition Definition;
        FString RuntimeReference;
        if (!Database || !Database->FindUUIDForReference(Item.ModelReference, UUID)
            || !Database->ResolveLoadable(UUID, Definition, RuntimeReference))
        {
            return;
        }

        FActorSpawnParameters Params;
        Params.Owner = SessionOwner.Get();
        Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
        Params.ObjectFlags = RF_Transient;
        PreviewActor = World->SpawnActor<ADynamicActor>(
            ADynamicActor::StaticClass(),
            FTransform(PreviewRot, PreviewLoc),
            Params);
        if (!IsValid(PreviewActor))
        {
            return;
        }

        PreviewActor->SetActorEnableCollision(false);
        PreviewActor->SetRenderOnlyMode(true);
        if (UMaterialInstanceDynamic* PreviewMat = EnsurePlacementPreviewMaterial())
        {
            PreviewActor->SetPreviewMaterialOverride(PreviewMat);
        }
        if (!PreviewActor->LoadDynamic(RuntimeReference, TEXT("PlacementPreview")))
        {
            PreviewActor->Destroy();
            return;
        }
        PlacementPreviewActor = PreviewActor;
        PlacementPreviewModelReference = Item.ModelReference;
        PlacementPreviewStyledMeshCount = 0;
    }

    PreviewActor->SetActorHiddenInGame(false);
    PreviewActor->SetActorLocationAndRotation(PreviewLoc, PreviewRot, false, nullptr, ETeleportType::TeleportPhysics);
    ApplySilhouetteStyleToPreviewActor(PreviewActor);
}

void UGameManagerSubSystem::ClearPlacementGridMesh()
{
    if (IsValid(PlacementGridComponent))
    {
        PlacementGridComponent->ClearAllMeshSections();
        PlacementGridComponent->SetHiddenInGame(true);
        PlacementGridComponent->SetVisibility(false, true);
    }

    bPlacementGridBuilt = false;
    CachedPlacementGridCenter = FVector::ZeroVector;
    CachedPlacementGridRadius = 0.0f;
}

static void AppendPlacementGridLine(const FVector& Start, const FVector& End, float Thickness, const FColor& LineColor, TArray<FVector>& Vertices, TArray<int32>& Triangles, TArray<FVector>& Normals, TArray<FVector2D>& UV0, TArray<FColor>& VertexColors, TArray<FProcMeshTangent>& Tangents)
{
    const FVector Axis = End - Start;
    const float Length = Axis.Size();
    if (Length <= KINDA_SMALL_NUMBER)
    {
        return;
    }

    const FVector Direction = Axis / Length;
    const FVector Reference = FMath::Abs(Direction.Z) < 0.95f ? FVector::UpVector : FVector::RightVector;
    const FVector Side = FVector::CrossProduct(Direction, Reference).GetSafeNormal() * Thickness;
    const FVector Up = FVector::CrossProduct(Side.GetSafeNormal(), Direction).GetSafeNormal() * Thickness;

    const int32 BaseIndex = Vertices.Num();
    Vertices.Add(Start - Side - Up);
    Vertices.Add(Start + Side - Up);
    Vertices.Add(Start + Side + Up);
    Vertices.Add(Start - Side + Up);
    Vertices.Add(End - Side - Up);
    Vertices.Add(End + Side - Up);
    Vertices.Add(End + Side + Up);
    Vertices.Add(End - Side + Up);

    const int32 FaceIndices[] =
    {
        0, 1, 5, 0, 5, 4,
        1, 2, 6, 1, 6, 5,
        2, 3, 7, 2, 7, 6,
        3, 0, 4, 3, 4, 7,
        0, 3, 2, 0, 2, 1,
        4, 5, 6, 4, 6, 7
    };
    for (int32 Index : FaceIndices)
    {
        Triangles.Add(BaseIndex + Index);
    }

    for (int32 VertexIndex = 0; VertexIndex < 8; ++VertexIndex)
    {
        Normals.Add(FVector::UpVector);
        UV0.Add(FVector2D::ZeroVector);
        VertexColors.Add(LineColor);
        Tangents.Add(FProcMeshTangent(Direction, false));
    }
}

void UGameManagerSubSystem::RebuildPlacementGridMesh(const FVector& Center, float Radius)
{
    if (!IsValid(PlacementGridComponent))
    {
        return;
    }

    const float Spacing = FMath::Max(1.0f, PlacementGridSpacing);
    const float BaseThickness = FMath::Max(0.25f, PlacementGridLineThickness * 0.65f);

    // Drastically simplified 3D placement guide: only the three center axes plus short 1m tick marks.
    // This preserves scale/orientation without the visually noisy volumetric/plane grid.
    const int32 FadeCells = 3;
    const float SafeRadius = FMath::Min(FMath::Max(Radius, Spacing), Spacing * static_cast<float>(FadeCells));
    const float FadeRadius = FMath::Max(Spacing, SafeRadius);

    TArray<FVector> Vertices;
    TArray<int32> Triangles;
    TArray<FVector> Normals;
    TArray<FVector2D> UV0;
    TArray<FColor> VertexColors;
    TArray<FProcMeshTangent> Tangents;

    constexpr int32 EstimatedLines = 27;
    Vertices.Reserve(EstimatedLines * 8);
    Triangles.Reserve(EstimatedLines * 36);
    Normals.Reserve(EstimatedLines * 8);
    UV0.Reserve(EstimatedLines * 8);
    VertexColors.Reserve(EstimatedLines * 8);
    Tangents.Reserve(EstimatedLines * 8);

    const FTransform ToLocal = PlacementGridComponent->GetComponentTransform().Inverse();
    auto ToLocalPosition = [&ToLocal](const FVector& WorldPosition)
    {
        return ToLocal.TransformPosition(WorldPosition);
    };

    auto AlphaForDistance = [FadeRadius](float Distance)
    {
        const float T = FMath::Clamp(Distance / FMath::Max(1.0f, FadeRadius), 0.0f, 1.0f);
        const float SmoothT = T * T * (3.0f - 2.0f * T);
        return FMath::Clamp(1.0f - SmoothT, 0.0f, 1.0f);
    };

    auto MakeColor = [](float Alpha, bool bAxis)
    {
        const float Brightness = bAxis ? 1.0f : FMath::Square(Alpha);
        FLinearColor LinearColor(
            0.02f + 0.18f * Brightness,
            0.04f + 0.28f * Brightness,
            0.05f + 0.35f * Brightness,
            Alpha);
        FColor Color = LinearColor.ToFColor(true);
        Color.A = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(255.0f * Alpha), 0, 255));
        return Color;
    };

    auto AppendGuideLine = [&](const FVector& WorldStart, const FVector& WorldEnd, float Distance, bool bAxis)
    {
        const float Alpha = bAxis ? 0.95f : AlphaForDistance(Distance) * 0.55f;
        if (Alpha <= 0.05f)
        {
            return;
        }

        const float Thickness = BaseThickness * (bAxis ? 1.3f : FMath::Lerp(0.45f, 0.8f, Alpha));
        AppendPlacementGridLine(ToLocalPosition(WorldStart), ToLocalPosition(WorldEnd), Thickness, MakeColor(Alpha, bAxis), Vertices, Triangles, Normals, UV0, VertexColors, Tangents);
    };

    const FVector AxisX(SafeRadius, 0.0f, 0.0f);
    const FVector AxisY(0.0f, SafeRadius, 0.0f);
    const FVector AxisZ(0.0f, 0.0f, SafeRadius);

    AppendGuideLine(Center - AxisX, Center + AxisX, 0.0f, true);
    AppendGuideLine(Center - AxisY, Center + AxisY, 0.0f, true);
    AppendGuideLine(Center - AxisZ, Center + AxisZ, 0.0f, true);

    const float TickHalfLength = Spacing * 0.075f;
    for (int32 Cell = -FadeCells; Cell <= FadeCells; ++Cell)
    {
        if (Cell == 0)
        {
            continue;
        }

        const float Offset = static_cast<float>(Cell) * Spacing;
        const float Distance = FMath::Abs(Offset);
        if (Distance > SafeRadius + KINDA_SMALL_NUMBER)
        {
            continue;
        }

        const FVector XTickCenter = Center + FVector(Offset, 0.0f, 0.0f);
        const FVector YTickCenter = Center + FVector(0.0f, Offset, 0.0f);
        const FVector ZTickCenter = Center + FVector(0.0f, 0.0f, Offset);

        AppendGuideLine(XTickCenter - FVector(0.0f, TickHalfLength, 0.0f), XTickCenter + FVector(0.0f, TickHalfLength, 0.0f), Distance, false);
        AppendGuideLine(YTickCenter - FVector(TickHalfLength, 0.0f, 0.0f), YTickCenter + FVector(TickHalfLength, 0.0f, 0.0f), Distance, false);
        AppendGuideLine(ZTickCenter - FVector(TickHalfLength, 0.0f, 0.0f), ZTickCenter + FVector(TickHalfLength, 0.0f, 0.0f), Distance, false);
    }

    PlacementGridComponent->ClearAllMeshSections();
    if (Vertices.Num() > 0)
    {
        PlacementGridComponent->CreateMeshSection(0, Vertices, Triangles, Normals, UV0, VertexColors, Tangents, false);
        if (PlacementGridMaterial)
        {
            PlacementGridComponent->SetMaterial(0, PlacementGridMaterial);
        }
    }

    CachedPlacementGridCenter = Center;
    CachedPlacementGridRadius = SafeRadius;
    bPlacementGridBuilt = true;
}


void UGameManagerSubSystem::AutoSaveScene()
{
    if (!bAutoSaveScene)
    {
        return;
    }

    SaveScene();
}

int32 UGameManagerSubSystem::CountExistingBaseName(const FString& BaseName, EPlacedObjectKind Kind) const
{
    int32 Count = 0;
    if (Kind == EPlacedObjectKind::Static)
    {
        for (const TWeakObjectPtr<AStaticActor>& StaticReference : SpawnedStatics)
        {
            const AStaticActor* Static = StaticReference.Get();
            if (IsValid(Static) && Static->GetBaseName().Equals(BaseName, ESearchCase::IgnoreCase))
            {
                ++Count;
            }
        }
    }
    else if (Kind == EPlacedObjectKind::Vehicle)
    {
        for (const TWeakObjectPtr<AVehiclePawn>& VehicleReference : SpawnedVehicles)
        {
            const AVehiclePawn* Vehicle = VehicleReference.Get();
            if (IsValid(Vehicle))
            {
                ++Count;
            }
        }
    }
    return Count;
}

FString UGameManagerSubSystem::MakeObjectName(const FString& BaseName, EPlacedObjectKind Kind) const
{
    const FString SafeBaseName = BaseName.IsEmpty() ? TEXT("GeneratedEntity") : BaseName;
    const int32 ExistingCount = CountExistingBaseName(SafeBaseName, Kind);
    return ExistingCount <= 0
        ? SafeBaseName
        : FString::Printf(TEXT("%s.%03d"), *SafeBaseName, ExistingCount);
}

void UGameManagerSubSystem::InputPrimaryPressed()
{
    if (bItemListWindowOpen)
    {
        return;
    }

    FHitResult Hit;
    FVector Location;
    const bool bHasPlacementLocation = TracePlacementLocation(Location, Hit);
    const FToolbarItem Item = GetSelectedToolbarItem();
    const bool bVehiclePlacement = CurrentMode == EToolMode::PlaceVehicle
        || Item.Kind == EToolbarItemKind::Vehicle;
    if (!bVehiclePlacement)
    {
        Location = ApplyGridSnap(Location);
    }

    switch (Item.Kind)
    {
    case EToolbarItemKind::Static:
        CurrentMode = EToolMode::None;
        LastSaveMessage = TEXT("Static world models cannot be placed as items.");
        break;
    case EToolbarItemKind::Vehicle:
        if (!bPlacementAimActive)
        {
            LastSaveMessage = TEXT("Right-click to aim before placing a vehicle.");
        }
        else if (bHasPlacementLocation)
        {
            FacePlayerCharacterTowardAim(&Location);
            PlaceVehicle(Location, Item.ModelReference);
        }
        else
        {
            LastSaveMessage = TEXT("Could not resolve the center-crosshair location for vehicle placement.");
        }
        break;
    case EToolbarItemKind::Prop:
        if (!bPlacementAimActive)
        {
            LastSaveMessage = TEXT("Right-click to aim before placing a prop.");
        }
        else if (bHasPlacementLocation)
        {
            FacePlayerCharacterTowardAim(&Location);
            PlaceProp(Location, Item.ModelReference);
        }
        else
        {
            LastSaveMessage = TEXT("Could not resolve the center-crosshair location for prop placement.");
        }
        break;
    case EToolbarItemKind::Weapon:
        if (IsValid(EquippedWeapon))
        {
            if (!EquippedWeapon->IsTemporarilyStowed())
            {
                APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr;
                const ACharacterController* CharCtrl = IsValid(PC) ? Cast<ACharacterController>(PC->GetPawn()) : nullptr;
                if (IsValid(CharCtrl) && CharCtrl->IsAiming())
                {
                    FacePlayerCharacterTowardAim(bHasPlacementLocation ? &Location : nullptr);
                }
                EquippedWeapon->Fire(PC);
            }
        }
        else
        {
            EquipCurrentWeapon();
        }
        break;
    case EToolbarItemKind::None:
    default:
        if (CurrentMode == EToolMode::PlaceStatic)
        {
            CurrentMode = EToolMode::None;
        }
        else if (CurrentMode == EToolMode::PlaceVehicle && bPlacementAimActive && bHasPlacementLocation)
        {
            FacePlayerCharacterTowardAim(&Location);
            PlaceVehicle(Location, Item.ModelReference);
        }
        else if (IsValid(EquippedWeapon))
        {
            if (!EquippedWeapon->IsTemporarilyStowed())
            {
                APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr;
                const ACharacterController* CharCtrl = IsValid(PC) ? Cast<ACharacterController>(PC->GetPawn()) : nullptr;
                if (IsValid(CharCtrl) && CharCtrl->IsAiming())
                {
                    FacePlayerCharacterTowardAim(bHasPlacementLocation ? &Location : nullptr);
                }
                EquippedWeapon->Fire(PC);
            }
        }
        else if (UWorld* World = GetWorld())
        {
            if (APlayerController* PC = World->GetFirstPlayerController())
            {
                if (ACharacterController* CharacterPawn = Cast<ACharacterController>(PC->GetPawn()))
                {
                    if (CharacterPawn->TriggerPunch())
                    {
                        FacePlayerCharacterTowardAim(bHasPlacementLocation ? &Location : nullptr);
                    }
                }
            }
        }
        break;
    }

    NotifyStateChanged();
}

void UGameManagerSubSystem::SetPlacementAimActive(const bool bActive)
{
    bool bEffectiveActive = bActive;
    if (bEffectiveActive)
    {
        if (UWorld* World = GetWorld())
        {
            if (APlayerController* PC = World->GetFirstPlayerController())
            {
                if (ACharacterController* CharacterPawn = Cast<ACharacterController>(PC->GetPawn()))
                {
                    if (const UCharacterComponent* CharacterState = CharacterPawn->GetCharacterComponent();
                        IsValid(CharacterState) && CharacterState->IsRagdollTransitionInProgress())
                    {
                        bEffectiveActive = false;
                    }
                }
            }
        }
    }

    if (bPlacementAimActive == bEffectiveActive)
    {
        return;
    }

    bPlacementAimActive = bEffectiveActive;
    if (!bPlacementAimActive)
    {
        ClearPlacementGridMesh();
        ClearPlacementSilhouette();
    }
    else
    {
        UpdatePlacementGrid();
        UpdatePlacementSilhouette();
    }
    NotifyStateChanged();
}

void UGameManagerSubSystem::TogglePlacementAim()
{
    SetPlacementAimActive(!bPlacementAimActive);
}

void UGameManagerSubSystem::InputSecondaryAction()
{
    if (!bItemListWindowOpen)
    {
        TogglePlacementAim();
    }
}

void UGameManagerSubSystem::InputInteractAction()
{
    if (UWorld* World = GetWorld())
    {
        if (UV3DScriptSubsystem* ScriptSub = World->GetSubsystem<UV3DScriptSubsystem>())
        {
            if (APlayerController* PC = UGameplayStatics::GetPlayerController(World, 0); IsValid(PC))
            {
                FVector CamLoc = FVector::ZeroVector;
                FRotator CamRot = FRotator::ZeroRotator;
                PC->GetPlayerViewPoint(CamLoc, CamRot);
                if (!CamLoc.ContainsNaN() && !CamRot.ContainsNaN())
                {
                    FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(LuaInteractTrace), true);
                    APawn* PlayerPawn = PC->GetPawn();
                    if (IsValid(PlayerPawn))
                    {
                        QueryParams.AddIgnoredActor(PlayerPawn);
                    }
                    FHitResult Hit;
                    const FVector TraceEnd = CamLoc + CamRot.Vector() * 400.0;
                    if (World->LineTraceSingleByChannel(Hit, CamLoc, TraceEnd, ECC_Visibility, QueryParams)
                        && IsValid(Hit.GetActor()))
                    {
                        FacePlayerCharacterTowardAim(&Hit.ImpactPoint);
                        if (ScriptSub->TriggerInteractOnActor(Hit.GetActor(), PlayerPawn))
                        {
                            return;
                        }
                    }
                }
            }
        }
    }
    TryEnterOrExitVehicle();
}

void UGameManagerSubSystem::InputToggleFirstPersonAction()
{
    ToggleFirstPerson();
}

void UGameManagerSubSystem::InputToolbarScrollAction(float ScrollValue)
{
    ScrollToolbarSelection(ScrollValue);
}

void UGameManagerSubSystem::InputToggleItemListAction()
{
    ToggleItemListWindow();
}

void UGameManagerSubSystem::InputToggleSnapModeAction()
{
    ToggleSnap();
}

void UGameManagerSubSystem::InputVehicleMoveAction(const FVector2D& MoveValue)
{
    APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr;
    if (AVehiclePawn* Vehicle = PC ? Cast<AVehiclePawn>(PC->GetPawn()) : nullptr)
    {
        Vehicle->SetDriveInput(MoveValue.Y, MoveValue.X);
    }
}

void UGameManagerSubSystem::InputVehicleThrottleAction(float Throttle)
{
    APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr;
    if (AVehiclePawn* Vehicle = PC ? Cast<AVehiclePawn>(PC->GetPawn()) : nullptr)
    {
        Vehicle->SetThrottleInput(Throttle);
    }
}

void UGameManagerSubSystem::InputVehicleSteeringAction(float Steering)
{
    APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr;
    if (AVehiclePawn* Vehicle = PC ? Cast<AVehiclePawn>(PC->GetPawn()) : nullptr)
    {
        Vehicle->SetSteeringInput(Steering);
    }
}

void UGameManagerSubSystem::SelectCurrentTraceLocation()
{
    InputPrimaryPressed();
}

void UGameManagerSubSystem::ConfirmCurrentPendingLocation()
{
    InputPrimaryPressed();
}

void UGameManagerSubSystem::FacePlayerCharacterTowardAim(const FVector* OptionalWorldTarget) const
{
    if (!bPlacementAimActive)
    {
        return;
    }
    const UWorld* World = GetWorld();
    const APlayerController* PC = IsValid(World) ? World->GetFirstPlayerController() : nullptr;
    ACharacterController* CharCtrl = IsValid(PC) ? Cast<ACharacterController>(PC->GetPawn()) : nullptr;
    if (!IsValid(CharCtrl))
    {
        return;
    }
    if (OptionalWorldTarget != nullptr && !OptionalWorldTarget->ContainsNaN())
    {
        CharCtrl->FaceWorldLocation(*OptionalWorldTarget);
        return;
    }
    FVector CamLoc = FVector::ZeroVector;
    FRotator CamRot = FRotator::ZeroRotator;
    PC->GetPlayerViewPoint(CamLoc, CamRot);
    if (!CamRot.ContainsNaN())
    {
        CharCtrl->FaceAimDirection(CamRot.Vector());
    }
}

void UGameManagerSubSystem::PlaceVehicle(const FVector& Location, const FString& ModelReference)
{
    UWorld* const World = GetWorld();
    if (!IsValid(World) || !World->IsGameWorld())
    {
        LastSaveMessage = TEXT("Vehicle placement was skipped because no active game world is available.");
        return;
    }

    UModelDatabaseSubsystem* Database = GetGameInstance()
        ? GetGameInstance()->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    FGuid UUID;
    FModelDefinition Definition;
    FString RuntimeReference;
    if (!Database || !Database->FindUUIDForReference(ModelReference, UUID)
        || !Database->ResolveLoadable(UUID, Definition, RuntimeReference)
        || Definition.ModelType != EModelDefinitionType::Dynamic
        || !Definition.IsVehicle())
    {
        LastSaveMessage = TEXT("The built vehicle model reference is invalid.");
        return;
    }

    FActorSpawnParameters Params;
    Params.Owner = SessionOwner.Get();
    Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AdjustIfPossibleButAlwaysSpawn;
    APlayerController* const PlayerController = World->GetFirstPlayerController();
    const FRotator SpawnRot = FRotator(
        0.0f,
        PlayerController ? PlayerController->GetControlRotation().Yaw : 0.0f,
        0.0f);
    UClass* VehicleSpawnClass = VehiclePawnClass ? VehiclePawnClass.Get() : AVehiclePawn::StaticClass();
    const FVector SpawnLocation = Location + FVector(0.0f, 0.0f, 220.0f);
    AVehiclePawn* Vehicle = World->SpawnActor<AVehiclePawn>(
        VehicleSpawnClass,
        FTransform(SpawnRot, SpawnLocation),
        Params);
    if (!IsValid(Vehicle) && VehicleSpawnClass != AVehiclePawn::StaticClass())
    {
        UE_LOG(LogTemp, Warning,
            TEXT("Configured vehicle actor class failed to spawn; retrying with native AVehiclePawn. Class=%s"),
            *GetNameSafe(VehicleSpawnClass));
        Vehicle = World->SpawnActor<AVehiclePawn>(
            AVehiclePawn::StaticClass(),
            FTransform(SpawnRot, SpawnLocation),
            Params);
    }
    if (!IsValid(Vehicle))
    {
        LastSaveMessage = TEXT("Failed to spawn the vehicle actor.");
        return;
    }

    const FString VehicleBaseName = Definition.Name;
    const FString VehicleObjectName = MakeObjectName(VehicleBaseName, EPlacedObjectKind::Vehicle);
    if (!Vehicle->LoadVehicleModel(RuntimeReference, VehicleObjectName))
    {
        Vehicle->Destroy();
        LastSaveMessage = TEXT("The vehicle actor was removed because its model could not be loaded.");
        return;
    }

    SpawnedVehicles.Add(TWeakObjectPtr<AVehiclePawn>(Vehicle));
    UWorldObjectStreamingSubsystem* Chunks =
        World->GetSubsystem<UWorldObjectStreamingSubsystem>();
    if (!Chunks || !Chunks->RegisterPlacedObject(Vehicle, UUID))
    {
        SpawnedVehicles.Pop(EAllowShrinking::No);
        Vehicle->Destroy();
        LastSaveMessage = TEXT("Vehicle placement was deferred because the target chunk or model UUID is not ready yet.");
        return;
    }
    LastSaveMessage = TEXT("glTF vehicle placed. Press F to enter.");
}

void UGameManagerSubSystem::PlaceProp(const FVector& Location, const FString& ModelReference)
{
    UWorld* const World = GetWorld();
    if (!IsValid(World) || !World->IsGameWorld())
    {
        LastSaveMessage = TEXT("Prop placement was skipped because no active game world is available.");
        return;
    }

    UModelDatabaseSubsystem* Database = GetGameInstance()
        ? GetGameInstance()->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    FGuid UUID;
    FModelDefinition Definition;
    FString RuntimeReference;
    if (!Database || !Database->FindUUIDForReference(ModelReference, UUID)
        || !Database->ResolveLoadable(UUID, Definition, RuntimeReference)
        || !Definition.IsProp())
    {
        LastSaveMessage = TEXT("The built prop model reference is invalid.");
        return;
    }

    FActorSpawnParameters Params;
    Params.Owner = SessionOwner.Get();
    Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AdjustIfPossibleButAlwaysSpawn;
    APlayerController* const PlayerController = World->GetFirstPlayerController();
    const FRotator SpawnRot = FRotator(
        0.0f,
        PlayerController ? PlayerController->GetControlRotation().Yaw : 0.0f,
        0.0f);
    UClass* PropSpawnClass = DynamicActorClass ? DynamicActorClass.Get() : ADynamicActor::StaticClass();
    ADynamicActor* PropActor = World->SpawnActor<ADynamicActor>(
        PropSpawnClass,
        FTransform(SpawnRot, Location),
        Params);
    if (!IsValid(PropActor) && PropSpawnClass != ADynamicActor::StaticClass())
    {
        PropActor = World->SpawnActor<ADynamicActor>(
            ADynamicActor::StaticClass(),
            FTransform(SpawnRot, Location),
            Params);
    }
    if (!IsValid(PropActor))
    {
        LastSaveMessage = TEXT("Failed to spawn the prop actor.");
        return;
    }

    const FString PropObjectName = FString::Printf(TEXT("%s_%d"), *Definition.Name, SpawnedProps.Num() + 1);
    if (!PropActor->LoadDynamic(RuntimeReference, PropObjectName))
    {
        PropActor->Destroy();
        LastSaveMessage = TEXT("The prop actor was removed because its model could not be loaded.");
        return;
    }

    SpawnedProps.Add(TWeakObjectPtr<ADynamicActor>(PropActor));
    UWorldObjectStreamingSubsystem* Chunks = World->GetSubsystem<UWorldObjectStreamingSubsystem>();
    if (!Chunks || !Chunks->RegisterPlacedObject(PropActor, UUID))
    {
        SpawnedProps.Pop(EAllowShrinking::No);
        PropActor->Destroy();
        LastSaveMessage = TEXT("Prop placement was deferred because the target chunk or model UUID is not ready yet.");
        return;
    }
    LastSaveMessage = FString::Printf(TEXT("Prop placed: %s"),
        *(Definition.DisplayName.IsEmpty() ? Definition.Name : Definition.DisplayName));
}


void UGameManagerSubSystem::TryEnterOrExitVehicle()
{
    APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr;
    if (!IsValid(PC))
    {
        return;
    }

    if (AVehiclePawn* CurrentVehicle = Cast<AVehiclePawn>(PC->GetPawn()))
    {
        CurrentVehicle->ExitVehicle();
        return;
    }

    APawn* CurrentPawn = PC->GetPawn();
    if (ACharacterController* CharacterPawn = Cast<ACharacterController>(CurrentPawn))
    {
        if (UCharacterComponent* CharacterState = CharacterPawn->GetCharacterComponent())
        {
            if (CharacterState->IsRagdollActive() || CharacterState->IsGettingUp())
            {
                LastSaveMessage = TEXT("Vehicles cannot be entered while ragdolled.");
                NotifyStateChanged();
                return;
            }
        }
    }

    if (!IsValid(CurrentPawn) && !IsValid(PC->PlayerCameraManager))
    {
        return;
    }
    const FVector Origin = IsValid(CurrentPawn)
        ? CurrentPawn->GetActorLocation()
        : PC->PlayerCameraManager->GetCameraLocation();
    if (Origin.ContainsNaN())
    {
        return;
    }
    AVehiclePawn* BestVehicle = nullptr;
    float BestDistSq = FMath::Square(VehicleEnterDistance);

    CompactTrackedEntityReferences();
    for (const TWeakObjectPtr<AVehiclePawn>& VehicleReference : SpawnedVehicles)
    {
        AVehiclePawn* Vehicle = VehicleReference.Get();
        if (!IsValid(Vehicle) || Vehicle->IsOccupied() || Vehicle->IsAutonomousDriving())
        {
            continue;
        }
        const float DistSq = FVector::DistSquared(Origin, Vehicle->GetActorLocation());
        if (DistSq < BestDistSq)
        {
            BestDistSq = DistSq;
            BestVehicle = Vehicle;
        }
    }

    if (IsValid(BestVehicle) && !BestVehicle->EnterVehicle(PC, CurrentPawn))
    {
        LastSaveMessage = TEXT("The vehicle cannot be entered in the current state.");
        NotifyStateChanged();
    }
}
bool UGameManagerSubSystem::SaveScene()
{
    check(IsInGameThread());
    if (const UWorld* World = GetWorld(); World && World->GetNetMode() == NM_Client) return false;
    UWorldObjectStreamingSubsystem* Chunks = GetWorld() ? GetWorld()->GetSubsystem<UWorldObjectStreamingSubsystem>() : nullptr;
    if (!Chunks || !Chunks->IsRunning())
    {
        LastSaveMessage = TEXT("Save request skipped because chunk streaming is not ready.");
        return false;
    }
    if (!bSavedSceneLoaded || bSavedSceneLoadFailed)
    {
        LastSaveMessage = TEXT("Save request skipped while saved entities are unavailable.");
        return false;
    }
    Chunks->RequestObjectCheckpoint();
    const bool bPlayerQueued = SavePlayerData();
    LastSaveMessage = bPlayerQueued
        ? TEXT("Player state and modified objects queued for .dat persistence.")
        : TEXT("Player save unavailable while the initial spawn is unresolved.");
    NotifyStateChanged();
    return bPlayerQueued;
}

FString UGameManagerSubSystem::GetProjectsRootPath()
{
    return V3DSimulatorProjectWorkspace::ProjectsRoot();
}

FString UGameManagerSubSystem::GetResourcesRootPath()
{
    V3DSimulatorProjectWorkspace::EnsureWorkspaceRoots();
    return V3DSimulatorPaths::ModulesRoot();
}

void UGameManagerSubSystem::GetProjectSummaries(
    TArray<FV3DSimulatorProjectSummary>& OutProjects) const
{
    check(IsInGameThread());
    FString Error;
    if (!V3DSimulatorProjectRepository::ListProjects(OutProjects, Error) && !Error.IsEmpty())
    {
        UE_LOG(LogTemp, Warning, TEXT("Project listing failed: %s"), *Error);
    }
}

bool UGameManagerSubSystem::CreateProject(
    const FString& ProjectName,
    const EV3DSimulatorProjectType ProjectType)
{
    check(IsInGameThread());
    if (IsProjectBuildInProgress())
    {
        LastSaveMessage = TEXT("A project cannot be created while another build is active.");
        NotifyStateChanged();
        return false;
    }
    FString Error;
    const bool bCreated = V3DSimulatorProjectRepository::CreateProject(ProjectName, ProjectType, Error);
    LastSaveMessage = bCreated
        ? FString::Printf(TEXT("%s project created: %s"), *V3DSimulatorProjectTypes::ToString(ProjectType), *ProjectName)
        : Error;
    NotifyStateChanged();
    return bCreated;
}

bool UGameManagerSubSystem::GetProjectConfigurationByName(
    const FString& ProjectName,
    EV3DSimulatorProjectType& OutProjectType,
    bool& bOutAllowProjectAssets,
    FString& OutDisplayName) const
{
    OutProjectType = EV3DSimulatorProjectType::World;
    bOutAllowProjectAssets = false;
    OutDisplayName.Reset();
    FV3DSimulatorProjectConfig Config;
    FString Error;
    if (!V3DSimulatorProjectRepository::LoadProject(ProjectName, Config, nullptr, Error)) return false;
    OutProjectType = Config.ProjectType;
    bOutAllowProjectAssets = Config.bAllowProjectAssets;
    OutDisplayName = Config.GetDisplayName(ProjectName);
    return true;
}

bool UGameManagerSubSystem::SetProjectTypeByName(
    const FString& ProjectName,
    const EV3DSimulatorProjectType ProjectType)
{
    check(IsInGameThread());
    if (IsProjectBuildInProgress()) return false;
    FString Error;
    const bool bChanged = V3DSimulatorProjectRepository::SetProjectType(ProjectName, ProjectType, Error);
    LastSaveMessage = bChanged
        ? FString::Printf(TEXT("Project type changed to %s. Rebuild required."), *V3DSimulatorProjectTypes::ToString(ProjectType))
        : Error;
    NotifyStateChanged();
    return bChanged;
}

bool UGameManagerSubSystem::SetWorldProjectAssetsAllowedByName(
    const FString& ProjectName,
    const bool bAllowed)
{
    check(IsInGameThread());
    if (IsProjectBuildInProgress()) return false;
    FString Error;
    const bool bChanged = V3DSimulatorProjectRepository::SetWorldProjectAssetsAllowed(ProjectName, bAllowed, Error);
    LastSaveMessage = bChanged
        ? FString::Printf(TEXT("Project assets are now %s for this world. Rebuild required."), bAllowed ? TEXT("enabled") : TEXT("disabled"))
        : Error;
    NotifyStateChanged();
    return bChanged;
}

bool UGameManagerSubSystem::BuildProjectByName(const FString& ProjectName)
{
    check(IsInGameThread());
    FString SafeName;
    if (!V3DSimulatorProjectWorkspace::NormalizeProjectName(ProjectName, SafeName)
        || ProjectBuild.bInProgress || !ProjectBuild.Root.IsEmpty())
    {
        LastSaveMessage = (ProjectBuild.bInProgress || !ProjectBuild.Root.IsEmpty())
            ? TEXT("Another project build is already in progress.")
            : TEXT("The project name is invalid.");
        NotifyStateChanged();
        return false;
    }

    const FString ProjectRoot = V3DSimulatorProjectWorkspace::ProjectRoot(SafeName);
    const FString ProjectResourcesRoot = V3DSimulatorProjectWorkspace::ProjectResourcesRoot(SafeName);
    const FString ConfigPath = V3DSimulatorProjectWorkspace::ConfigPath(SafeName);
    if (ProjectRoot.IsEmpty() || ProjectResourcesRoot.IsEmpty()
        || !IFileManager::Get().DirectoryExists(*ProjectRoot)
        || !IFileManager::Get().FileExists(*ConfigPath)
        || !V3DSimulatorProjectWorkspace::EnsureProjectDirectories(SafeName)
        || !IFileManager::Get().DirectoryExists(*ProjectResourcesRoot))
    {
        LastSaveMessage = TEXT("The project requires Projects/<Project>/project.json and Projects/<Project>/resources/.");
        NotifyStateChanged();
        return false;
    }

    UModelDatabaseSubsystem* Database = GetGameInstance()
        ? GetGameInstance()->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    if (!Database)
    {
        LastSaveMessage = TEXT("The project model database subsystem is unavailable.");
        NotifyStateChanged();
        return false;
    }

    const uint64 BuildGeneration = ++ProjectBuild.Generation;
    ProjectBuild.Root = ProjectRoot;
    ProjectBuild.Name = SafeName;
    ProjectBuild.Type = EV3DSimulatorProjectType::World;
    ProjectBuild.Progress = 0.01f;
    LastSaveMessage = FString::Printf(TEXT("Validating project configuration: %s"), *SafeName);
    OnProjectBuildProgress.Broadcast(ProjectBuild.Progress);
    NotifyStateChanged();

    if (ProjectBuild.Generation != BuildGeneration) return false;
    TSet<FName> BuiltinPhysNames;
    if (const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
    {
        for (const auto& Pair : Registry->BuiltinPhysicalMaterials)
        {
            const FString Trimmed = Pair.Key.TrimStartAndEnd();
            if (!Trimmed.IsEmpty()) BuiltinPhysNames.Add(FName(*Trimmed));
        }
    }
    TWeakObjectPtr<UGameManagerSubSystem> WeakThis(this);
    const bool bQueued = FSafeFileIO::RunTrackedWorker(
        [WeakThis, ProjectRoot, SafeName, ConfigPath, BuildGeneration, BuiltinPhysNames = MoveTemp(BuiltinPhysNames)]()
    {
        FString ConfigJson;
        FV3DProjectScripts Scripts;
        FV3DWorldSurfaceConfig SurfaceConfig;
        FV3DEnvironmentConfig EnvironmentConfig;
        FV3DWorldFogConfig FogConfig;
        FString ValidationError;
        FV3DSimulatorProjectConfig ProjectConfig;
        TSharedPtr<FJsonObject> Canonical;
        if (V3DSimulatorProjectConfig::Load(
                ConfigPath, SafeName, ProjectConfig, &Canonical, ValidationError)
            && Canonical.IsValid()
            && FV3DProjectScripts::Load(ProjectRoot, Scripts, ValidationError)
            && Scripts.Parse(SurfaceConfig, ValidationError, &BuiltinPhysNames)
            && FV3DEnvironmentConfig::Parse(Canonical, EnvironmentConfig, ValidationError)
            && FV3DWorldFogConfig::Load(ProjectRoot, FogConfig, ValidationError))
        {
            // Compile configs/environments.json into the existing immutable config member. The three-script
            // archive layout and authored project.json stay unchanged, including older worlds.
            Canonical->SetObjectField(TEXT("Fog"), FogConfig.ToJson());
            const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
                TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&ConfigJson);
            if (!FJsonSerializer::Serialize(Canonical.ToSharedRef(), Writer) || ConfigJson.IsEmpty())
            {
                ValidationError = TEXT("Project project.json could not be serialized for the archive.");
            }
        }

        FSafeFileIO::DispatchTrackedGameThread(
            [WeakThis, ProjectRoot, SafeName, ProjectConfig, BuildGeneration,
                ConfigJson = MoveTemp(ConfigJson), Scripts = MoveTemp(Scripts), SurfaceConfig = MoveTemp(SurfaceConfig),
                ValidationError = MoveTemp(ValidationError)]() mutable
        {
            UGameManagerSubSystem* StrongThis = WeakThis.Get();
            if (!IsValid(StrongThis) || StrongThis->ProjectBuild.Generation != BuildGeneration
                || StrongThis->ProjectBuild.Root != ProjectRoot)
            {
                return;
            }
            if (!ValidationError.IsEmpty())
            {
                StrongThis->ProjectBuild.Reset();
                StrongThis->LastSaveMessage = ValidationError;
                StrongThis->OnProjectBuildCompleted.Broadcast(false, StrongThis->LastSaveMessage);
                StrongThis->NotifyStateChanged();
                return;
            }

            UModelDatabaseSubsystem* Database = StrongThis->GetGameInstance()
                ? StrongThis->GetGameInstance()->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
            if (!Database)
            {
                StrongThis->ProjectBuild.Reset();
                StrongThis->LastSaveMessage = TEXT("The project model database subsystem is unavailable.");
                StrongThis->OnProjectBuildCompleted.Broadcast(false, StrongThis->LastSaveMessage);
                StrongThis->NotifyStateChanged();
                return;
            }

            StrongThis->ProjectBuild.Type = ProjectConfig.ProjectType;
            StrongThis->ProjectBuild.bAutoDetectLinkedInstances = ProjectConfig.bAutoDetectLinkedInstances;
            StrongThis->ProjectBuild.ConfigJson = MoveTemp(ConfigJson);
            StrongThis->ProjectBuild.Scripts = MoveTemp(Scripts);
            StrongThis->ProjectBuild.SurfaceConfig = MoveTemp(SurfaceConfig);
            StrongThis->ProjectBuild.Progress = FMath::Max(StrongThis->ProjectBuild.Progress, 0.03f);
            StrongThis->OnProjectBuildProgress.Broadcast(StrongThis->ProjectBuild.Progress);
            FV3DRuntimeSafety::ResetRecoverableFailures();
            StrongThis->LastSaveMessage = FString::Printf(
                TEXT("Indexing %s project assets: %s"),
                *V3DSimulatorProjectTypes::ToString(ProjectConfig.ProjectType), *SafeName);
            StrongThis->NotifyStateChanged();
            if (StrongThis->ProjectBuild.Generation != BuildGeneration) return;
            Database->InitializeForAuthoringProject(
                ProjectRoot, FModelDatabaseReady::CreateLambda(
                    [WeakThis, BuildGeneration](const bool bReady, const FString& Error)
            {
                UGameManagerSubSystem* InnerThis = WeakThis.Get();
                if (!IsValid(InnerThis) || InnerThis->ProjectBuild.Generation != BuildGeneration)
                {
                    return;
                }
                if (!bReady)
                {
                    InnerThis->ProjectBuild.Reset();
                    InnerThis->LastSaveMessage = FString::Printf(TEXT("Project validation failed: %s"), *Error);
                    InnerThis->OnProjectBuildCompleted.Broadcast(false, InnerThis->LastSaveMessage);
                    InnerThis->NotifyStateChanged();
                    return;
                }
                InnerThis->ProjectBuild.Progress = FMath::Max(InnerThis->ProjectBuild.Progress, 0.05f);
                InnerThis->OnProjectBuildProgress.Broadcast(InnerThis->ProjectBuild.Progress);
                if (InnerThis->ProjectBuild.Generation == BuildGeneration) InnerThis->BuildActiveProjectArchive();
            }));
        });
    });

    if (!bQueued)
    {
        ProjectBuild.Reset();
        LastSaveMessage = TEXT("The project build worker queue is shutting down.");
        NotifyStateChanged();
        return false;
    }
    return true;
}

void UGameManagerSubSystem::BuildActiveProjectArchive()
{
    UWorld* World = GetWorld();
    if (!World || World->GetNetMode() == NM_Client)
    {
        const FString Message = TEXT("Project build can run only in an authoritative server or single-player world.");
        LastSaveMessage = Message;
        OnProjectBuildCompleted.Broadcast(false, Message);
        ProjectBuild.Reset();
        NotifyStateChanged();
        return;
    }

    if (ProjectBuild.bInProgress)
    {
        const FString Message = TEXT("A project archive build is already in progress.");
        LastSaveMessage = Message;
        NotifyStateChanged();
        return;
    }

    UModelDatabaseSubsystem* ModelDatabase = GetGameInstance()
        ? GetGameInstance()->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    if (!ModelDatabase || !ModelDatabase->IsReady())
    {
        const FString Message = TEXT("The project archive cannot be built because the source model index is not ready.");
        LastSaveMessage = Message;
        OnProjectBuildCompleted.Broadcast(false, Message);
        ProjectBuild.Reset();
        NotifyStateChanged();
        return;
    }
    if (ModelDatabase->IsBuiltWorld())
    {
        const FString Message = TEXT("Source rebuild was refused because a verified runtime archive is already open.");
        LastSaveMessage = Message;
        OnProjectBuildCompleted.Broadcast(false, Message);
        ProjectBuild.Reset();
        NotifyStateChanged();
        return;
    }

    ProjectBuild.bInProgress = true;
    ProjectBuild.Cancellation = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
    ProjectBuild.bCommitInFlight = false;
    ProjectBuild.Progress = FMath::Max(ProjectBuild.Progress, 0.05f);
    ProjectBuild.TotalModels = 0;
    ProjectBuild.CompletedModels = 0;
    ProjectBuild.FailedModels = 0;
    ProjectBuild.NextModelIndex = 0;
    ProjectBuild.PendingModels.Empty();
    ProjectBuild.CompletedModelsData.Empty();
    ActiveProjectBuildTask = nullptr;
    OnProjectBuildProgress.Broadcast(ProjectBuild.Progress);

    TArray<FModelDefinition> Definitions;
    ModelDatabase->GetDefinitions(Definitions);
    ModelDatabase->GetSoundDefinitions(ProjectBuild.PendingSounds);
    // Validate references before decoding any large GLB. Runtime does not depend on loose WAVs.
    if (ProjectBuild.Type == EV3DSimulatorProjectType::World)
    {
        FString Error;
        TSet<FGuid> Available;
        for (const auto& Sound : ProjectBuild.PendingSounds) Available.Add(Sound.UUID);
        if (!ProjectBuild.SurfaceConfig.ValidateSounds(Available, Error))
        {
            CompleteProjectArchiveBuild(false, FString(), Error);
            return;
        }
    }
    ProjectBuild.PendingSoundJson.Reserve(ProjectBuild.PendingSounds.Num());
    for (const FSoundDefinition& Sound : ProjectBuild.PendingSounds)
    {
        FString SoundJson;
        FString SoundError;
        if (!ModelDatabase->GetSoundDefinitionJson(Sound.UUID, SoundJson, &SoundError) || SoundJson.IsEmpty())
        {
            CompleteProjectArchiveBuild(false, FString(), FString::Printf(
                TEXT("Sound definition could not be prepared. Sound=%s Reason=%s"),
                *Sound.DisplayName, *SoundError));
            return;
        }
        ProjectBuild.PendingSoundJson.Add(Sound.UUID, MoveTemp(SoundJson));
    }
    ProjectBuild.PendingModels.Reserve(Definitions.Num());
    FString TypeMismatchError;
    for (const FModelDefinition& Definition : Definitions)
    {
        const FString ModelPath = GlbValidation::NormalizePath(Definition.GlbPath);
        if (ModelPath.IsEmpty()) continue;

        if (!V3DSimulatorProjectBuildPolicy::AllowsModelType(ProjectBuild.Type, Definition.ModelType))
        {
            TypeMismatchError = FString::Printf(
                TEXT("ProjectType=%s does not allow model '%s' with ModelType=%s."),
                *V3DSimulatorProjectTypes::ToString(ProjectBuild.Type),
                *Definition.DisplayName,
                *V3DSimulatorModelTypes::ToString(Definition.ModelType));
            break;
        }
        ProjectBuild.PendingModels.Add(Definition);
    }

    if (!TypeMismatchError.IsEmpty())
    {
        CompleteProjectArchiveBuild(false, FString(), TypeMismatchError);
        return;
    }

    ProjectBuild.TotalModels = ProjectBuild.PendingModels.Num();

    // Reserve five percent for setup and the last five percent for archive verification/publish.
    ProjectBuild.Progress = FMath::Max(ProjectBuild.Progress, 0.05f);
    OnProjectBuildProgress.Broadcast(ProjectBuild.Progress);

    LastSaveMessage = FString::Printf(
        TEXT("%s project build started: %d model(s), %d sound(s)"),
        *V3DSimulatorProjectTypes::ToString(ProjectBuild.Type),
        ProjectBuild.TotalModels, ProjectBuild.PendingSounds.Num());
    NotifyStateChanged();

    if (ProjectBuild.TotalModels > 0)
    {
        World->GetTimerManager().SetTimer(
            ProjectBuildProgressTimerHandle,
            this,
            &UGameManagerSubSystem::RefreshProjectBuildProgress,
            0.05f,
            true);
        StartNextProjectBuildModel();
    }
    else if (!ProjectBuild.PendingSounds.IsEmpty()
        || (ProjectBuild.Type == EV3DSimulatorProjectType::Module && !ProjectBuild.Scripts.CompiledLuaScripts.IsEmpty()))
    {
        FinishProjectBuild();
    }
    else
    {
        CompleteProjectArchiveBuild(false, FString(),
            TEXT("recursive project scan produced zero buildable Model, Sound, or Lua script assets"));
    }
}

void UGameManagerSubSystem::StartNextProjectBuildModel()
{
    if (!ProjectBuild.bInProgress)
    {
        return;
    }

    if (!GetWorld())
    {
        CompleteProjectArchiveBuild(false, FString(),
            TEXT("the gameplay world was destroyed during source decoding"));
        return;
    }

    while (ProjectBuild.NextModelIndex < ProjectBuild.PendingModels.Num())
    {
        const FModelDefinition Definition = ProjectBuild.PendingModels[ProjectBuild.NextModelIndex++];
        const FString ModelPath = GlbValidation::NormalizePath(Definition.GlbPath);
        if (ModelPath.IsEmpty() || !IFileManager::Get().FileExists(*ModelPath))
        {
            ++ProjectBuild.CompletedModels;
            ++ProjectBuild.FailedModels;
            RefreshProjectBuildProgress();
            continue;
        }

        UModelDatabaseSubsystem* Database = GetGameInstance()
            ? GetGameInstance()->GetSubsystem<UModelDatabaseSubsystem>()
            : nullptr;
        FString DefinitionJson;
        FString DefinitionError;
        if (!Database
            || !Database->GetDefinitionJson(
                Definition.UUID, DefinitionJson, &DefinitionError))
        {
            UE_LOG(LogTemp, Error,
                TEXT("Project source JSON unavailable. GLB=%s Reason=%s"),
                *ModelPath, *DefinitionError);
            ++ProjectBuild.CompletedModels;
            ++ProjectBuild.FailedModels;
            RefreshProjectBuildProgress();
            continue;
        }

        UProjectSourceModelBuilder* BuildTask =
            NewObject<UProjectSourceModelBuilder>(this, NAME_None, RF_Transient);
        if (!IsValid(BuildTask))
        {
            ++ProjectBuild.CompletedModels;
            ++ProjectBuild.FailedModels;
            RefreshProjectBuildProgress();
            continue;
        }

        ActiveProjectBuildTask = BuildTask;
        LastSaveMessage = FString::Printf(
            TEXT("Building model %d/%d: %s"),
            ProjectBuild.CompletedModels + 1,
            ProjectBuild.TotalModels,
            *FPaths::GetCleanFilename(ModelPath));
        NotifyStateChanged();
        UE_LOG(LogTemp, Display,
            TEXT("Building source GLB %d/%d: %s"),
            ProjectBuild.CompletedModels + 1, ProjectBuild.TotalModels, *ModelPath);
        BuildTask->OnFinished.AddUObject(
            this,
            &UGameManagerSubSystem::HandleProjectBuildModelFinished);

        if (Definition.IsHumanoid())
        {
            USkeleton* CharacterSkeleton = nullptr;
            USkeletalMesh* CharacterSkeletalMesh = nullptr;
            if (UV3DSimulatorAssetRegistry* Registry =
                    UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
            {
                CharacterSkeleton = Registry->DefaultCharacterSkeleton.IsNull()
                    ? nullptr
                    : Registry->DefaultCharacterSkeleton.LoadSynchronous();
                CharacterSkeletalMesh = Registry->DefaultCharacterSkeletalMesh.IsNull()
                    ? nullptr
                    : Registry->DefaultCharacterSkeletalMesh.LoadSynchronous();
            }

            if (!IsValid(CharacterSkeleton) && IsValid(CharacterSkeletalMesh))
            {
                CharacterSkeleton = CharacterSkeletalMesh->GetSkeleton();
            }
            if (!IsValid(CharacterSkeleton))
            {
                ++ProjectBuild.CompletedModels;
                ++ProjectBuild.FailedModels;
                LastSaveMessage = FString::Printf(
                    TEXT("Character build requires DefaultCharacterSkeleton in AssetRegistry: %s"),
                    *FPaths::GetCleanFilename(ModelPath));
                UE_LOG(LogTemp, Error, TEXT("%s"), *LastSaveMessage);
                ActiveProjectBuildTask = nullptr;
                BuildTask->OnFinished.RemoveAll(this);
                RefreshProjectBuildProgress();
                continue;
            }

            BuildTask->SetCharacterSkeletonOverride(CharacterSkeleton);
        }

        BuildTask->Start(Definition, DefinitionJson, ProjectBuild.bAutoDetectLinkedInstances);
        return;
    }

    FinishProjectBuild();
}

void UGameManagerSubSystem::RefreshProjectBuildProgress()
{
    if (!ProjectBuild.bInProgress)
    {
        return;
    }

    const float ActiveModelProgress = IsValid(ActiveProjectBuildTask)
        ? FMath::Clamp(ActiveProjectBuildTask->GetProgress(), 0.0f, 1.0f)
        : 0.0f;
    const float ModelProgress = ProjectBuild.TotalModels > 0
        ? FMath::Clamp(
            (static_cast<float>(ProjectBuild.CompletedModels) + ActiveModelProgress) /
                static_cast<float>(ProjectBuild.TotalModels),
            0.0f,
            1.0f)
        : 1.0f;

    // The final five percent belongs to directory serialization, fsync, re-open and checksum verification.
    const float CalculatedProgress = FMath::Min(0.05f + ModelProgress * 0.90f, 0.95f);
    const float SafeProgress = FMath::Max(ProjectBuild.Progress, CalculatedProgress);
    if (!FMath::IsNearlyEqual(SafeProgress, ProjectBuild.Progress, KINDA_SMALL_NUMBER))
    {
        ProjectBuild.Progress = SafeProgress;
        OnProjectBuildProgress.Broadcast(ProjectBuild.Progress);
    }
}

void UGameManagerSubSystem::HandleProjectBuildModelFinished(
    UProjectSourceModelBuilder* BuildTask,
    bool bSuccess)
{
    if (!ProjectBuild.bInProgress
        || !IsValid(BuildTask)
        || BuildTask != ActiveProjectBuildTask.Get())
    {
        return;
    }

    BuildTask->OnFinished.RemoveAll(this);
    if (bSuccess)
    {
        FGWorldBuildModel Built = BuildTask->TakeBuildModel();
        FString ValidationError;
        if (!Built.Definition.UUID.IsValid()
            || Built.DefinitionJson.IsEmpty()
            || !Built.Metadata.IsSane(&ValidationError)
            || !Built.BakedData.IsSane(&ValidationError)
            || Built.Metadata.SourceMeshCount != Built.BakedData.Meshes.Num()
            || Built.Metadata.SourceMaterialCount != Built.BakedData.Materials.Num()
            || Built.Metadata.SourceTextureCount != Built.BakedData.Textures.Num()
            || Built.SourceFileSize <= 0)
        {
            bSuccess = false;
            UE_LOG(LogTemp, Error,
                TEXT("Project source build result rejected. Reason=%s"),
                ValidationError.IsEmpty()
                    ? TEXT("incomplete build payload") : *ValidationError);
        }
        else
        {
            ProjectBuild.CompletedModelsData.Add(MoveTemp(Built));
        }
    }
    else
    {
        UE_LOG(LogTemp, Error,
            TEXT("Project source model failed. GLB=%s Reason=%s"),
            *BuildTask->GetSourcePath(), *BuildTask->GetError());
    }
    ActiveProjectBuildTask = nullptr;

    ++ProjectBuild.CompletedModels;
    if (!bSuccess)
    {
        ++ProjectBuild.FailedModels;
    }

    RefreshProjectBuildProgress();
    // Leave the completion stack before allocating the next parser-backed task. This also gives
    // the released source asset one frame boundary before the next large model is decoded.
    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().SetTimerForNextTick(
            this, &UGameManagerSubSystem::StartNextProjectBuildModel);
    }
    else
    {
        StartNextProjectBuildModel();
    }
}

void UGameManagerSubSystem::FinishProjectBuild()
{
    if (!ProjectBuild.bInProgress || ProjectBuild.bCommitInFlight)
    {
        return;
    }

    if (ProjectBuild.FailedModels > 0
        || ProjectBuild.CompletedModelsData.Num() != ProjectBuild.TotalModels)
    {
        CompleteProjectArchiveBuild(false, FString(),
            FString::Printf(TEXT("model build failed for %d/%d models"),
                ProjectBuild.FailedModels, ProjectBuild.TotalModels));
        return;
    }

    const FString BuildProjectName = !ProjectBuild.Name.IsEmpty()
        ? ProjectBuild.Name : CurrentWorldName;
    if (BuildProjectName.IsEmpty())
    {
        CompleteProjectArchiveBuild(false, FString(), TEXT("project build name is empty"));
        return;
    }

    const EV3DSimulatorProjectType BuildProjectType = ProjectBuild.Type;
    const bool bWorldProject = BuildProjectType == EV3DSimulatorProjectType::World;
    FString OutputRootOrPath;
    if (bWorldProject)
    {
        OutputRootOrPath = FSafeFileIO::NormalizeFilePath(
            FPaths::Combine(V3DSimulatorPaths::WorldsRoot(), BuildProjectName));
    }
    else
    {
        OutputRootOrPath = V3DSimulatorProjectWorkspace::AssetArchivePath(BuildProjectName);
        if (OutputRootOrPath.IsEmpty())
        {
            CompleteProjectArchiveBuild(false, FString(), TEXT("V3D module (.v3dx) output path is invalid"));
            return;
        }
    }

    const uint64 BuildGeneration = ProjectBuild.Generation;
    ProjectBuild.bCommitInFlight = true;
    ProjectBuild.Progress = 0.96f;
    LastSaveMessage = bWorldProject
        ? TEXT("Writing and verifying the world .v3d archive...")
        : TEXT("Writing and verifying the V3D module (.v3dx) archive...");
    FSimulatorFileServices::WriteLogAsync(TEXT("Build"), LastSaveMessage);
    OnProjectBuildProgress.Broadcast(ProjectBuild.Progress);
    NotifyStateChanged();
    if (ProjectBuild.Generation != BuildGeneration) return;
    if (!FModuleManager::Get().IsModuleLoaded(TEXT("ImageWrapper")))
    {
        FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
    }
    const FString BuildProjectRoot = ProjectBuild.Root;
    FString ArchiveConfigJson = MoveTemp(ProjectBuild.ConfigJson);
    FV3DProjectScripts ArchiveScripts = MoveTemp(ProjectBuild.Scripts);
    TArray<FGWorldBuildModel> BuildModels = MoveTemp(ProjectBuild.CompletedModelsData);
    TArray<FSoundDefinition> SoundDefinitions = MoveTemp(ProjectBuild.PendingSounds);
    TMap<FGuid, FString> SoundDefinitionJson = MoveTemp(ProjectBuild.PendingSoundJson);
    TWeakObjectPtr<UGameManagerSubSystem> WeakThis(this);
    const TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> Cancellation = ProjectBuild.Cancellation;
    const bool bQueued = FSafeFileIO::RunTrackedWorker(
        [WeakThis, OutputRootOrPath, BuildProjectRoot, ArchiveConfigJson = MoveTemp(ArchiveConfigJson), ArchiveScripts = MoveTemp(ArchiveScripts), BuildGeneration, Cancellation,
            bWorldProject, BuildModels = MoveTemp(BuildModels), SoundDefinitions = MoveTemp(SoundDefinitions),
            SoundDefinitionJson = MoveTemp(SoundDefinitionJson)]() mutable
    {
        FString ArchivePath;
        FString Error;
        const TFunction<bool()> ShouldCancel = [Cancellation]()
        {
            return Cancellation.IsValid() && Cancellation->Load();
        };
        TArray<FGWorldBuildSound> BuildSounds;
        BuildSounds.Reserve(SoundDefinitions.Num());
        for (const FSoundDefinition& Sound : SoundDefinitions)
        {
            if (ShouldCancel()) { Error = TEXT("project build cancelled while preparing Sound assets"); break; }
            const FString* Json = SoundDefinitionJson.Find(Sound.UUID);
            const int64 SourceSize = IFileManager::Get().FileSize(*Sound.WavPath);
            const FDateTime SourceTime = IFileManager::Get().GetTimeStamp(*Sound.WavPath);
            if (!Json || Json->IsEmpty() || SourceSize <= 0 || SourceSize > FGWorldArchive::MaxSoundBytes)
            {
                Error = FString::Printf(TEXT("Sound source metadata is invalid or exceeds the size limit: %s"),
                    *Sound.WavPath);
                break;
            }
            FGWorldBuildSound& Built = BuildSounds.AddDefaulted_GetRef();
            Built.Definition = Sound;
            Built.DefinitionJson = *Json;
            Built.SourceFileSize = SourceSize;
            Built.SourceTimestamp = SourceTime;
        }
        if (Error.IsEmpty() && !ShouldCancel())
        {
            // Capture rendered mesh icons for all itemizable assets in parallel and store in V3D custom node ("item_icon_png").
            FV3DItemIconGenerator::GenerateIconsParallel(BuildModels, BuildProjectRoot, ShouldCancel);
        }
        FGWorldArchiveCryptoOptions CryptoOptions;
        FGWorldArchiveBuildOptions BuildOptions;
        FString SanitizedConfigJson = ArchiveConfigJson;
        TArray<uint8> NormalizedWorldIconPng;
        if (Error.IsEmpty() && !ArchiveConfigJson.IsEmpty())
        {
            const FSafeJsonLoadResult ParsedJson = FSafeFileIO::ParseJsonText(ArchiveConfigJson, TEXT("project.json"));
            if (ParsedJson.IsSuccess() && ParsedJson.JsonObject.IsValid())
            {
                bool bConfigModified = false;
                FV3DSimulatorProjectConfig ParsedConfig;
                FString ParseError;
                if (V3DSimulatorProjectConfig::Parse(ParsedJson.JsonObject, FPaths::GetBaseFilename(BuildProjectRoot), ParsedConfig, ParseError))
                {
                    CryptoOptions = ParsedConfig.BuildArchiveCryptoOptions();
                    BuildOptions.bBuildLumenCards = ParsedConfig.bBuildLumenCards;
                    BuildOptions.bBuildNavMesh = ParsedConfig.bBuildNavMesh;
                    if (bWorldProject)
                    {
                        TArray<uint8> RawIconBytes;
                        if (!ParsedConfig.WorldIcon.IsEmpty())
                        {
                            V3DSimulatorProjectWorkspace::ResolveProjectImageBytes(BuildProjectRoot, ParsedConfig.WorldIcon, RawIconBytes);
                        }
                        if (!RawIconBytes.IsEmpty()
                            && V3DSimulatorProjectWorkspace::NormalizeIconToPngBytes(RawIconBytes, NormalizedWorldIconPng, 256))
                        {
                            ParsedJson.JsonObject->SetStringField(
                                V3DSimulatorJsonMetadata::WorldIconData,
                                FBase64::Encode(NormalizedWorldIconPng));
                            bConfigModified = true;
                        }
                        else if (ParsedJson.JsonObject->HasField(V3DSimulatorJsonMetadata::WorldIconData))
                        {
                            ParsedJson.JsonObject->RemoveField(V3DSimulatorJsonMetadata::WorldIconData);
                            bConfigModified = true;
                        }
                    }
                }
                // Never embed plaintext WorldPassword inside a built .v3d archive.
                if (ParsedJson.JsonObject->HasField(V3DSimulatorJsonMetadata::WorldPassword))
                {
                    ParsedJson.JsonObject->SetStringField(V3DSimulatorJsonMetadata::WorldPassword, TEXT(""));
                    bConfigModified = true;
                }
                if (bConfigModified)
                {
                    FString Reencoded;
                    TSharedRef<TJsonWriter<>> JsonWriter = TJsonWriterFactory<>::Create(&Reencoded);
                    if (FJsonSerializer::Serialize(ParsedJson.JsonObject.ToSharedRef(), JsonWriter))
                    {
                        SanitizedConfigJson = MoveTemp(Reencoded);
                    }
                }
            }
        }
        const FGWorldArchiveCryptoOptions* CryptoPtr = (CryptoOptions.PermissionMode != V3D_PERM_OPEN) ? &CryptoOptions : nullptr;
        const bool bSuccess = Error.IsEmpty() && (bWorldProject
            ? FGWorldArchive::BuildBlocking(
                OutputRootOrPath, BuildModels, BuildSounds, ArchivePath, Error, ShouldCancel, SanitizedConfigJson, ArchiveScripts, CryptoPtr, BuildOptions)
            : FGWorldArchive::BuildBlockingToArchivePath(
                OutputRootOrPath, BuildModels, BuildSounds, ArchivePath, Error, ShouldCancel, SanitizedConfigJson, ArchiveScripts, CryptoPtr, V3D_TYPE_MODULE, BuildOptions));

        FSafeFileIO::DispatchTrackedGameThread(
            [WeakThis, BuildGeneration, bSuccess,
                ArchivePath = MoveTemp(ArchivePath), Error = MoveTemp(Error)]()
        {
            if (UGameManagerSubSystem* StrongThis = WeakThis.Get())
            {
                if (StrongThis->ProjectBuild.Generation == BuildGeneration)
                {
                    StrongThis->CompleteProjectArchiveBuild(bSuccess, ArchivePath, Error);
                }
            }
        });
    });
    if (!bQueued)
    {
        ProjectBuild.bCommitInFlight = false;
        CompleteProjectArchiveBuild(false, FString(),
            TEXT("project archive worker queue is shutting down"));
    }
}

void UGameManagerSubSystem::CompleteProjectArchiveBuild(
    const bool bArchiveSuccess,
    const FString& ArchivePath,
    const FString& Error)
{
    FSimulatorFileServices::WriteLogAsync(TEXT("Build"), bArchiveSuccess ? (TEXT("Archive build succeeded: ") + ArchivePath) : (TEXT("Archive build failed: ") + Error));
    check(IsInGameThread());
    if (!ProjectBuild.bInProgress) return;
    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(ProjectBuildProgressTimerHandle);
    }

    const EV3DSimulatorProjectType CompletedProjectType = ProjectBuild.Type;
    const int32 CompletedModelCount = ProjectBuild.TotalModels;
    const TCHAR* ArchiveKind = CompletedProjectType == EV3DSimulatorProjectType::World
        ? TEXT("World (.v3dx)") : TEXT("Module (.v3dx)");
    const FString Message = bArchiveSuccess
        ? FString::Printf(TEXT("%s build completed: %d model(s) (%s)"),
            ArchiveKind, CompletedModelCount, *ArchivePath)
        : FString::Printf(TEXT("%s build failed: %s"),
            ArchiveKind, Error.IsEmpty() ? TEXT("archive build failed") : *Error);

    ActiveProjectBuildTask = nullptr;
    ProjectBuild.Reset();
    ProjectBuild.Progress = 1.0f;
    LastSaveMessage = Message;
    OnProjectBuildProgress.Broadcast(1.0f);
    OnProjectBuildCompleted.Broadcast(bArchiveSuccess, Message);
    NotifyStateChanged();
}

void UGameManagerSubSystem::CancelProjectBuild()
{
    const bool bWasActive = IsProjectBuildInProgress();
    if (ProjectBuild.Cancellation.IsValid())
    {
        ProjectBuild.Cancellation->Store(true);
    }
    ++ProjectBuild.Generation;
    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(ProjectBuildProgressTimerHandle);
    }
    if (IsValid(ActiveProjectBuildTask))
    {
        ActiveProjectBuildTask->OnFinished.RemoveAll(this);
        ActiveProjectBuildTask->Cancel();
    }
    ActiveProjectBuildTask = nullptr;
    ProjectBuild.Reset();
    if (bWasActive)
    {
        LastSaveMessage = TEXT("Project build cancelled.");
        OnProjectBuildCompleted.Broadcast(false, LastSaveMessage);
    }
}

bool UGameManagerSubSystem::LoadSavedScene()
{
    check(IsInGameThread());
    UWorld* World = GetWorld();
    if (World && World->GetNetMode() == NM_Client)
    {
        // Non-authority clients receive world objects via replication rather than local .dat restoration.
        bSavedSceneLoadInProgress = false;
        bSavedSceneLoaded = true;
        bSavedSceneLoadFailed = false;
        SavedSceneReadinessAttemptCount = 0;
        SavedSceneDataAttemptCount = 0;
        SavedSceneInitialWaitStartedAt = 0.0;
        return true;
    }
    UWorldObjectStreamingSubsystem* Chunks = World ? World->GetSubsystem<UWorldObjectStreamingSubsystem>() : nullptr;
    if (!Chunks || !Chunks->IsRunning())
    {
        // LoadWorldAsync polls every frame. Only the scheduled retry may consume the next
        // attempt; otherwise 120 nominal quarter-second retries expire in 120 frames.
        if (World && World->GetTimerManager().IsTimerActive(SavedSceneLoadRetryTimerHandle))
            return false;
        ++SavedSceneReadinessAttemptCount;
        ScheduleSavedSceneLoadRetry(TEXT("world-object chunk streamer is not ready"), true);
        return false;
    }
    if (!Chunks->GetInitialLoadFailure().IsEmpty())
    {
        bSavedSceneLoadFailed = true;
        bSavedSceneLoadInProgress = false;
        SavedSceneInitialWaitStartedAt = 0.0;
        FailWorldStartup(Chunks->GetInitialLoadFailure());
        return false;
    }
    if (!Chunks->AreDynamicSpawnsAllowed())
    {
        return false;
    }
    if (!Chunks->IsInitialAreaReady())
    {
        const double Now = FPlatformTime::Seconds();
        if (SavedSceneInitialWaitStartedAt <= 0.0)
        {
            SavedSceneInitialWaitStartedAt = Now;
        }
        else if (Now - SavedSceneInitialWaitStartedAt >= 10.0)
        {
            UE_LOG(LogTemp, Warning,
                TEXT("Initial world-object chunk wait exceeded 10s; entering world with autosave locked. State=%s"),
                *Chunks->DescribeLoadingState());
            bSavedSceneLoadFailed = true;
            bSavedSceneLoadInProgress = false;
            SavedSceneInitialWaitStartedAt = 0.0;
            return false;
        }
        return false;
    }
    // Missing model UUIDs remain in their original .dat chunks and are intentionally ignored.
    bSavedSceneLoadInProgress = false;
    bSavedSceneLoaded = true;
    bSavedSceneLoadFailed = false;
    SavedSceneReadinessAttemptCount = 0;
    SavedSceneDataAttemptCount = 0;
    SavedSceneInitialWaitStartedAt = 0.0;
    LastSaveMessage = TEXT("Initial-radius world object chunks finished loading.");
    NotifyStateChanged();
    return true;
}

void UGameManagerSubSystem::TrackStreamedWorldObject(AActor* Actor)
{
    check(IsInGameThread());

    if (AStaticActor* Static = Cast<AStaticActor>(Actor))
    {
        SpawnedStatics.AddUnique(TWeakObjectPtr<AStaticActor>(Static));
    }
    else if (AVehiclePawn* Vehicle = Cast<AVehiclePawn>(Actor))
    {
        SpawnedVehicles.AddUnique(TWeakObjectPtr<AVehiclePawn>(Vehicle));
    }
}

void UGameManagerSubSystem::RefreshAssetLists()
{
    RefreshBuiltModelLists();
    BuildAvailableItems();
    InitializeToolbarSlotsIfNeeded();
    LastSaveMessage = TEXT("Asset lists refreshed.");
    NotifyToolbarChanged();
    NotifyStateChanged();
}

void UGameManagerSubSystem::SetCurrentToolMode(EToolMode NewMode)
{
    switch (NewMode)
    {
    case EToolMode::PlaceStatic:
        SelectStaticPlacementTool();
        break;
    case EToolMode::PlaceVehicle:
        SelectVehicleTool();
        break;
    case EToolMode::Weapon:
        EquipCurrentWeapon();
        break;
    case EToolMode::None:
    default:
        UnequipCurrentWeapon();
        CurrentMode = EToolMode::None;
        LastSaveMessage = TEXT("Tool cleared.");
        ClearPlacementGridMesh();
        NotifyStateChanged();
        break;
    }
}

bool UGameManagerSubSystem::SetCurrentStaticIndex(int32 NewIndex)
{
    if (StaticReferences.Num() == 0)
    {
        RefreshBuiltModelLists();
        BuildAvailableItems();
    }
    if (!StaticReferences.IsValidIndex(NewIndex))
    {
        LastSaveMessage = TEXT("Invalid Static index.");
        NotifyStateChanged();
        return false;
    }

    CurrentStaticIndex = NewIndex;
    LastSaveMessage = FString::Printf(TEXT("Static selected: %s"), *GetCurrentStaticName());
    NotifyStateChanged();
    return true;
}

bool UGameManagerSubSystem::SetCurrentWeaponIndex(int32 NewIndex)
{
    if (WeaponReferences.Num() == 0)
    {
        RefreshBuiltModelLists();
        BuildAvailableItems();
    }
    if (!WeaponReferences.IsValidIndex(NewIndex))
    {
        LastSaveMessage = TEXT("Invalid weapon index.");
        NotifyStateChanged();
        return false;
    }

    CurrentWeaponIndex = NewIndex;
    LastSaveMessage = FString::Printf(TEXT("Weapon selected: %s"), *GetCurrentWeaponName());
    NotifyStateChanged();
    return true;
}

FString UGameManagerSubSystem::GetStaticNameAtIndex(int32 Index) const
{
    return StaticReferences.IsValidIndex(Index) ? GetAssetDisplayName(StaticReferences[Index]) : FString();
}

FString UGameManagerSubSystem::GetWeaponNameAtIndex(int32 Index) const
{
    return WeaponReferences.IsValidIndex(Index) ? GetAssetDisplayName(WeaponReferences[Index]) : FString();
}

FString UGameManagerSubSystem::GetStaticReferenceAtIndex(int32 Index) const
{
    return StaticReferences.IsValidIndex(Index) ? StaticReferences[Index] : FString();
}

FString UGameManagerSubSystem::GetWeaponReferenceAtIndex(int32 Index) const
{
    return WeaponReferences.IsValidIndex(Index) ? WeaponReferences[Index] : FString();
}

FString UGameManagerSubSystem::BuildStatusText() const
{
    const FString ModeString = StaticEnum<EToolMode>()->GetDisplayNameTextByValue(
        static_cast<int64>(CurrentMode)).ToString();
    const FToolbarItem SelectedItem = GetSelectedToolbarItem();
    const FString SelectedItemName = SelectedItem.DisplayName.IsEmpty()
        ? TEXT("Empty")
        : SelectedItem.DisplayName;
    const FString CrosshairPlacementText = !bLastTraceHasPlacementLocation
        ? TEXT("NONE")
        : (bLastTraceBlockingHit ? TEXT("SURFACE") : TEXT("AIR / FREE-SPACE"));

    return FString::Printf(
        TEXT("[Creator Toolbar]\nMode: %s | PlayMode: %s\nToolbar Slot: %d / 7 | Item: %s (%s)\nInventory Window: %s | Available Items: %d\nSnap: %s / Grid %.0f cm\nCrosshair: X %.0f Y %.0f Z %.0f | Placement: %s | Collision %.0f cm / Max %.0f cm\nControls: MouseWheel=toolbar slot, E=item list, LMB=place/fire, F=enter/exit vehicle, SnapAction/G=toggle snap\nWorld: %s\nEntity: %s\n%s"),
        *ModeString,
        PlayMode == EPlayMode::Creator ? TEXT("Creator") : TEXT("RealLife"),
        SelectedToolbarSlotIndex + 1,
        *SelectedItemName,
        *StaticEnum<EToolbarItemKind>()->GetDisplayNameTextByValue(static_cast<int64>(SelectedItem.Kind)).ToString(),
        bItemListWindowOpen ? TEXT("OPEN") : TEXT("CLOSED"),
        AvailableItems.Num(),
        bSnapToGrid ? TEXT("ON") : TEXT("OFF"),
        GridSize,
        LastPreviewLocation.X,
        LastPreviewLocation.Y,
        LastPreviewLocation.Z,
        *CrosshairPlacementText,
        CrosshairCollisionTraceDistance,
        FreeSpacePlacementDistance,
        *GetWorldRootPath(),
        *FEntityArchiveStore::MakeArchivePath(GetWorldRootPath()),
        *LastSaveMessage);
}

FString UGameManagerSubSystem::BuildHUDText() const
{
    return BuildStatusText();
}

void UGameManagerSubSystem::CommitPlayerStateBeforeSuspend()
{
    UWorld* World = GetWorld();
    if (!World || World->GetNetMode() == NM_Client || !bInitialPlayerTransformResolved
        || !bInitialPlayerDataLoadCompleted || !IsValid(ActiveWorldData) || !IsValid(ActivePlayerData)) return;
    CaptureCurrentPlayerTransformForPersistence();
    FString Error;
    if (auto* Chunks = World->GetSubsystem<UWorldObjectStreamingSubsystem>())
    {
        if (!Chunks->SaveRuntimeStateBlocking(BuildRuntimeStateSnapshot(), Error))
        {
            LastSaveMessage = TEXT("Player save failed: ") + Error;
            UE_LOG(LogTemp, Error, TEXT("%s"), *LastSaveMessage);
        }
    }
}


float UGameManagerSubSystem::GetActivePlayerMaxHealth() const
{
    const UWorldData* WorldData = IsValid(ActiveWorldData) ? ActiveWorldData.Get() : CurrentWorldData.Get();
    if (IsValid(WorldData) && FMath::IsFinite(WorldData->Gameplay.PlayerMaxHealth) && WorldData->Gameplay.PlayerMaxHealth > 0.0f)
    {
        return WorldData->Gameplay.PlayerMaxHealth;
    }
    return 100.0f;
}

bool UGameManagerSubSystem::SetCreativeRagdollEnabled(const bool bEnabled)
{
    bCreativeRagdollEnabled = bEnabled;
    if (IsValid(ActiveWorldData))
    {
        ActiveWorldData->Gameplay.bCreativeRagdollEnabled = bEnabled;
    }
    if (IsValid(CurrentWorldData) && CurrentWorldData.Get() != ActiveWorldData.Get())
    {
        CurrentWorldData->Gameplay.bCreativeRagdollEnabled = bEnabled;
    }

    if (UWorld* World = GetWorld())
    {
        if (World->GetNetMode() != NM_Client)
        {
            AMultiplayerWorldStateActor::UpdateCreativeRagdollEnabledForWorld(World, bEnabled);
        }
        if (!bEnabled && PlayMode == EPlayMode::Creator)
        {
            for (TActorIterator<ACharacterController> It(World); It; ++It)
            {
                ACharacterController* CharacterActor = *It;
                if (IsValid(CharacterActor))
                {
                    if (UCharacterComponent* CharComp = CharacterActor->GetCharacterComponent();
                        IsValid(CharComp) && CharComp->IsRagdollActive())
                    {
                        CharComp->SetRagdollActive(false);
                    }
                }
            }
        }
    }
    return true;
}

bool UGameManagerSubSystem::ApplyPlayerImpactDamage(AActor* TargetActor, const float DamageAmount)
{
    if (PlayMode != EPlayMode::RealLife || !FMath::IsFinite(DamageAmount) || DamageAmount <= 0.0f)
    {
        return false;
    }

    UWorld* World = GetWorld();
    if (!IsValid(World) || World->GetNetMode() == NM_Client)
    {
        return false;
    }

    if (!IsValid(ActiveWorldData))
    {
        return false;
    }
    if (!IsValid(ActivePlayerData))
    {
        ActivePlayerData = NewObject<UPlayerData>(this);
        if (!IsValid(ActivePlayerData))
        {
            return false;
        }
    }

    const float MaxHealth = FMath::IsFinite(ActiveWorldData->Gameplay.PlayerMaxHealth) && ActiveWorldData->Gameplay.PlayerMaxHealth > 0.0f
        ? ActiveWorldData->Gameplay.PlayerMaxHealth
        : 100.0f;

    const FString PlayerKey = GetActivePlayerId();
    FWorldPlayerRecord& Record = ActivePlayerData->FindOrAddPlayer(PlayerKey);
    if (!FMath::IsFinite(Record.Health) || Record.Health < 0.0f)
    {
        Record.Health = MaxHealth;
    }

    const float NextHealth = FMath::Clamp(Record.Health - DamageAmount, 0.0f, MaxHealth);
    if (FMath::IsNearlyEqual(NextHealth, Record.Health, KINDA_SMALL_NUMBER))
    {
        return false;
    }

    Record.Health = NextHealth;

    // Push updated health to the owning PlayerController immediately.
    if (APawn* Pawn = Cast<APawn>(TargetActor))
    {
        if (APlayerCharacterController* PC = Cast<APlayerCharacterController>(Pawn->GetController()))
        {
            PC->RefreshAuthoritativePlayerHealthDisplay();
            return true;
        }
    }
    for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
    {
        if (APlayerCharacterController* PC = Cast<APlayerCharacterController>(It->Get()))
        {
            PC->RefreshAuthoritativePlayerHealthDisplay();
        }
    }
    return true;
}
