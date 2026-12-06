// Copyright © 2025 BxKangKi. Licensed under the MIT License.
// Copyright © 2025 Epic Games, Inc. All rights reserved.

/**
 * @file MainGameMode.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "GameMode/MainGameMode.h"

#include "Engine/World.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "UnrealClient.h"
#include "RHI.h"
#include "Containers/Ticker.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/PlatformTime.h"
#include "HAL/FileManager.h"
#include "UObject/UObjectGlobals.h"
#include "ShaderPipelineCache.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInterface.h"
#include "Engine/AssetManager.h"
#if WITH_EDITOR
#include "ShaderCompiler.h"
#endif
#include "Engine/StreamableManager.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Notifications/SProgressBar.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Styling/CoreStyle.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/WorldSettings.h"
#include "InputCoreTypes.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/Paths.h"
#include "Misc/PackageName.h"
#include "System/SimulatorFileServices.h"
#include "System/GameManagerSubSystem.h"
#include "Setting/GameSettings.h"
#include "System/MacroLibrary.h"
#include "System/SimulatorPaths.h"
#include "System/MultiplayerWorldSubSystem.h"
#include "System/ProjectConfig.h"
#include "TimerManager.h"
#include "UI/MainWorldWidget.h"
#include "UI/WorldSelectionWidget.h"
#include "UI/SettingsMenuWidget.h"
#include "UI/ProjectSelectionWidget.h"
#include "Blueprint/UserWidget.h"
#include "System/V3DSimulatorGameInstance.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/WorldArchive.h"
#include "System/SafeFileIO.h"
#include "World/WorldData.h"
#include "System/V3DRuntimeSafety.h"

namespace
{
    FString NormalizeMainWorldString(FString Value)
    {
        Value.TrimStartAndEndInline();
        return Value;
    }

    bool ValidateLaunchWorld(const TSoftObjectPtr<UWorld>& WorldAsset, const TCHAR* Label)
    {
        if (WorldAsset.IsNull())
        {
            UE_LOG(LogTemp, Error, TEXT("[WorldTravel] %s world is not assigned in AssetRegistry."), Label);
            return false;
        }

        const FSoftObjectPath Path = WorldAsset.ToSoftObjectPath();
        if (!Path.IsValid() || Path.GetLongPackageName().IsEmpty())
        {
            UE_LOG(LogTemp, Error, TEXT("[WorldTravel] %s world reference is invalid: %s"),
                Label, *Path.ToString());
            return false;
        }
        return true;
    }


    bool IsUsableWidgetClass(UClass* WidgetClass, UClass* RequiredBaseClass)
    {
        return FV3DRuntimeSafety::IsInstantiableClass(WidgetClass, RequiredBaseClass);
    }

    bool SameWorldAsset(const TSoftObjectPtr<UWorld>& A, const TSoftObjectPtr<UWorld>& B)
    {
        if (A.IsNull() || B.IsNull())
        {
            return false;
        }
        const FString APackage = A.ToSoftObjectPath().GetLongPackageName();
        const FString BPackage = B.ToSoftObjectPath().GetLongPackageName();
        return !APackage.IsEmpty() && APackage.Equals(BPackage, ESearchCase::IgnoreCase);
    }

    FString CanonicalMenuMapPackage(FString Package)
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

    bool CurrentWorldMatches(const UWorld* World, const TSoftObjectPtr<UWorld>& Expected)
    {
        if (!IsValid(World) || Expected.IsNull()) return false;
        const FString ActualPackage = CanonicalMenuMapPackage(World->GetOutermost()->GetName());
        const FString ExpectedPackage = CanonicalMenuMapPackage(
            Expected.ToSoftObjectPath().GetLongPackageName());
        return !ActualPackage.IsEmpty() && !ExpectedPackage.IsEmpty()
            && ActualPackage.Equals(ExpectedPackage, ESearchCase::IgnoreCase);
    }

    struct FMenuArchiveProject
    {
        FV3DSimulatorProjectConfig Config;
        FString DetectedType = TEXT("Unknown");
        bool bParsed = false;
    };

    bool ReadMenuArchiveProject(const FString& Path, const FString& Folder, FMenuArchiveProject& Project,
        FString& OutError)
    {
        // Fast O(1) 80-byte header probe: reject Module-type (V3D_TYPE_MODULE=1) archives from the World menu.
        V3dType ProbedType = V3D_TYPE_WORLD;
        if (!FGWorldArchive::ProbeArchiveType(Path, ProbedType, OutError))
        {
            return false;
        }
        if (ProbedType != V3D_TYPE_WORLD)
        {
            OutError = TEXT("Archive header V3dType is Module (1), not World (0)");
            return false;
        }
        FString ConfigText;
        const auto Reader = FGWorldArchiveReader::Open(Path, OutError);
        if (!Reader.IsValid())
        {
            FGWorldArchiveCryptoInfo CryptoInfo;
            FString CryptoErr;
            if (FGWorldArchive::InspectCryptoInfo(Path, CryptoInfo, CryptoErr)
                && CryptoInfo.PermissionMode == V3D_PERM_PROTECTED)
            {
                // Protected archive is valid; list it in World Selection so the user can unlock it on Play/Edit/Import.
                Project.DetectedType = TEXT("World");
                Project.Config.Name = Folder;
                Project.Config.WorldName = Folder;
                Project.Config.ProjectType = EV3DSimulatorProjectType::World;
                Project.Config.WorldPermissionMode = EV3DWorldPermissionMode::Protected;
                Project.bParsed = true;
                OutError.Reset();
                return true;
            }
            return false;
        }
        if (!Reader->ReadWorldConfig(ConfigText, OutError)) return false;
        const FSafeJsonLoadResult Json = FSafeFileIO::ParseJsonText(ConfigText, Path + TEXT("#project.json"));
        if (Json.IsSuccess() && Json.JsonObject.IsValid())
        {
            FString Type;
            if (Json.JsonObject->TryGetStringField(TEXT("ProjectType"), Type) && !Type.IsEmpty())
                Project.DetectedType = MoveTemp(Type);
            Project.bParsed = V3DSimulatorProjectConfig::Parse(Json.JsonObject, Folder, Project.Config, OutError);
        }
        // The browser lists readable archives using their filename when their project config is invalid.
        // The launch path additionally requires a successfully parsed World project.
        return true;
    }

    TMap<FString, FString> ScanMenuWorldArchives(const FString& Root)
    {
        TMap<FString, FString> Result;
        TArray<FString> WorldFiles;
        FGWorldArchive::FindPublishedWorldArchives(Root, WorldFiles);
        WorldFiles.Sort([](const FString& A, const FString& B)
        {
            return A.Compare(B, ESearchCase::IgnoreCase) < 0;
        });

        for (const FString& FileName : WorldFiles)
        {
            if (FSafeFileIO::IsShuttingDown()) break;
            const FString WorldKey = FPaths::GetBaseFilename(FileName);
            FString SafeKey;
            if (!UGameManagerSubSystem::TryNormalizeWorldFolderName(WorldKey, SafeKey, false)
                || SafeKey != WorldKey) continue;

            FString Error;
            const FString ArchivePath = FPaths::Combine(Root, FileName);
            FMenuArchiveProject Project;
            if (!ReadMenuArchiveProject(ArchivePath, SafeKey, Project, Error))
            {
                UE_LOG(LogTemp, Error,
                    TEXT("[WorldSelection] Ignoring invalid .v3d '%s': %s"), *ArchivePath, *Error);
                continue;
            }
            FString DisplayName = SafeKey;
            if (Project.bParsed)
            {
                FString Candidate = Project.Config.WorldName.IsEmpty() ? Project.Config.Name : Project.Config.WorldName;
                Candidate.TrimStartAndEndInline();
                if (!Candidate.IsEmpty()) DisplayName = MoveTemp(Candidate);
            }
            Result.Add(SafeKey, MoveTemp(DisplayName));
        }
        return Result;
    }

}

AMainGameMode::AMainGameMode()
{
    PrimaryActorTick.bCanEverTick = false;

    PendingServerAddress = DefaultServerAddress;

    // Registry widget classes are auto-created in BeginPlay. Set*Widget remains an optional
    // override path for projects that explicitly construct a custom instance.
}

void AMainGameMode::SetStartMenuWidget(UMainWorldWidget* InWidget)
{
    StartMenuWidget = InWidget;
    if (IsValid(InWidget))
    {
        InWidget->SetMainGameMode(this);
    }
}

void AMainGameMode::SetWorldSelectionWidget(UWorldSelectionWidget* InWidget)
{
    WorldSelectionWidget = InWidget;
    if (IsValid(InWidget))
    {
        InWidget->SetMainGameMode(this);
        InWidget->SetWorldSelectionData(FolderNameMap);
    }
}

void AMainGameMode::SetMultiplayerMenuWidget(UMainWorldWidget* InWidget)
{
    MultiplayerMenuWidget = InWidget;
    if (IsValid(InWidget))
    {
        InWidget->SetMainGameMode(this);
        InWidget->SetWorldSelectionData(FolderNameMap);
    }
}

void AMainGameMode::SetSettingsWidget(USettingsMenuWidget* InWidget)
{
    if (IsValid(SettingsWidget))
    {
        SettingsWidget->OnCloseRequested.RemoveDynamic(this, &AMainGameMode::ReturnFromSettings);
    }
    SettingsWidget = InWidget;
    if (IsValid(SettingsWidget))
    {
        SettingsWidget->OnCloseRequested.RemoveDynamic(this, &AMainGameMode::ReturnFromSettings);
        SettingsWidget->OnCloseRequested.AddDynamic(this, &AMainGameMode::ReturnFromSettings);
        SettingsWidget->SetVisibility(ESlateVisibility::Collapsed);
    }
}

bool AMainGameMode::EnsureSettingsMenuWidget()
{
    UWorld* World = GetWorld();
    APlayerController* PlayerController = IsValid(World) ? UGameplayStatics::GetPlayerController(this, 0) : nullptr;
    if (!IsValid(World) || !IsValid(PlayerController) || !PlayerController->IsLocalController()
        || !PlayerController->GetLocalPlayer() || !World->GetGameViewport())
        return false;
    if (!IsValid(SettingsWidget))
    {
        UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
        if (!IsValid(Registry)) return false;
        Registry->EnsureMenuDefaults();
        UClass* WidgetClass = Registry->SettingsMenuWidgetClass.LoadSynchronous();
        if (!IsUsableWidgetClass(WidgetClass, USettingsMenuWidget::StaticClass()))
        {
            WidgetClass = USettingsMenuWidget::StaticClass();
        }
        SetSettingsWidget(CreateWidget<USettingsMenuWidget>(PlayerController, WidgetClass));
    }
    return IsValid(SettingsWidget)
        && (SettingsWidget->IsInViewport() || SettingsWidget->AddToPlayerScreen(20));
}

void AMainGameMode::ShowSettingsMenu()
{
    if (bGameplayWorldTravelPending || !EnsureSettingsMenuWidget())
    {
        UE_LOG(LogTemp, Warning, TEXT("Settings menu is not ready; keeping the current menu visible."));
        return;
    }
    HideAllMenuWidgets();
    SettingsWidget->InitializeSettingsFromSavedData();
    SettingsWidget->SetIsEnabled(true);
    SettingsWidget->SetVisibility(ESlateVisibility::Visible);
    ApplyMenuInputMode(SettingsWidget.Get());
}

void AMainGameMode::ReturnFromSettings()
{
    if (IsValid(SettingsWidget))
    {
        SettingsWidget->SetVisibility(ESlateVisibility::Collapsed);
    }
    ShowStartMenu();
}

void AMainGameMode::BeginPlay()
{
    FSimulatorFileServices::WriteStartupLog(TEXT("MainGameMode BeginPlay entered"));

    if (const UWorld* World = GetWorld())
    {
        const AWorldSettings* WorldSettings = World->GetWorldSettings();
        UClass* ConfiguredGameMode = IsValid(WorldSettings) ? WorldSettings->DefaultGameMode.Get() : nullptr;
        if (!IsValid(ConfiguredGameMode))
        {
            UE_LOG(LogTemp, Error, TEXT("[WorldSettings] MainWorld has no explicit GameMode Override. Assign AMainGameMode (or its Blueprint subclass) in this map's World Settings."));
        }
        else if (!ConfiguredGameMode->IsChildOf(AMainGameMode::StaticClass()))
        {
            UE_LOG(LogTemp, Error, TEXT("[WorldSettings] MainWorld GameMode Override is %s, not an AMainGameMode subclass."), *ConfiguredGameMode->GetPathName());
        }
    }
    // The registry is class-backed and privately instantiated by the GameInstance. Prepare it before
    // Blueprint ReceiveBeginPlay so menu Blueprint subclasses can resolve central assets.
    if (UV3DSimulatorGameInstance* SimulatorGameInstance = Cast<UV3DSimulatorGameInstance>(GetGameInstance()))
    {
        SimulatorGameInstance->EnsureAssetRegistry();
    }

    if (const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
    {
        FSimulatorFileServices::WriteStartupLog(FString::Printf(
            TEXT("MainGameMode map binding: ActiveMap=%s ActiveGM=%s RegistryMainWorld=%s (GameMode comes from World Settings)"),
            (GetWorld() && GetWorld()->GetOutermost()) ? *GetWorld()->GetOutermost()->GetName() : TEXT("<none>"),
            *GetClass()->GetPathName(),
            *Registry->MainWorld.ToSoftObjectPath().ToString()));

        if (Registry->MainWorld.IsNull())
        {
            UE_LOG(LogTemp, Error, TEXT("MainGameMode is running but AssetRegistry.MainWorld is empty."));
        }
        else if (GetWorld() && !CurrentWorldMatches(GetWorld(), Registry->MainWorld))
        {
            UE_LOG(LogTemp, Error,
                TEXT("MainGameMode is running on a map that is not AssetRegistry.MainWorld. Active=%s RegistryMainWorld=%s"),
                GetWorld()->GetOutermost() ? *GetWorld()->GetOutermost()->GetName() : TEXT("<none>"),
                *Registry->MainWorld.ToSoftObjectPath().ToString());
        }
    }

    // Arm before Super::BeginPlay so a Blueprint ReceiveBeginPlay cannot consume the
    // carried-over Exit click before the native menu is rebuilt later in this same BeginPlay call.
    if (UGameManagerSubSystem* GameManager = UGameManagerSubSystem::GetSubSystem(this))
    {
        bWorldSelectionReturnInputGuardActive = GameManager->ShouldOpenWorldSelectionMenuOnNextMainWorld();
    }

    Super::BeginPlay();

    // Publish the initial archive list when it is ready; menu widgets can initialize immediately.
    RequestWorldFolderScan();

    // Blueprint ReceiveBeginPlay has completed when Super::BeginPlay() returns. Keep any instances
    // explicitly registered by Blueprint, then fill only the missing slots from AssetRegistryClass.
    // BeginPlay can precede local-player/viewport readiness in PIE and packaged startup.
    if (GetNetMode() != NM_DedicatedServer)
    {
        StartScreenInitializationStartedAt = FPlatformTime::Seconds();
        TryInitializeStartScreen();
    }
}

void AMainGameMode::TryInitializeStartScreen()
{
    if (bStartupEnding || bStartScreenInitialized || GetNetMode() == NM_DedicatedServer)
    {
        GetWorldTimerManager().ClearTimer(StartScreenInitializationHandle);
        ClearStartupStatus();
        return;
    }
    ++StartScreenInitializationAttempts;
    const double Now = FPlatformTime::Seconds();
    const double Elapsed = FMath::Max(0.0, Now - StartScreenInitializationStartedAt);
    ShowStartupStatus(Elapsed < 30.0
        ? NSLOCTEXT("V3DStartup", "LoadingMenu", "Starting V3DSimulator... Loading the main menu.")
        : NSLOCTEXT("V3DStartup", "DelayedMenu", "The main menu is taking longer than expected. See startup.log for loading details."));
    // Apply saved Windowed/Fullscreen & FullscreenResolution once at initial launch,
    // and on returns from gameplay worlds restore fullscreen only if level travel dropped it.
    static bool bInitialStartupDisplayApplied = false;
#if WITH_EDITOR
    if (!GIsEditor && !IsRunningCommandlet())
#else
    if (!IsRunningCommandlet())
#endif
    {
        if (UGameManagerSubSystem* GameManager = UGameManagerSubSystem::GetSubSystem(this))
        {
            if (!bInitialStartupDisplayApplied)
            {
                if (GetWorld() && GetWorld()->GetGameViewport())
                {
                    bInitialStartupDisplayApplied = true;
                    TWeakObjectPtr<UGameManagerSubSystem> WeakManager(GameManager);
                    TSharedRef<int32> Attempts = MakeShared<int32>(0);
                    FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakManager, Attempts](float) -> bool
                    {
                        UGameManagerSubSystem* StrongManager = WeakManager.Get();
                        if (!IsValid(StrongManager) || !GEngine)
                        {
                            return false;
                        }
                        if (++(*Attempts) > 120)
                        {
                            return false;
                        }
                        UGameViewportClient* GameViewport = GEngine->GameViewport;
                        if (GFrameCounter < 2
                            || !IsValid(GameViewport)
                            || !GameViewport->Viewport
                            || GameViewport->Viewport->GetSizeXY().X <= 0 || GameViewport->Viewport->GetSizeXY().Y <= 0
                            || !GameViewport->GetWindow().IsValid())
                        {
                            return true;
                        }
                        if (UGameSettings* LocalSettings = StrongManager->GetGameSettings())
                        {
                            LocalSettings->ApplyDisplayModeSettings(false);
                        }
                        return false;
                    }), 0.05f);
                }
            }
            else if (GetWorld() && GetWorld()->GetGameViewport())
            {
                TWeakObjectPtr<UGameManagerSubSystem> WeakManager(GameManager);
                GetWorld()->GetTimerManager().SetTimerForNextTick([WeakManager]()
                {
                    if (UGameManagerSubSystem* StrongManager = WeakManager.Get())
                    {
                        StrongManager->RestoreFullscreenAfterMenuTravelIfNeeded(true);
                    }
                });
            }
        }
    }

    if (InitializeRegistryDrivenUI())
    {
        if (bStartupEnding) return; // Widget Blueprint callbacks can initiate map travel.
        FSimulatorFileServices::WriteStartupLog(FString::Printf(
            TEXT("Start menu created and attached after %.2fs; PSO requests remaining=%u"),
            FPlatformTime::Seconds() - StartScreenInitializationStartedAt,
            FShaderPipelineCache::NumPrecompilesRemaining()));
        bStartScreenInitialized = true;
        GetWorldTimerManager().ClearTimer(StartScreenInitializationHandle);
        ClearStartupStatus();
        BeginPreStartupShaderCompilation();
        return;
    }
    if (bStartupEnding) return;
    if (Now >= NextStartupLogTime)
    {
        NextStartupLogTime = Now + 10.0;
        LogStartupReadiness(Elapsed);
    }
    // A repeating timer can execute many overdue callbacks after a driver/IO stall and consume the
    // old 100-attempt budget immediately. Re-arm once, and keep recovering when the viewport arrives.
    // PSO work is diagnostic only: never hide the menu waiting for a global shader queue to reach zero.
    GetWorldTimerManager().SetTimer(StartScreenInitializationHandle, this,
        &AMainGameMode::TryInitializeStartScreen, Elapsed < 5.0 ? 0.25f : 1.0f, false);
}

void AMainGameMode::ShowStartupStatus(const FText& Message)
{
    UWorld* World = GetWorld();
    UGameViewportClient* Viewport = IsValid(World) ? World->GetGameViewport() : nullptr;
    if (!IsValid(Viewport)) return;
    if (StartupStatusViewport.Get() != Viewport) ClearStartupStatus();
    if (!StartupStatusWidget.IsValid())
    {
        StartupStatusWidget = SNew(SBorder)
            .Visibility(EVisibility::HitTestInvisible)
            .BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
            .BorderBackgroundColor(FLinearColor(0.035f, 0.045f, 0.065f, 1.0f))
            .HAlign(HAlign_Center).VAlign(VAlign_Center).Padding(32.0f)
            [
                SAssignNew(StartupStatusText, STextBlock)
                .Font(FCoreStyle::GetDefaultFontStyle("Regular", 20))
                .ColorAndOpacity(FLinearColor::White)
                .Justification(ETextJustify::Center).AutoWrapText(true).Text(Message)
            ];
        StartupStatusViewport = Viewport;
        Viewport->AddViewportWidgetContent(StartupStatusWidget.ToSharedRef(), 10000);
    }
    else if (StartupStatusText.IsValid())
    {
        StartupStatusText->SetText(Message);
    }
}

void AMainGameMode::ClearStartupStatus()
{
    if (StartupStatusWidget.IsValid())
    {
        if (UGameViewportClient* Viewport = StartupStatusViewport.Get())
            Viewport->RemoveViewportWidgetContent(StartupStatusWidget.ToSharedRef());
    }
    StartupStatusText.Reset();
    StartupStatusWidget.Reset();
    StartupStatusViewport.Reset();
}

void AMainGameMode::BeginPreStartupShaderCompilation()
{
    if (bStartupEnding || GetNetMode() == NM_DedicatedServer)
    {
        return;
    }

    UV3DSimulatorGameInstance* SimulatorGameInstance = Cast<UV3DSimulatorGameInstance>(GetGameInstance());
    if (!IsValid(SimulatorGameInstance) || SimulatorGameInstance->HasCompletedPreStartupShaderCompilation())
    {
        InitializeStartScreenAfterBlueprintBeginPlay();
        return;
    }

    bShaderPrecompileActive = true;
    bShaderPrecompileFastModeSet = false;
    bShaderMaterialPrewarmDone = false;
    ShaderPrecompilePeakTotal = 0;
    ShaderPrecompileLastRemaining = 0;
    ShaderPrecompileZeroConsecutivePolls = 0;
    ShaderPrecompileStartedAt = FPlatformTime::Seconds();
    ShaderPrecompileLastProgressAt = ShaderPrecompileStartedAt;

    // Asynchronously pre-warm core gameplay materials in packaged/standalone builds so their
    // PSOs are compiled during this pre-startup screen instead of hitching during gameplay.
    bool bShouldPrewarmMaterials = false;
#if WITH_EDITOR
    bShouldPrewarmMaterials = (!GIsEditor && !IsRunningCommandlet());
#else
    bShouldPrewarmMaterials = !IsRunningCommandlet();
#endif

    TArray<FSoftObjectPath> MaterialPaths;
    if (bShouldPrewarmMaterials)
    {
        if (const UV3DSimulatorAssetRegistry* Registry = SimulatorGameInstance->GetAssetRegistry())
        {
            TSet<FSoftObjectPath> UniquePaths;
            auto AddMaterialPath = [&UniquePaths](const TSoftObjectPtr<UMaterialInterface>& SoftMat)
            {
                const FSoftObjectPath Path = SoftMat.ToSoftObjectPath();
                if (Path.IsValid())
                {
                    UniquePaths.Add(Path);
                }
            };

            TArray<FSoftObjectPath> V3DMaterialPaths;
            Registry->V3DMaterials.GetPreloadPaths(V3DMaterialPaths);
            for (const FSoftObjectPath& Path : V3DMaterialPaths)
            {
                if (Path.IsValid())
                {
                    UniquePaths.Add(Path);
                }
            }

            AddMaterialPath(Registry->ImpostorMaterial);
            AddMaterialPath(Registry->TerrainMaterial);
            AddMaterialPath(Registry->FoliageMaterial);
            AddMaterialPath(Registry->DecalMaterial);
            AddMaterialPath(Registry->StaticDecalLightMaterial);
            AddMaterialPath(Registry->WeatherSurfaceDecalMaterial);
            AddMaterialPath(Registry->OceanPostProcessMaterial);
            AddMaterialPath(Registry->DistanceFogPostProcessMaterial);
            AddMaterialPath(Registry->CloudMaterial);
            AddMaterialPath(Registry->WaterDecalMaterial);
            AddMaterialPath(Registry->UnderWaterMaterial);
            AddMaterialPath(Registry->PlacementGridMaterial);
            AddMaterialPath(Registry->PlacementGuideMaterial);
            AddMaterialPath(Registry->FallbackTranslucentMaterial);

            // Also discover every Material / MaterialInstance under /Game, /ShaderLibrary, and /V3DRuntime
            // via AssetRegistry so all device-specific PSOs are queued before entering gameplay.
            if (FModuleManager::Get().IsModuleLoaded(TEXT("AssetRegistry"))
                || FModuleManager::Get().LoadModulePtr<FAssetRegistryModule>(TEXT("AssetRegistry")) != nullptr)
            {
                IAssetRegistry& AssetRegistry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
                FARFilter Filter;
                Filter.ClassPaths.Add(UMaterial::StaticClass()->GetClassPathName());
                Filter.ClassPaths.Add(UMaterialInstance::StaticClass()->GetClassPathName());
                Filter.bRecursiveClasses = true;
                Filter.bRecursivePaths = true;
                Filter.PackagePaths.Add(FName(TEXT("/Game")));
                Filter.PackagePaths.Add(FName(TEXT("/ShaderLibrary")));
                Filter.PackagePaths.Add(FName(TEXT("/V3DRuntime")));
                TArray<FAssetData> DiscoveredAssets;
                AssetRegistry.GetAssets(Filter, DiscoveredAssets);
                for (const FAssetData& Asset : DiscoveredAssets)
                {
                    const FSoftObjectPath Path = Asset.GetSoftObjectPath();
                    if (Path.IsValid())
                    {
                        UniquePaths.Add(Path);
                    }
                }
            }

            MaterialPaths = UniquePaths.Array();
        }
    }

    if (!MaterialPaths.IsEmpty())
    {
        ShaderPrewarmStreamHandle = UAssetManager::GetStreamableManager().RequestAsyncLoad(
            MoveTemp(MaterialPaths),
            FStreamableDelegate::CreateWeakLambda(this, [this]()
            {
                if (ShaderPrewarmStreamHandle.IsValid())
                {
                    TArray<UObject*> LoadedAssets;
                    ShaderPrewarmStreamHandle->GetLoadedAssets(LoadedAssets);
                    for (UObject* Obj : LoadedAssets)
                    {
                        if (UMaterialInterface* Mat = Cast<UMaterialInterface>(Obj); IsValid(Mat))
                        {
                            Mat->EnsureIsComplete();
                        }
                    }
                }
                bShaderMaterialPrewarmDone = true;
            }),
            FStreamableManager::AsyncLoadHighPriority);
        if (!ShaderPrewarmStreamHandle.IsValid() || ShaderPrewarmStreamHandle->HasLoadCompleted())
        {
            bShaderMaterialPrewarmDone = true;
        }
    }
    else
    {
        bShaderMaterialPrewarmDone = true;
    }

    const uint32 InitialRemaining = FShaderPipelineCache::NumPrecompilesRemaining();
    if (InitialRemaining == 0 && bShaderMaterialPrewarmDone)
    {
        FinishPreStartupShaderCompilation(false);
        return;
    }

    if (InitialRemaining > 0)
    {
        FShaderPipelineCache::SetBatchMode(FShaderPipelineCache::BatchMode::Fast);
        FShaderPipelineCache::ResumeBatching();
        bShaderPrecompileFastModeSet = true;
        ShaderPrecompilePeakTotal = InitialRemaining;
        ShaderPrecompileLastRemaining = InitialRemaining;
        UpdateShaderPrecompileOverlay(0.0f, 0, InitialRemaining, InitialRemaining, !bShaderMaterialPrewarmDone);
        FSimulatorFileServices::WriteStartupLog(FString::Printf(
            TEXT("Pre-startup shader compilation started: remaining=%u"), InitialRemaining));
    }

    GetWorldTimerManager().SetTimer(
        ShaderPrecompileTimerHandle,
        this,
        &AMainGameMode::PollPreStartupShaderCompilation,
        0.10f,
        true);
}

void AMainGameMode::PollPreStartupShaderCompilation()
{
    if (bStartupEnding || !bShaderPrecompileActive)
    {
        GetWorldTimerManager().ClearTimer(ShaderPrecompileTimerHandle);
        return;
    }

    const double Now = FPlatformTime::Seconds();
    uint32 Remaining = FShaderPipelineCache::NumPrecompilesRemaining();
#if WITH_EDITOR
    if (GShaderCompilingManager)
    {
        Remaining += static_cast<uint32>(FMath::Max(0, GShaderCompilingManager->GetNumRemainingJobs()));
    }
#endif

    if (Remaining > 0)
    {
        ShaderPrecompileZeroConsecutivePolls = 0;

        if (!bShaderPrecompileFastModeSet)
        {
            FShaderPipelineCache::SetBatchMode(FShaderPipelineCache::BatchMode::Fast);
            FShaderPipelineCache::ResumeBatching();
            bShaderPrecompileFastModeSet = true;
            FSimulatorFileServices::WriteStartupLog(FString::Printf(
                TEXT("Pre-startup shader compilation engaged: remaining=%u"), Remaining));
        }

        if (Remaining > ShaderPrecompilePeakTotal)
        {
            ShaderPrecompilePeakTotal = Remaining;
        }
        if (Remaining != ShaderPrecompileLastRemaining)
        {
            ShaderPrecompileLastRemaining = Remaining;
            ShaderPrecompileLastProgressAt = Now;
        }

        const uint32 Completed = (ShaderPrecompilePeakTotal > Remaining)
            ? (ShaderPrecompilePeakTotal - Remaining)
            : 0;
        const float Progress = (ShaderPrecompilePeakTotal > 0)
            ? FMath::Clamp(static_cast<float>(Completed) / static_cast<float>(ShaderPrecompilePeakTotal), 0.0f, 0.99f)
            : 0.0f;

        UpdateShaderPrecompileOverlay(Progress, Completed, ShaderPrecompilePeakTotal, Remaining, !bShaderMaterialPrewarmDone);

        // Safety watchdog: never deadlock startup if a GPU driver stalls on a broken PSO.
        if ((Now - ShaderPrecompileLastProgressAt) >= 90.0)
        {
            FinishPreStartupShaderCompilation(true);
        }
        return;
    }

    // Remaining == 0
    if (!bShaderMaterialPrewarmDone)
    {
        // Only show the overlay if material pre-warm itself takes noticeably long (> 0.35s)
        // so devices with warm shader caches skip straight into the menu without flashing UI.
        if ((Now - ShaderPrecompileStartedAt) >= 0.35)
        {
            UpdateShaderPrecompileOverlay(0.0f, 0, 0, 0, true);
        }
        if ((Now - ShaderPrecompileStartedAt) >= 60.0)
        {
            FinishPreStartupShaderCompilation(true);
        }
        return;
    }

    if (ShaderPrecompilePeakTotal == 0)
    {
        // Device shader cache is already warm; proceed immediately.
        FinishPreStartupShaderCompilation(false);
        return;
    }

    UpdateShaderPrecompileOverlay(1.0f, ShaderPrecompilePeakTotal, ShaderPrecompilePeakTotal, 0, false);
    if (++ShaderPrecompileZeroConsecutivePolls >= 2)
    {
        FinishPreStartupShaderCompilation(false);
    }
}

void AMainGameMode::FinishPreStartupShaderCompilation(bool bTimedOut)
{
    if (!bShaderPrecompileActive)
    {
        return;
    }
    bShaderPrecompileActive = false;

    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(ShaderPrecompileTimerHandle);
    }

    if (bShaderPrecompileFastModeSet)
    {
        FShaderPipelineCache::SetBatchMode(FShaderPipelineCache::BatchMode::Background);
        bShaderPrecompileFastModeSet = false;
    }

    // Release temporary strong material references immediately so menu RAM stays lean.
    if (ShaderPrewarmStreamHandle.IsValid())
    {
        ShaderPrewarmStreamHandle->ReleaseHandle();
        ShaderPrewarmStreamHandle.Reset();
    }

    ClearShaderPrecompileOverlay();

    if (UV3DSimulatorGameInstance* SimulatorGameInstance = Cast<UV3DSimulatorGameInstance>(GetGameInstance()))
    {
        SimulatorGameInstance->MarkPreStartupShaderCompilationCompleted();
    }

    const double Elapsed = FMath::Max(0.0, FPlatformTime::Seconds() - ShaderPrecompileStartedAt);
    const uint32 Remaining = FShaderPipelineCache::NumPrecompilesRemaining();
    if (bTimedOut)
    {
        UE_LOG(LogTemp, Warning,
            TEXT("[ShaderPrecompile] Timed out after %.2fs with %u/%u PSOs remaining; proceeding to main menu."),
            Elapsed, Remaining, ShaderPrecompilePeakTotal);
        FSimulatorFileServices::WriteStartupLog(FString::Printf(
            TEXT("Pre-startup shader compilation timed out after %.2fs (remaining=%u peak=%u)"),
            Elapsed, Remaining, ShaderPrecompilePeakTotal));
    }
    else if (ShaderPrecompilePeakTotal > 0)
    {
        FSimulatorFileServices::WriteStartupLog(FString::Printf(
            TEXT("Pre-startup shader compilation completed: compiled=%u elapsed=%.2fs"),
            ShaderPrecompilePeakTotal, Elapsed));
    }

    if (!bStartupEnding)
    {
        InitializeStartScreenAfterBlueprintBeginPlay();
    }
}

void AMainGameMode::UpdateShaderPrecompileOverlay(
    float Progress,
    uint32 Completed,
    uint32 Total,
    uint32 Remaining,
    bool bLoadingMaterials)
{
    UWorld* World = GetWorld();
    UGameViewportClient* Viewport = IsValid(World) ? World->GetGameViewport() : nullptr;
    if (!IsValid(Viewport))
    {
        return;
    }
    if (ShaderPrecompileViewport.Get() != Viewport)
    {
        ClearShaderPrecompileOverlay();
    }

    const float ClampedProgress = FMath::Clamp(Progress, 0.0f, 1.0f);
    FText StatusText;
    if (Total > 0)
    {
        const int32 Percent = FMath::Clamp(FMath::RoundToInt(ClampedProgress * 100.0f), 0, 100);
        StatusText = FText::FromString(FString::Printf(
            TEXT("%d%%  (%u / %u)  -  %u remaining"),
            Percent, Completed, Total, Remaining));
    }
    else if (bLoadingMaterials)
    {
        StatusText = NSLOCTEXT("V3DStartup", "PreparingShaders", "Preparing shader cache for your GPU...");
    }
    else
    {
        StatusText = NSLOCTEXT("V3DStartup", "FinalizingShaders", "Finalizing shaders...");
    }

    if (!ShaderPrecompileWidget.IsValid())
    {
        ShaderPrecompileWidget = SNew(SBorder)
            .Visibility(EVisibility::Visible)
            .BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
            .BorderBackgroundColor(FLinearColor(0.030f, 0.038f, 0.055f, 0.98f))
            .HAlign(HAlign_Center)
            .VAlign(VAlign_Center)
            .Padding(32.0f)
            [
                SNew(SBox)
                .WidthOverride(520.0f)
                [
                    SNew(SBorder)
                    .BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
                    .BorderBackgroundColor(FLinearColor(0.065f, 0.080f, 0.110f, 0.96f))
                    .Padding(FMargin(28.0f, 24.0f))
                    [
                        SNew(SVerticalBox)
                        + SVerticalBox::Slot()
                        .AutoHeight()
                        .HAlign(HAlign_Center)
                        .Padding(0.0f, 0.0f, 0.0f, 8.0f)
                        [
                            SNew(STextBlock)
                            .Font(FCoreStyle::GetDefaultFontStyle("Bold", 20))
                            .ColorAndOpacity(FLinearColor::White)
                            .Justification(ETextJustify::Center)
                            .Text(NSLOCTEXT("V3DStartup", "CompilingShadersTitle", "Compiling Shaders"))
                        ]
                        + SVerticalBox::Slot()
                        .AutoHeight()
                        .HAlign(HAlign_Center)
                        .Padding(0.0f, 0.0f, 0.0f, 18.0f)
                        [
                            SNew(STextBlock)
                            .Font(FCoreStyle::GetDefaultFontStyle("Regular", 11))
                            .ColorAndOpacity(FLinearColor(0.74f, 0.79f, 0.86f, 1.0f))
                            .Justification(ETextJustify::Center)
                            .AutoWrapText(true)
                            .Text(NSLOCTEXT("V3DStartup", "CompilingShadersDesc",
                                "Compiling shaders for your GPU before startup to prevent hitches during gameplay."))
                        ]
                        + SVerticalBox::Slot()
                        .AutoHeight()
                        .Padding(0.0f, 0.0f, 0.0f, 12.0f)
                        [
                            SNew(SBox)
                            .HeightOverride(14.0f)
                            [
                                SAssignNew(ShaderPrecompileProgressBar, SProgressBar)
                                .Percent(Total > 0 ? TOptional<float>(ClampedProgress) : TOptional<float>())
                                .FillColorAndOpacity(FLinearColor(0.24f, 0.58f, 0.96f, 1.0f))
                            ]
                        ]
                        + SVerticalBox::Slot()
                        .AutoHeight()
                        .HAlign(HAlign_Center)
                        [
                            SAssignNew(ShaderPrecompileStatusText, STextBlock)
                            .Font(FCoreStyle::GetDefaultFontStyle("Regular", 12))
                            .ColorAndOpacity(FLinearColor(0.88f, 0.92f, 0.98f, 1.0f))
                            .Justification(ETextJustify::Center)
                            .Text(StatusText)
                        ]
                    ]
                ]
            ];

        ShaderPrecompileViewport = Viewport;
        Viewport->AddViewportWidgetContent(ShaderPrecompileWidget.ToSharedRef(), 10000);
        return;
    }

    if (ShaderPrecompileProgressBar.IsValid())
    {
        ShaderPrecompileProgressBar->SetPercent(Total > 0 ? TOptional<float>(ClampedProgress) : TOptional<float>());
    }
    if (ShaderPrecompileStatusText.IsValid())
    {
        ShaderPrecompileStatusText->SetText(StatusText);
    }
}

void AMainGameMode::ClearShaderPrecompileOverlay()
{
    if (ShaderPrecompileWidget.IsValid())
    {
        if (UGameViewportClient* Viewport = ShaderPrecompileViewport.Get())
        {
            Viewport->RemoveViewportWidgetContent(ShaderPrecompileWidget.ToSharedRef());
        }
    }
    ShaderPrecompileProgressBar.Reset();
    ShaderPrecompileStatusText.Reset();
    ShaderPrecompileWidget.Reset();
    ShaderPrecompileViewport.Reset();
}

void AMainGameMode::LogStartupReadiness(double ElapsedSeconds) const
{
    UWorld* World = GetWorld();
    APlayerController* Player = IsValid(World) ? UGameplayStatics::GetPlayerController(this, 0) : nullptr;
    const UV3DSimulatorGameInstance* Instance = Cast<UV3DSimulatorGameInstance>(GetGameInstance());
    const UV3DSimulatorAssetRegistry* Registry = IsValid(Instance) ? Instance->GetAssetRegistry() : nullptr;
    FSimulatorFileServices::WriteStartupLog(FString::Printf(
        TEXT("UI startup pending: elapsed=%.2fs player=%d localPlayer=%d gameViewport=%d registry=%s startClass=%s classLoaded=%d PSORemaining=%u asyncLoading=%d failure=%s"),
        ElapsedSeconds, IsValid(Player), IsValid(Player) && Player->GetLocalPlayer() != nullptr,
        IsValid(World) && World->GetGameViewport() != nullptr, *GetNameSafe(Registry),
        Registry ? *Registry->StartMenuWidgetClass.ToSoftObjectPath().ToString() : TEXT("<none>"),
        Registry && Registry->StartMenuWidgetClass.IsValid(),
        FShaderPipelineCache::NumPrecompilesRemaining(), IsAsyncLoading(), *LastStartScreenFailure));
}

bool AMainGameMode::InitializeRegistryDrivenUI()
{
    LastStartScreenFailure.Reset();
    UWorld* World = GetWorld();
    APlayerController* PlayerController = IsValid(World) ? UGameplayStatics::GetPlayerController(this, 0) : nullptr;
    if (!IsValid(World) || !IsValid(PlayerController) || !PlayerController->IsLocalController()
        || !PlayerController->GetLocalPlayer() || !World->GetGameViewport())
    {
        LastStartScreenFailure = TEXT("Local player or game viewport is not ready");
        return false;
    }

    UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    if (!IsValid(Registry))
    {
        LastStartScreenFailure = TEXT("GameInstance could not initialize AssetRegistry");
        UE_LOG(LogTemp, Error, TEXT("MainGameMode cannot initialize registry-driven UI because the central AssetRegistry is unavailable."));
        return false;
    }

    const auto AddTopLevelWidget = [](UUserWidget* Widget, const int32 ZOrder)
    {
        if (IsValid(Widget) && !Widget->IsInViewport())
        {
            Widget->AddToPlayerScreen(ZOrder);
        }
    };

    if (!IsValid(StartMenuWidget))
    {
        UClass* WidgetClass = Registry->StartMenuWidgetClass.LoadSynchronous();
        if (!IsUsableWidgetClass(WidgetClass, UMainWorldWidget::StaticClass()))
        {
            WidgetClass = UMainWorldWidget::StaticClass();
        }
        UMainWorldWidget* Widget = CreateWidget<UMainWorldWidget>(PlayerController, WidgetClass);
        if (!IsValid(Widget))
        {
            LastStartScreenFailure = FString::Printf(
                TEXT("CreateWidget failed: class=%s player=%s world=%s"),
                *WidgetClass->GetPathName(), *GetPathNameSafe(PlayerController), *GetPathNameSafe(World));
            return false;
        }
        if (bStartupEnding) return false;
        SetStartMenuWidget(Widget);
        AddTopLevelWidget(Widget, 10);
        if (bStartupEnding) return false;
    }

    if (!IsValid(WorldSelectionWidget))
    {
        UClass* WidgetClass = Registry->WorldSelectionWidgetClass.LoadSynchronous();
        if (!IsUsableWidgetClass(WidgetClass, UWorldSelectionWidget::StaticClass()))
            WidgetClass = UWorldSelectionWidget::StaticClass();
        UWorldSelectionWidget* Widget = CreateWidget<UWorldSelectionWidget>(PlayerController, WidgetClass);
        if (bStartupEnding) return false;
        SetWorldSelectionWidget(Widget);
        AddTopLevelWidget(Widget, 11);
        if (bStartupEnding) return false;
    }

    if (!IsValid(MultiplayerMenuWidget))
    {
        UClass* WidgetClass = Registry->MultiplayerMenuWidgetClass.LoadSynchronous();
        if (!IsUsableWidgetClass(WidgetClass, UMainWorldWidget::StaticClass()))
            WidgetClass = UMultiplayerMenuWidget::StaticClass();
        UMainWorldWidget* Widget = CreateWidget<UMainWorldWidget>(PlayerController, WidgetClass);
        if (bStartupEnding) return false;
        SetMultiplayerMenuWidget(Widget);
        AddTopLevelWidget(Widget, 12);
        if (bStartupEnding) return false;
    }

    EnsureSettingsMenuWidget();
    if (bStartupEnding) return false;

    // Use the same creation/attachment path here and when the Projects button is clicked.
    if (IsValid(StartMenuWidget))
        StartMenuWidget->EnsureProjectSelectionWidget();
    if (bStartupEnding) return false;

    AddTopLevelWidget(StartMenuWidget.Get(), 10);
    AddTopLevelWidget(WorldSelectionWidget.Get(), 11);
    AddTopLevelWidget(MultiplayerMenuWidget.Get(), 12);
    AddTopLevelWidget(SettingsWidget.Get(), 20);
    if (IsValid(StartMenuWidget) && IsValid(StartMenuWidget->GetProjectSelectionWidget()))
        AddTopLevelWidget(StartMenuWidget->GetProjectSelectionWidget(), 30);
    if (StartScreenInitializationAttempts == 1)
    {
        FSimulatorFileServices::WriteStartupLog(FString::Printf(TEXT("Start menu class=%s; instance=%s; widgetInViewport=%d"),
            *Registry->StartMenuWidgetClass.ToSoftObjectPath().ToString(), *GetNameSafe(StartMenuWidget.Get()),
            IsValid(StartMenuWidget) && StartMenuWidget->IsInViewport()));
    }
    HideAllMenuWidgets();
    const bool bMenuAttached = IsValid(StartMenuWidget) && StartMenuWidget->IsInViewport();
    if (!bMenuAttached)
        LastStartScreenFailure = TEXT("StartMenu was created but could not attach to the local player screen");
    return bMenuAttached;
}

void AMainGameMode::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    bStartupEnding = true;
    bShaderPrecompileActive = false;
    if (bShaderPrecompileFastModeSet)
    {
        FShaderPipelineCache::SetBatchMode(FShaderPipelineCache::BatchMode::Background);
        bShaderPrecompileFastModeSet = false;
    }
    if (ShaderPrewarmStreamHandle.IsValid())
    {
        ShaderPrewarmStreamHandle->CancelHandle();
        ShaderPrewarmStreamHandle.Reset();
    }
    ClearStartupStatus();
    ClearShaderPrecompileOverlay();
    if (IsValid(SettingsWidget))
    {
        SettingsWidget->OnCloseRequested.RemoveDynamic(this, &AMainGameMode::ReturnFromSettings);
    }

    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(StartScreenInitializationHandle);
        World->GetTimerManager().ClearTimer(ShaderPrecompileTimerHandle);
        World->GetTimerManager().ClearTimer(GameplayTravelWatchdogHandle);
        World->GetTimerManager().ClearTimer(WorldSelectionReturnInputGuardHandle);
    }
    HideAllMenuWidgets();

    if (IsValid(StartMenuWidget) && IsValid(StartMenuWidget->GetProjectSelectionWidget())) StartMenuWidget->GetProjectSelectionWidget()->RemoveFromParent();
    if (IsValid(StartMenuWidget)) StartMenuWidget->RemoveFromParent();
    if (IsValid(WorldSelectionWidget)) WorldSelectionWidget->RemoveFromParent();
    if (IsValid(MultiplayerMenuWidget)) MultiplayerMenuWidget->RemoveFromParent();
    if (IsValid(SettingsWidget)) SettingsWidget->RemoveFromParent();
    StartMenuWidget = nullptr;
    WorldSelectionWidget = nullptr;
    MultiplayerMenuWidget = nullptr;
    SettingsWidget = nullptr;

    // Do not force garbage collection from EndPlay. During level travel this can block asset loading
    // and make the editor/game appear stuck around the loading-progress phase. Editor-only world-travel
    // cleanup is owned by the engine/runtime teardown path; no project editor module participates.
    Super::EndPlay(EndPlayReason);
}

void AMainGameMode::InitializeStartScreenAfterBlueprintBeginPlay()
{
    bool bOpenWorldSelection = false;

    if (UGameManagerSubSystem* GameManager = UGameManagerSubSystem::GetSubSystem(this))
    {
        // Runtime world memory is released only after the destination menu level has finished loading.
        if (GameManager->HasPendingMainWorldRuntimePurge())
        {
            GameManager->ReleaseMainWorldRuntimeMemory(true);
        }

        // Keep the request alive until the return-input guard is released. This lets lower-level
        // world-travel code reject any stale callback that tries to reopen gameplay during arrival.
        bOpenWorldSelection = GameManager->ShouldOpenWorldSelectionMenuOnNextMainWorld();
    }

    if (bOpenWorldSelection)
    {
        // Arm before widget construction so WBP Construct callbacks cannot immediately
        // reopen the previously selected gameplay world.
        bWorldSelectionReturnInputGuardActive = true;
        ShowWorldSelectionMenu();
    }
    else
    {
        CancelWorldSelectionReturnInputGuard();
        ShowStartMenu();
    }
}

void AMainGameMode::StartGame()
{
    ShowWorldSelectionMenu();
}

void AMainGameMode::ReturnToMainMenuFromWorldSelection()
{
    if (IsWorldSelectionReturnBlocked())
    {
        UE_LOG(LogTemp, Display,
            TEXT("[WorldSelection] Ignored a carried-over Back callback while the return input guard is active."));
        return;
    }

    if (bGameplayWorldTravelPending)
    {
        UE_LOG(LogTemp, Display,
            TEXT("[WorldSelection] Ignored a return-to-main-menu callback because travel to world '%s' is already pending."),
            *PendingGameplayWorldFolderName);
        return;
    }

    if (UGameManagerSubSystem* GameManager = UGameManagerSubSystem::GetSubSystem(this))
    {
        GameManager->ClearWorldSelectionMenuRequest();
        GameManager->SetGamePaused(false);
    }

    ShowStartMenu();
}

void AMainGameMode::ShowStartMenu()
{
    if (IsWorldSelectionReturnBlocked() || bGameplayWorldTravelPending)
    {
        return;
    }
    CancelWorldSelectionReturnInputGuard();
    if (UGameManagerSubSystem* GameManager = UGameManagerSubSystem::GetSubSystem(this))
    {
        GameManager->ClearWorldSelectionMenuRequest();
    }
    HideAllMenuWidgets();
    if (IsValid(StartMenuWidget))
    {
        StartMenuWidget->SetVisibility(ESlateVisibility::Visible);
    }
    else
    {
        UE_LOG(LogTemp, Warning, TEXT("MainGameMode has no registered StartMenu widget."));
    }
    ApplyMenuInputMode(StartMenuWidget.Get());
}

void AMainGameMode::ShowWorldSelectionMenu()
{
    if (bGameplayWorldTravelPending)
    {
        return;
    }
    RequestWorldFolderScan();
    if (!IsValid(WorldSelectionWidget) || !WorldSelectionWidget->IsInViewport()) return;
    HideAllMenuWidgets();
    WorldSelectionWidget->SetIsEnabled(!bWorldSelectionReturnInputGuardActive);
    WorldSelectionWidget->SetVisibility(ESlateVisibility::Visible);
    ApplyMenuInputMode(WorldSelectionWidget.Get());
    if (bWorldSelectionReturnInputGuardActive)
    {
        BeginWorldSelectionReturnInputGuard();
    }
}

void AMainGameMode::ShowMultiplayerMenu()
{
    if (IsWorldSelectionReturnBlocked() || bGameplayWorldTravelPending)
    {
        return;
    }
    CancelWorldSelectionReturnInputGuard();
    RequestWorldFolderScan();
    if (!IsValid(MultiplayerMenuWidget))
    {
        if (APlayerController* PC = UGameplayStatics::GetPlayerController(this, 0);
            IsValid(PC) && PC->IsLocalController() && PC->GetLocalPlayer())
        {
            const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
            UClass* WidgetClass = IsValid(Registry) ? Registry->MultiplayerMenuWidgetClass.LoadSynchronous() : nullptr;
            if (!IsUsableWidgetClass(WidgetClass, UMainWorldWidget::StaticClass()))
            {
                WidgetClass = UMultiplayerMenuWidget::StaticClass();
            }
            if (UMainWorldWidget* Created = CreateWidget<UMainWorldWidget>(PC, WidgetClass); IsValid(Created))
            {
                SetMultiplayerMenuWidget(Created);
                Created->AddToPlayerScreen(12);
            }
        }
    }
    if (!IsValid(MultiplayerMenuWidget)) return;
    if (!MultiplayerMenuWidget->IsInViewport())
    {
        MultiplayerMenuWidget->AddToPlayerScreen(12);
    }
    MultiplayerMenuWidget->SetWorldSelectionData(FolderNameMap);
    HideAllMenuWidgets();
    MultiplayerMenuWidget->SetVisibility(ESlateVisibility::Visible);
    ApplyMenuInputMode(MultiplayerMenuWidget.Get());
}

void AMainGameMode::RequestWorldFolderScan()
{
    if (bWorldFolderScanPending || bStartupEnding) return;
    bWorldFolderScanPending = true;
    const uint64 Generation = ++WorldFolderScanGeneration;
    const TWeakObjectPtr<AMainGameMode> WeakThis(this);
    const bool bQueued = FSafeFileIO::RunTrackedWorker(
        [WeakThis, Generation, Root = V3DSimulatorPaths::WorldsRoot()]()
        {
            // Directory decode and JSON parsing use native values only. Scan one archive at a
            // time to bound decompression memory independently of the number of installed worlds.
            TMap<FString, FString> Results = ScanMenuWorldArchives(Root);
            FSafeFileIO::DispatchTrackedGameThread([WeakThis, Generation, Results = MoveTemp(Results)]() mutable
            {
                AMainGameMode* Self = WeakThis.Get();
                if (!Self || Self->bStartupEnding || Self->WorldFolderScanGeneration != Generation) return;
                Self->bWorldFolderScanPending = false;
                if (Self->FolderNameMap.OrderIndependentCompareEqual(Results)) return;
                Self->FolderNameMap = MoveTemp(Results);
                Self->UpdateWorldFolderWidgets();
            });
        });
    if (!bQueued) bWorldFolderScanPending = false;
}

void AMainGameMode::RefreshWorldFolderNameMap()
{
    // This explicit Blueprint refresh has a synchronous contract: callers can immediately read
    // the new list. A slower menu-initiated scan must never overwrite its newer results.
    ++WorldFolderScanGeneration;
    bWorldFolderScanPending = false;
    FolderNameMap = ScanMenuWorldArchives(V3DSimulatorPaths::WorldsRoot());
    UpdateWorldFolderWidgets();
}

void AMainGameMode::UpdateWorldFolderWidgets()
{
    if (IsValid(WorldSelectionWidget))
    {
        WorldSelectionWidget->SetWorldSelectionData(FolderNameMap);
    }

    if (IsValid(MultiplayerMenuWidget))
    {
        MultiplayerMenuWidget->SetWorldSelectionData(FolderNameMap);
    }
}

bool AMainGameMode::TryResolveWorldFolderKey(const FString& WorldFolderKey, FString& OutFolderName) const
{
    const FString ExactKey = WorldFolderKey.TrimStartAndEnd();
    FString SafeKey;
    if (!UGameManagerSubSystem::TryNormalizeWorldFolderName(ExactKey, SafeKey, false)
        || SafeKey != ExactKey
        || !FolderNameMap.Contains(ExactKey))
    {
        OutFolderName.Reset();
        return false;
    }

    OutFolderName = ExactKey;
    return true;
}

const FV3DWorldLaunchProfile* AMainGameMode::FindWorldLaunchProfile(const FString& WorldFolderName) const
{
    const FString NormalizedFolderName = NormalizeMainWorldString(WorldFolderName);
    if (NormalizedFolderName.IsEmpty())
    {
        return nullptr;
    }

    const UV3DSimulatorAssetRegistry* Registry =
        UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    if (!IsValid(Registry))
    {
        return nullptr;
    }

    const FV3DWorldLaunchProfile* Match = nullptr;
    for (const FV3DWorldLaunchProfile& Profile : Registry->WorldLaunchProfiles)
    {
        const FString ProfileFolderName = NormalizeMainWorldString(Profile.WorldFolderName);
        if (!ProfileFolderName.Equals(NormalizedFolderName, ESearchCase::IgnoreCase))
        {
            continue;
        }

        if (Match)
        {
            UE_LOG(LogTemp, Warning,
                TEXT("[WorldTravel] Duplicate launch profile for folder '%s'. The first profile is used."),
                *NormalizedFolderName);
            continue;
        }
        Match = &Profile;
    }

    return Match;
}

void AMainGameMode::ResolveWorldLaunch(
    const FString& WorldFolderName,
    bool bForHost,
    TSoftObjectPtr<UWorld>& OutWorld,
    FString& OutResolutionSource) const
{
    const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    OutWorld = Registry ? (bForHost ? Registry->HostWorld : Registry->GameplayWorld) : TSoftObjectPtr<UWorld>();
    OutResolutionSource = bForHost ? FString(TEXT("Common HostWorld (GameMode from World Settings)")) : FString(TEXT("Common GameplayWorld (GameMode from World Settings)"));
    const FV3DWorldLaunchProfile* Profile = FindWorldLaunchProfile(WorldFolderName);
    if (!Profile) return;
    TSoftObjectPtr<UWorld> ProfileWorld = bForHost ? Profile->HostWorld : Profile->SinglePlayerWorld;
    if (!ProfileWorld.IsNull())
    {
        OutWorld = ProfileWorld;
        OutResolutionSource = TEXT("Profile world (GameMode from World Settings)");
    }
}

void AMainGameMode::OpenSinglePlayerWorldByFolderName(const FString& WorldFolderName)
{
    const FScopedSimulatorLoadCheckpoint Checkpoint(TEXT("World.SinglePlayerSelection: ") + WorldFolderName);
    if (IsWorldSelectionReturnBlocked())
    {
        UE_LOG(LogTemp, Display,
            TEXT("[WorldSelection] Ignored carried-over activation for '%s' while the return input guard is active."),
            *WorldFolderName);
        return;
    }

    if (bGameplayWorldTravelPending)
    {
        UE_LOG(LogTemp, Display,
            TEXT("[WorldSelection] Ignored duplicate world click '%s'; travel to '%s' is already pending."),
            *WorldFolderName,
            *PendingGameplayWorldFolderName);
        return;
    }

    FString ResolvedFolderName;
    if (!TryResolveWorldFolderKey(WorldFolderName, ResolvedFolderName))
    {
        UE_LOG(LogTemp, Warning, TEXT("MainGameMode cannot open single-player world. Unknown world folder key: %s"), *WorldFolderName);
        if (IsValid(WorldSelectionWidget)) WorldSelectionWidget->SetIsEnabled(true);
        return;
    }

    // Re-read the selected file. It may have been rebuilt or replaced since the menu scan.
    if (bWorldLaunchValidationPending || bStartupEnding) return;
    bWorldLaunchValidationPending = true;
    const uint64 Generation = ++WorldLaunchValidationGeneration;
    const FString Path = FGWorldArchive::ResolveWorldArchivePath(FPaths::Combine(V3DSimulatorPaths::WorldsRoot(), ResolvedFolderName));
    const TWeakObjectPtr<AMainGameMode> WeakThis(this);
    const bool bQueued = FSafeFileIO::RunTrackedWorker(
        [WeakThis, Generation, Path, Folder = MoveTemp(ResolvedFolderName)]() mutable
        {
            FMenuArchiveProject Project;
            FString Error;
            const bool bValidWorld = ReadMenuArchiveProject(Path, Folder, Project, Error)
                && Project.bParsed && Project.Config.ProjectType == EV3DSimulatorProjectType::World;
            FSafeFileIO::DispatchTrackedGameThread([WeakThis, Generation, bValidWorld,
                Folder = MoveTemp(Folder), DetectedType = MoveTemp(Project.DetectedType)]()
            {
                AMainGameMode* Self = WeakThis.Get();
                if (!Self || Self->bStartupEnding || Self->WorldLaunchValidationGeneration != Generation) return;
                Self->bWorldLaunchValidationPending = false;
                if (bValidWorld)
                {
                    Self->StartValidatedSinglePlayerWorld(Folder);
                    return;
                }
                const FString Message = FString::Printf(
                    TEXT("The selected file '%s' is not a World project (Detected ProjectType: %s).\n\nOnly World-type (V3dType=0) .v3dx/.v3d archives placed under V3Ds can be loaded in Singleplay (Module-type V3dType=1 .v3dx archives belong under V3Ds/Modules). Loading has been cancelled."),
                    *Folder, *DetectedType);
                UE_LOG(LogTemp, Warning, TEXT("[WorldSelection] %s"), *Message);
                if (IsValid(Self->WorldSelectionWidget))
                    Self->WorldSelectionWidget->ShowWarningDialog(TEXT("Cannot Load World"), Message);
            });
        });
    if (!bQueued)
    {
        bWorldLaunchValidationPending = false;
        if (IsValid(WorldSelectionWidget)) WorldSelectionWidget->SetIsEnabled(true);
    }
}

void AMainGameMode::StartValidatedSinglePlayerWorld(const FString& ResolvedFolderName)
{
    TSoftObjectPtr<UWorld> SelectedGameplayWorld;
    FString LaunchResolutionSource;
    ResolveWorldLaunch(ResolvedFolderName, false, SelectedGameplayWorld, LaunchResolutionSource);

    if (SelectedGameplayWorld.IsNull())
    {
        UE_LOG(LogTemp, Error,
            TEXT("[WorldSelection] Cannot open world '%s': neither the folder profile nor GameplayWorld has a map assigned."),
            *ResolvedFolderName);
        if (IsValid(WorldSelectionWidget)) WorldSelectionWidget->SetIsEnabled(true);
        return;
    }

    if (!ValidateLaunchWorld(SelectedGameplayWorld, TEXT("single-player gameplay")))
    {
        UE_LOG(LogTemp, Error, TEXT("[WorldSelection] Refused to load '%s' because its world reference is invalid."), *ResolvedFolderName);
        if (IsValid(WorldSelectionWidget)) WorldSelectionWidget->SetIsEnabled(true);
        return;
    }

    if (const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
        IsValid(Registry) && SameWorldAsset(SelectedGameplayWorld, Registry->MainWorld))
    {
        UE_LOG(LogTemp, Error,
            TEXT("[WorldTravel] Refused world '%s': GameplayWorld resolves to AssetRegistry.MainWorld (%s). "
                 "MainWorld is UI-only and must not be reused as the gameplay map."),
            *ResolvedFolderName,
            *Registry->MainWorld.ToSoftObjectPath().ToString());
        if (IsValid(WorldSelectionWidget)) WorldSelectionWidget->SetIsEnabled(true);
        return;
    }

    if (UGameManagerSubSystem* GameManager = UGameManagerSubSystem::GetSubSystem(this))
    {
        GameManager->SetCurrentWorldName(ResolvedFolderName);
        GameManager->ClearWorldSelectionMenuRequest();
        GameManager->SetGamePaused(false);
    }

    bGameplayWorldTravelPending = true;
    PendingGameplayWorldFolderName = ResolvedFolderName;

    UE_LOG(LogTemp, Display,
        TEXT("[WorldTravel] Single-player selection. Folder=%s World=%s GameMode=<map World Settings> Source=%s"),
        *ResolvedFolderName,
        *SelectedGameplayWorld.ToSoftObjectPath().ToString(),
        *LaunchResolutionSource);

    PrepareMenuForWorldTravel();

    // Arm this before world travel. Successful travel destroys this actor and clears the timer; a failed
    // travel leaves the menu world alive and restores the world list instead of showing a blank screen.
    const float WatchdogDelay = FMath::Max(1.0f, GameplayTravelFailureTimeoutSeconds);
    GetWorldTimerManager().SetTimer(
        GameplayTravelWatchdogHandle,
        this,
        &AMainGameMode::HandleGameplayTravelWatchdogExpired,
        WatchdogDelay,
        false);

    bool bTravelRequested = false;
    if (UMultiplayerWorldSubSystem* Multiplayer = UMultiplayerWorldSubSystem::Get(this))
    {
        bTravelRequested = Multiplayer->StartSinglePlayerWorld(this, ResolvedFolderName, SelectedGameplayWorld);
    }
    else
    {
        UE_LOG(LogTemp, Error,
            TEXT("[WorldSelection] Cannot travel because MultiplayerWorldSubSystem is unavailable; "
                 "refusing the old direct OpenLevel fallback so GameMode selection cannot diverge."));
    }

    if (!bTravelRequested)
    {
        UE_LOG(LogTemp, Error,
            TEXT("[WorldSelection] Failed to request travel to the assigned gameplay world. Folder=%s"),
            *ResolvedFolderName);
        GetWorldTimerManager().ClearTimer(GameplayTravelWatchdogHandle);
        bGameplayWorldTravelPending = false;
        PendingGameplayWorldFolderName.Reset();
        if (UMultiplayerWorldSubSystem* Multiplayer = UMultiplayerWorldSubSystem::Get(this))
        {
            Multiplayer->ClearRequestedWorld();
        }
        ShowWorldSelectionMenu();
        return;
    }
}

void AMainGameMode::HostMultiplayerWorldByFolderName(const FString& WorldFolderName)
{
    if (IsWorldSelectionReturnBlocked())
    {
        return;
    }

    FString ResolvedFolderName;
    if (!TryResolveWorldFolderKey(WorldFolderName, ResolvedFolderName))
    {
        UE_LOG(LogTemp, Warning, TEXT("MainGameMode cannot host multiplayer world. Unknown world folder key: %s"), *WorldFolderName);
        return;
    }

    TSoftObjectPtr<UWorld> SelectedHostWorld;
    FString LaunchResolutionSource;
    ResolveWorldLaunch(ResolvedFolderName, true, SelectedHostWorld, LaunchResolutionSource);

    if (SelectedHostWorld.IsNull())
    {
        UE_LOG(LogTemp, Warning,
            TEXT("MainGameMode cannot host world '%s': neither the folder profile nor HostWorld has a map assigned."),
            *ResolvedFolderName);
        return;
    }

    if (!ValidateLaunchWorld(SelectedHostWorld, TEXT("host gameplay")))
    {
        UE_LOG(LogTemp, Error, TEXT("[WorldTravel] Refused to host '%s' because its world reference is invalid."), *ResolvedFolderName);
        return;
    }

    if (const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
        IsValid(Registry) && SameWorldAsset(SelectedHostWorld, Registry->MainWorld))
    {
        UE_LOG(LogTemp, Error,
            TEXT("[WorldTravel] Refused host world '%s': HostWorld resolves to AssetRegistry.MainWorld (%s). "
                 "MainWorld is UI-only and must not be reused as the host gameplay map."),
            *ResolvedFolderName,
            *Registry->MainWorld.ToSoftObjectPath().ToString());
        return;
    }

    if (UGameManagerSubSystem* GameManager = UGameManagerSubSystem::GetSubSystem(this))
    {
        GameManager->SetCurrentWorldName(ResolvedFolderName);
        GameManager->ClearWorldSelectionMenuRequest();
        GameManager->SetGamePaused(false);
    }

    UE_LOG(LogTemp, Display,
        TEXT("[WorldTravel] Host selection. Folder=%s World=%s GameMode=<map World Settings> Source=%s"),
        *ResolvedFolderName,
        *SelectedHostWorld.ToSoftObjectPath().ToString(),
        *LaunchResolutionSource);

    PrepareMenuForWorldTravel();
    if (UMultiplayerWorldSubSystem* Multiplayer = UMultiplayerWorldSubSystem::Get(this))
    {
        if (!Multiplayer->HostMultiplayerWorld(this, ResolvedFolderName, SelectedHostWorld))
        {
            UE_LOG(LogTemp, Error, TEXT("[WorldTravel] Host travel request was rejected for '%s'."), *ResolvedFolderName);
            ShowMultiplayerMenu();
        }
    }
    else
    {
        UE_LOG(LogTemp, Error,
            TEXT("[WorldTravel] Cannot host because MultiplayerWorldSubSystem is unavailable; "
                 "direct OpenLevel fallback is disabled to keep GameMode selection deterministic."));
        ShowMultiplayerMenu();
    }
}

void AMainGameMode::OpenClientConnectionWorld(const FString& InServerAddress)
{
    if (IsWorldSelectionReturnBlocked())
    {
        return;
    }

    const UV3DSimulatorAssetRegistry* Registry =
        UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    const TSoftObjectPtr<UWorld> ClientWorld = Registry
        ? Registry->ClientWorld : TSoftObjectPtr<UWorld>();
    if (ClientWorld.IsNull())
    {
        UE_LOG(LogTemp, Warning, TEXT("MainGameMode cannot open the client connection world because AssetRegistry.ClientWorld is not assigned."));
        return;
    }

    SetPendingServerAddress(InServerAddress);
    PrepareMenuForWorldTravel();
    if (UMultiplayerWorldSubSystem* Multiplayer = UMultiplayerWorldSubSystem::Get(this))
    {
        Multiplayer->SetServerAddress(PendingServerAddress);
        if (!Multiplayer->OpenClientConnectionWorld(this, ClientWorld)) ShowMultiplayerMenu();
    }
}

void AMainGameMode::JoinMultiplayerServer(const FString& InServerAddress, const FString& OptionalWorldFolderName)
{
    if (IsWorldSelectionReturnBlocked())
    {
        return;
    }

    SetPendingServerAddress(InServerAddress);
    if (UGameManagerSubSystem* GameManager = UGameManagerSubSystem::GetSubSystem(this))
    {
        GameManager->ClearWorldSelectionMenuRequest();
        GameManager->SetGamePaused(false);
    }

    PrepareMenuForWorldTravel();
    if (UMultiplayerWorldSubSystem* Multiplayer = UMultiplayerWorldSubSystem::Get(this))
    {
        if (!Multiplayer->JoinMultiplayerWorld(this, PendingServerAddress, OptionalWorldFolderName)
            && !Multiplayer->CanCancelConnection()) ShowMultiplayerMenu();
    }
}

void AMainGameMode::SetPendingServerAddress(const FString& InServerAddress)
{
    PendingServerAddress = InServerAddress;
    PendingServerAddress.TrimStartAndEndInline();
    if (PendingServerAddress.IsEmpty())
    {
        PendingServerAddress = DefaultServerAddress.IsEmpty() ? FString(TEXT("127.0.0.1:7777")) : DefaultServerAddress;
    }

    if (UMultiplayerWorldSubSystem* Multiplayer = UMultiplayerWorldSubSystem::Get(this))
    {
        Multiplayer->SetServerAddress(PendingServerAddress);
    }
}

void AMainGameMode::HandleGameplayTravelWatchdogExpired()
{
    if (!bGameplayWorldTravelPending || IsActorBeingDestroyed())
    {
        return;
    }

    const FString FailedWorldFolder = PendingGameplayWorldFolderName;
    bGameplayWorldTravelPending = false;
    PendingGameplayWorldFolderName.Reset();
    if (UMultiplayerWorldSubSystem* Multiplayer = UMultiplayerWorldSubSystem::Get(this))
    {
        Multiplayer->ClearRequestedWorld();
    }

    UE_LOG(LogTemp, Error,
        TEXT("[WorldSelection] Travel to the assigned gameplay world did not complete. Restoring the world list. "
             "Confirm that the world reference is assigned and included in the packaged build. World=%s"),
        *FailedWorldFolder);

    ShowWorldSelectionMenu();
}

void AMainGameMode::BeginWorldSelectionReturnInputGuard()
{
    bWorldSelectionReturnInputGuardActive = true;
    if (IsValid(WorldSelectionWidget))
    {
        WorldSelectionWidget->SetIsEnabled(false);
    }

    const float Delay = FMath::Clamp(WorldSelectionReturnInputGuardSeconds, 0.05f, 2.0f);
    GetWorldTimerManager().ClearTimer(WorldSelectionReturnInputGuardHandle);
    GetWorldTimerManager().SetTimer(
        WorldSelectionReturnInputGuardHandle,
        this,
        &AMainGameMode::TryReleaseWorldSelectionReturnInputGuard,
        Delay,
        false);

    UE_LOG(LogTemp, Display, TEXT("[WorldSelection] Return input guard armed for %.2f seconds."), Delay);
}

bool AMainGameMode::IsWorldSelectionActivationInputHeld() const
{
    APlayerController* PlayerController = UGameplayStatics::GetPlayerController(this, 0);
    if (!PlayerController)
    {
        return false;
    }

    return PlayerController->IsInputKeyDown(EKeys::LeftMouseButton)
        || PlayerController->IsInputKeyDown(EKeys::RightMouseButton)
        || PlayerController->IsInputKeyDown(EKeys::Enter)
        || PlayerController->IsInputKeyDown(EKeys::SpaceBar)
        || PlayerController->IsInputKeyDown(EKeys::Gamepad_FaceButton_Bottom);
}

bool AMainGameMode::IsWorldSelectionReturnBlocked() const
{
    if (bWorldSelectionReturnInputGuardActive)
    {
        return true;
    }

    if (UGameManagerSubSystem* GameManager = UGameManagerSubSystem::GetSubSystem(this))
    {
        return GameManager->ShouldOpenWorldSelectionMenuOnNextMainWorld();
    }

    return false;
}

void AMainGameMode::TryReleaseWorldSelectionReturnInputGuard()
{
    if (!bWorldSelectionReturnInputGuardActive || IsActorBeingDestroyed())
    {
        return;
    }

    if (IsWorldSelectionActivationInputHeld())
    {
        // Do not expose the world buttons until the exact input that initiated Exit has been released.
        GetWorldTimerManager().SetTimer(
            WorldSelectionReturnInputGuardHandle,
            this,
            &AMainGameMode::TryReleaseWorldSelectionReturnInputGuard,
            0.05f,
            false);
        return;
    }

    bWorldSelectionReturnInputGuardActive = false;
    GetWorldTimerManager().ClearTimer(WorldSelectionReturnInputGuardHandle);
    if (UGameManagerSubSystem* GameManager = UGameManagerSubSystem::GetSubSystem(this))
    {
        // The arrival transaction is complete only now. World travel may be initiated again by a
        // deliberate button click after this point.
        GameManager->ClearWorldSelectionMenuRequest();
    }
    if (IsValid(WorldSelectionWidget))
    {
        WorldSelectionWidget->SetIsEnabled(true);
        if (WorldSelectionWidget->IsInViewport()
            && WorldSelectionWidget->GetVisibility() != ESlateVisibility::Collapsed
            && WorldSelectionWidget->GetVisibility() != ESlateVisibility::Hidden)
        {
            ApplyMenuInputMode(WorldSelectionWidget.Get());
        }
    }

    UE_LOG(LogTemp, Display, TEXT("[WorldSelection] Return input guard released; world selection is ready."));
}

void AMainGameMode::CancelWorldSelectionReturnInputGuard()
{
    bWorldSelectionReturnInputGuardActive = false;
    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(WorldSelectionReturnInputGuardHandle);
    }
    if (IsValid(WorldSelectionWidget))
    {
        WorldSelectionWidget->SetIsEnabled(true);
    }
}

bool AMainGameMode::HandleEscapeOrBackInput(const FKey& Key)
{
    if (bShaderPrecompileActive || bGameplayWorldTravelPending)
    {
        return false;
    }

    const auto IsMenuVisible = [](const UWidget* Widget)
    {
        return IsValid(Widget)
            && Widget->IsInViewport()
            && Widget->GetVisibility() != ESlateVisibility::Collapsed
            && Widget->GetVisibility() != ESlateVisibility::Hidden;
    };

    if (IsValid(StartMenuWidget))
    {
        if (UProjectSelectionWidget* ProjectWidget = StartMenuWidget->GetProjectSelectionWidget(); IsValid(ProjectWidget))
        {
            if (ProjectWidget->HandleEscapeOrBackInput())
            {
                return true;
            }
        }
    }

    if (IsMenuVisible(SettingsWidget.Get()))
    {
        return SettingsWidget->HandleEscapeOrBackInput(Key);
    }

    if (IsMenuVisible(WorldSelectionWidget.Get()))
    {
        if (WorldSelectionWidget->HandleEscapeOrBackInput())
        {
            return true;
        }
        if (IsWorldSelectionReturnBlocked())
        {
            return true;
        }
        ReturnToMainMenuFromWorldSelection();
        return true;
    }

    if (IsMenuVisible(MultiplayerMenuWidget.Get()))
    {
        ReturnToMainMenuFromWorldSelection();
        return true;
    }

    return false;
}

void AMainGameMode::PrepareMenuForWorldTravel()
{
    CancelWorldSelectionReturnInputGuard();
    HideAllMenuWidgets();
}

void AMainGameMode::HideAllMenuWidgets()
{
    // Navigating away while I/O is in flight invalidates that selection, including its completion UI.
    ++WorldLaunchValidationGeneration;
    bWorldLaunchValidationPending = false;
    if (IsValid(StartMenuWidget)) StartMenuWidget->SetVisibility(ESlateVisibility::Collapsed);
    if (IsValid(WorldSelectionWidget)) WorldSelectionWidget->SetVisibility(ESlateVisibility::Collapsed);
    if (IsValid(MultiplayerMenuWidget)) MultiplayerMenuWidget->SetVisibility(ESlateVisibility::Collapsed);
    if (IsValid(SettingsWidget)) SettingsWidget->SetVisibility(ESlateVisibility::Collapsed);
}

void AMainGameMode::ApplyMenuInputMode(UUserWidget* FocusWidget) const
{
    if (!bApplyMenuInputMode)
    {
        return;
    }

    APlayerController* PlayerController = UGameplayStatics::GetPlayerController(this, 0);
    if (!PlayerController)
    {
        return;
    }

    PlayerController->SetShowMouseCursor(true);
    PlayerController->CurrentMouseCursor = EMouseCursor::Default;
    PlayerController->bEnableClickEvents = true;
    PlayerController->bEnableMouseOverEvents = true;

    FInputModeUIOnly InputMode;
    InputMode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
    // Supplying a non-focusable SObjectWidget makes PlayerController emit an error every time a
    // menu opens. Mouse-only menu roots do not need explicit keyboard focus.
    if (IsValid(FocusWidget) && FocusWidget->IsFocusable())
    {
        InputMode.SetWidgetToFocus(FocusWidget->TakeWidget());
    }
    PlayerController->SetInputMode(InputMode);

    if (UGameViewportClient* ViewportClient = GetWorld() ? GetWorld()->GetGameViewport() : nullptr)
    {
        ViewportClient->SetMouseCaptureMode(EMouseCaptureMode::NoCapture);
        ViewportClient->SetMouseLockMode(EMouseLockMode::DoNotLock);
        ViewportClient->SetHideCursorDuringCapture(false);
        if (ViewportClient->Viewport)
        {
            ViewportClient->Viewport->CaptureMouse(false);
            ViewportClient->Viewport->LockMouseToViewport(false);
        }
    }
    if (FSlateApplication::IsInitialized())
    {
        FSlateApplication::Get().ReleaseAllPointerCapture();
        FSlateApplication::Get().QueryCursor();
    }

    // In packaged standalone builds, OS window activation can occur one frame after BeginPlay.
    // Re-release viewport mouse capture on the next tick so menu buttons always receive clicks.
    if (UWorld* World = GetWorld())
    {
        TWeakObjectPtr<const AMainGameMode> WeakGM(this);
        TWeakObjectPtr<APlayerController> WeakPC(PlayerController);
        World->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(PlayerController, [WeakGM, WeakPC]()
        {
            const AMainGameMode* StrongGM = WeakGM.Get();
            if (!StrongGM || StrongGM->bGameplayWorldTravelPending || !WeakPC.IsValid()) return;
            UWorld* CurrentWorld = WeakPC->GetWorld();
            if (UGameViewportClient* VC = IsValid(CurrentWorld) ? CurrentWorld->GetGameViewport() : nullptr)
            {
                VC->SetMouseCaptureMode(EMouseCaptureMode::NoCapture);
                VC->SetMouseLockMode(EMouseLockMode::DoNotLock);
                VC->SetHideCursorDuringCapture(false);
                if (VC->Viewport)
                {
                    VC->Viewport->CaptureMouse(false);
                    VC->Viewport->LockMouseToViewport(false);
                }
            }
            WeakPC->SetShowMouseCursor(true);
            if (FSlateApplication::IsInitialized())
            {
                FSlateApplication::Get().ReleaseAllPointerCapture();
                FSlateApplication::Get().QueryCursor();
            }
        }));
    }
}
