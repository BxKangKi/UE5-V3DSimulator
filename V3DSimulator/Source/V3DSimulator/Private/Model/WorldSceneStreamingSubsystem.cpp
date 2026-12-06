// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file WorldSceneStreamingSubsystem.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Model/WorldSceneStreamingSubsystem.h"
#include "System/V3DStreamingBudget.h"
#include "System/V3DStreamingPolicy.h"
#include "Model/V3DHISMChunkPolicy.h"

#include "Async/ParallelFor.h"
#include "Character/CharacterController.h"
#include "Camera/CameraComponent.h"
#include "GameFramework/PlayerController.h"
#include "Components/SkeletalMeshComponent.h"
#include "CoreGlobals.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/PlatformTime.h"
#include "Model/StaticActor.h"
#include "Gravity/GravityFieldComponent.h"
#include "Simulator/ModelDatabaseSubsystem.h"
#include "System/ActorHelper.h"
#include "System/SimulatorFileServices.h"
#include "System/GameManagerSubSystem.h"
#include "World/WorldData.h"
#include "Setting/GameSettings.h"
#include "System/SafeFileIO.h"
#include "System/V3DRuntimeSafety.h"
#include "System/WorldArchive.h"

namespace
{
    constexpr float StreamPollIntervalSeconds = 0.10f;
    constexpr double PlayerActorWaitTimeoutSeconds = 15.0;
    constexpr double PlayerLoadTimeoutSeconds = 60.0;

    bool EnsureStreamGameThread(const TCHAR* Context)
    {
        return ensureMsgf(IsInGameThread(), TEXT("%s must run on the game thread"), Context);
    }


    // Snapshot arithmetic is native-only. ParallelFor joins before returning, so no worker can
    // retain scene rows past StopWorldStreaming or a Blueprint callback that starts another world.
    void BuildSceneSelectionPlan(const TArray<FWorldSceneStreamRecord>& Records,
        const FV3DStreamingEvaluationInputs& View, TArray<int32>& OutOrder, TArray<uint8>& OutUnloadRange)
    {
        struct FRange { double DistanceSq = 0.0; bool bLoad = false; };
        TArray<FRange> Ranges;
        Ranges.SetNum(Records.Num());
        OutUnloadRange.SetNumUninitialized(Records.Num());
        constexpr int32 BatchSize = 128;
        const int32 BatchCount = FMath::DivideAndRoundUp(Records.Num(), BatchSize);
        ParallelFor(BatchCount, [&](const int32 Batch)
        {
            const int32 End = FMath::Min(Records.Num(), (Batch + 1) * BatchSize);
            for (int32 I = Batch * BatchSize; I < End; ++I)
            {
                const FWorldSceneStreamRecord& Record = Records[I];
                const bool bFinite = FV3DRuntimeSafety::IsFiniteVector(Record.Bounds.Center) && FV3DRuntimeSafety::IsFiniteVector(Record.Bounds.Size);
                if (!bFinite)
                {
                    Ranges[I].bLoad = true;
                    Ranges[I].DistanceSq = 0.0;
                    OutUnloadRange[I] = 1;
                    continue;
                }
                const V3DHISMChunkPolicy::FSceneRange Range(Record.Bounds.Center, Record.Bounds.Size,
                    View.OwnerTransform, View.ScreenDistance, View.UnloadMultiplier, View.MaxRenderDistanceCm);
                const FVector Center = View.OwnerTransform.TransformPosition(Record.Bounds.Center);
                bool bLoad = Record.bHasGravityField;
                bool bRetain = false;
                double DistanceSq = TNumericLimits<double>::Max();
                for (const FVector& Observer : View.Observers)
                {
                    DistanceSq = FMath::Min(DistanceSq, static_cast<double>(FVector::DistSquared(Observer, Center)));
                    const double BoundsDistanceSq = Range.Bounds.ComputeSquaredDistanceToPoint(Observer);
                    bLoad |= BoundsDistanceSq <= Range.LoadDistanceSq;
                    bRetain |= BoundsDistanceSq <= Range.RetainDistanceSq;
                }
                Ranges[I].bLoad = bLoad;
                Ranges[I].DistanceSq = DistanceSq;
                OutUnloadRange[I] = bRetain ? 1 : 0;
            }
        }, Records.Num() < 512 ? EParallelForFlags::ForceSingleThread : EParallelForFlags::None);
        OutOrder.Reset();
        OutOrder.Reserve(Records.Num());
        for (int32 I = 0; I < Records.Num(); ++I) if (Ranges[I].bLoad) OutOrder.Add(I);
        OutOrder.Sort([&Ranges](const int32 A, const int32 B)
        {
            return Ranges[A].DistanceSq == Ranges[B].DistanceSq ? A < B
                : Ranges[A].DistanceSq < Ranges[B].DistanceSq;
        });
    }

    FString StableCharacterId(const FWorldCharacterStreamRecord& Record)
    {
        return Record.UUID.ToString(EGuidFormats::DigitsWithHyphensLower);
    }
}

UWorldSceneStreamingSubsystem* UWorldSceneStreamingSubsystem::Get(UObject* WorldContextObject)
{
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::Get")) || !IsValid(WorldContextObject))
    {
        return nullptr;
    }

    UWorld* World = WorldContextObject->GetWorld();
    UGameInstance* GameInstance = World ? World->GetGameInstance() : nullptr;
    return IsValid(GameInstance) ? GameInstance->GetSubsystem<UWorldSceneStreamingSubsystem>() : nullptr;
}

void UWorldSceneStreamingSubsystem::Deinitialize()
{
    if (EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::Deinitialize")))
    {
        StopWorldStreaming();
    }
    Super::Deinitialize();
}

void UWorldSceneStreamingSubsystem::SetRenderOnlyStreaming(const bool bInRenderOnlyStreaming)
{
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::SetRenderOnlyStreaming")))
    {
        return;
    }

    bRenderOnlyStreaming = bInRenderOnlyStreaming;
    for (const TPair<FString, TObjectPtr<AStaticActor>>& Pair : ActiveSceneActors)
    {
        if (IsValid(Pair.Value))
        {
            Pair.Value->SetRenderOnlyStreaming(bRenderOnlyStreaming);
        }
    }
}

bool UWorldSceneStreamingSubsystem::IsRenderOnlyStreaming() const
{
    return EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::IsRenderOnlyStreaming"))
        && bRenderOnlyStreaming;
}

void UWorldSceneStreamingSubsystem::RefreshStreamingQuality()
{
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::RefreshStreamingQuality")) || !bActive || !IsValid(OwnerActor)) return;
    if (UWorld* World = OwnerActor->GetWorld()) World->GetTimerManager().ClearTimer(TimerHandle_UpdateStreaming);
    UpdateStreaming();
    for (const TPair<FString, TObjectPtr<AStaticActor>>& Pair : ActiveSceneActors)
    {
        if (IsValid(Pair.Value)) Pair.Value->RequestStreamingRefresh();
    }
    ScheduleStreamingUpdates();
}

bool UWorldSceneStreamingSubsystem::IsActiveForWorld(const UWorld* World) const
{
    return EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::IsActiveForWorld"))
        && bActive
        && World
        && IsValid(OwnerActor)
        && OwnerActor->GetWorld() == World;
}

bool UWorldSceneStreamingSubsystem::HasStartupFailed() const
{
    return EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::HasStartupFailed"))
        && bStartupFailed;
}

void UWorldSceneStreamingSubsystem::StartWorldStreaming(
    AActor* InOwnerActor,
    const FString& InWorldRoot,
    const FString& InInitialPlayerName,
    const bool bInRenderOnlyStreaming)
{
    if (!IsInGameThread())
    {
        TWeakObjectPtr<UWorldSceneStreamingSubsystem> WeakThis(this);
        TWeakObjectPtr<AActor> WeakOwner(InOwnerActor);
        FSafeFileIO::DispatchTrackedGameThread(
            [WeakThis, WeakOwner, InWorldRoot, InInitialPlayerName,
                bInRenderOnlyStreaming]()
            {
                if (UWorldSceneStreamingSubsystem* StrongThis = WeakThis.Get())
                {
                    StrongThis->StartWorldStreaming(
                        WeakOwner.Get(), InWorldRoot,
                        InInitialPlayerName, bInRenderOnlyStreaming);
                }
            });
        return;
    }

    if (bStoppingStreaming) return;
    StopWorldStreaming();
    const uint64 Session = StreamingGeneration;
    WorldRoot = FSafeFileIO::NormalizeFilePath(InWorldRoot);
    InitialPlayerName = InInitialPlayerName.TrimStartAndEnd();
    bAllowPlayerSwitching = true;
    DefaultPlayerCharacter.Reset();
    if (UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(InOwnerActor))
    {
        if (const UWorldData* WorldData = Manager->GetWorldData())
        {
            bAllowPlayerSwitching = WorldData->bAllowPlayerSwitching;
            DefaultPlayerCharacter = WorldData->DefaultPlayerCharacter.TrimStartAndEnd();
        }
    }
    bRenderOnlyStreaming = bInRenderOnlyStreaming;

    if (!IsValid(InOwnerActor) || WorldRoot.IsEmpty())
    {
        bStartupFailed = true;
        WriteLogAsync(TEXT("Streaming startup rejected: owner or world root is invalid"));
        return;
    }

    UGameInstance* GameInstance = InOwnerActor->GetGameInstance();
    UModelDatabaseSubsystem* Database = IsValid(GameInstance)
        ? GameInstance->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    if (!IsValid(Database) || !Database->IsReady() || !Database->IsBuiltWorld()
        || Database->GetWorldRoot() != WorldRoot)
    {
        // Runtime streaming has exactly one legal input. Falling back to the project authoring tree here would
        // violate the archive/source separation and could silently ship an unbounded file loader.
        bStartupFailed = true;
        WriteLogAsync(TEXT("Streaming startup rejected: a verified .v3d archive is not open"));
        return;
    }

    OwnerActor = InOwnerActor;
    bActive = true;

    TArray<FModelDefinition> Definitions;
    Database->GetDefinitions(Definitions);
    SceneRecords.Reserve(Definitions.Num());
    CharacterRecords.Reserve(Definitions.Num());

    for (const FModelDefinition& Definition : Definitions)
    {
        FModelDefinition ResolvedDefinition;
        FString RuntimeReference;
        if (!Database->Resolve(Definition.UUID, ResolvedDefinition, RuntimeReference))
        {
            continue;
        }

        if (ResolvedDefinition.ModelType == EModelDefinitionType::Static)
        {
            FGWorldModelSummary Summary;
            if (!Database->GetSummary(Definition.UUID, Summary))
            {
                WriteLogAsync(FString::Printf(
                    TEXT("Scene omitted because its archive summary is missing. UUID=%s"),
                    *Definition.UUID.ToString()));
                continue;
            }

            FWorldSceneStreamRecord Record;
            Record.UUID = Definition.UUID;
            Record.RuntimeReference = MoveTemp(RuntimeReference);
            Record.Bounds.Center = Summary.Center;
            Record.Bounds.Size = Summary.Size;
            Record.bHasGravityField = ResolvedDefinition.GravityField.bEnabled;
            SceneRecords.Add(MoveTemp(Record));
        }
        else if (ResolvedDefinition.IsHumanoid())
        {
            FWorldCharacterStreamRecord Record;
            Record.UUID = Definition.UUID;
            Record.RuntimeReference = MoveTemp(RuntimeReference);
            Record.Name = ResolvedDefinition.Name;
            Record.DisplayName = ResolvedDefinition.DisplayName;
            Record.bIsPlayer = ResolvedDefinition.bIsPlayer;
            CharacterRecords.Add(MoveTemp(Record));
        }
    }

    SceneRecords.Sort([](const FWorldSceneStreamRecord& A,
                         const FWorldSceneStreamRecord& B)
    {
        return A.RuntimeReference < B.RuntimeReference;
    });
    CharacterRecords.Sort([](const FWorldCharacterStreamRecord& A,
                             const FWorldCharacterStreamRecord& B)
    {
        return A.RuntimeReference < B.RuntimeReference;
    });

    SceneRecordIndices.Reserve(SceneRecords.Num());
    for (int32 Index = 0; Index < SceneRecords.Num(); ++Index)
        SceneRecordIndices.Add(SceneRecords[Index].RuntimeReference, Index);

    // The first pass uses only compact directory summaries. EnsureSceneActor causes exact metadata
    // and decoded .dat member reads solely for a scene whose bounds intersects the player's radius.
    UpdateStreaming();
    if (!bActive || StreamingGeneration != Session) return;
    ScheduleStreamingUpdates();
    BeginInitialPlayerStreamingIfNeeded();

    WriteLogAsync(FString::Printf(
        TEXT("Built-world streaming started. Scenes=%d Characters=%d RenderOnly=%s"),
        SceneRecords.Num(), CharacterRecords.Num(),
        bRenderOnlyStreaming ? TEXT("true") : TEXT("false")));
}

void UWorldSceneStreamingSubsystem::StopWorldStreaming()
{
    if (!IsInGameThread())
    {
        TWeakObjectPtr<UWorldSceneStreamingSubsystem> WeakThis(this);
        FSafeFileIO::DispatchTrackedGameThread([WeakThis]()
        {
            if (UWorldSceneStreamingSubsystem* StrongThis = WeakThis.Get())
            {
                StrongThis->StopWorldStreaming();
            }
        });
        return;
    }

    if (bStoppingStreaming) return;
    TGuardValue<bool> StopGuard(bStoppingStreaming, true);
    ++StreamingGeneration;
    ClearTimers();
    bActive = false;

    // Remove owned entries before Destroy/EndPlay can re-enter this subsystem.
    auto ScenesToDestroy = MoveTemp(ActiveSceneActors);
    ActiveSceneActors.Empty();
    for (TPair<FString, TObjectPtr<AStaticActor>>& Pair : ScenesToDestroy)
    {
        if (IsValid(Pair.Value))
        {
            Pair.Value->ReleaseRuntimeResourcesForWorldExit();
            Pair.Value->Destroy();
        }
    }
    ActiveSceneActors.Empty();

    // A character loader may still own native parser work. Its cancellation path swaps back to the
    // safe default mesh before the pawn is destroyed, preventing animation/physics use-after-free.
    DeactivatePlayerCharacter();
    if (ACharacterController* Character = ActivePlayerCharacter.Get())
    {
        Character->PrepareForPawnReplacement();
        Character->Destroy();
    }

    OwnerActor = nullptr;
    ActivePlayerCharacter.Reset();
    SceneRecords.Empty();
    SceneEvaluation.Reset();
    SceneLoadOrder.Empty();
    SceneRecordIndices.Empty();
    SceneLoadCursor = 0;
    SceneUnloadRange.Empty();
    CharacterRecords.Empty();
    FailedCharacterReferences.Empty();
    WorldRoot.Reset();
    InitialPlayerName.Reset();
    CurrentCharacterReference.Reset();
    PendingCharacterReference.Reset();
    CurrentCharacterIndex = INDEX_NONE;
    PendingCharacterIndex = INDEX_NONE;
    bStartupFailed = false;
    bInitialScenePassComplete = false;
    bInitialPlayerLoadStarted = false;
    bAllowInitialPlayerLoad = bRenderOnlyStreaming;
    bInitialPlayerLoadComplete = false;
    bWaitingForPlayerLoad = false;
    bPendingPlayerIsInitialLoad = false;
    bPlayerActivated = false;
    bRenderOnlyStreaming = false;
    bInitialBurstUpdateQueued = false;
    bHasPriorityStreamingFocus = false;
    PriorityStreamingFocus = FVector::ZeroVector;
    PlayerActorWaitStartedAt = 0.0;
    PlayerLoadStartedAt = 0.0;
    PlayerLoadLastProgressAt = 0.0;
    LastPlayerLoadProgress = -1.0f;
    LastReportedLoadingStatus = 0.0f;
    LastLoadingProgressFrame = ~uint64(0);
}

bool UWorldSceneStreamingSubsystem::AreInitialModelsReady() const
{
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::AreInitialModelsReady")))
    {
        return false;
    }
    if (bStartupFailed)
    {
        return false;
    }
    if (!bActive)
    {
        return true;
    }
    if (!bInitialScenePassComplete)
    {
        return false;
    }

    for (const TPair<FString, TObjectPtr<AStaticActor>>& Pair : ActiveSceneActors)
    {
        if (IsValid(Pair.Value) && !Pair.Value->GetIsLoaded())
        {
            return false;
        }
    }
    return true;
}

bool UWorldSceneStreamingSubsystem::IsPlayerLoaded() const
{
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::IsPlayerLoaded")))
    {
        return false;
    }
    if (bStartupFailed)
    {
        return false;
    }
    if (!bActive)
    {
        return true;
    }
    if (!bInitialPlayerLoadComplete || bWaitingForPlayerLoad)
    {
        return false;
    }
    if (const UWorld* World = GetWorld(); World && World->GetNetMode() == NM_DedicatedServer) return true;

    const ACharacterController* Character = GetPlayerCharacter();
    return !IsValid(Character) || Character->bIsLoaded;
}

bool UWorldSceneStreamingSubsystem::IsInitialWorldReady()
{
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::IsInitialWorldReady")))
    {
        return false;
    }

    BeginInitialPlayerStreamingIfNeeded();
    const bool bReady = AreInitialModelsReady() && IsPlayerLoaded();
    if (bReady)
    {
        ActivatePlayerIfWorldReady();
    }
    return bReady;
}

FString UWorldSceneStreamingSubsystem::DescribeStartupWait() const
{
    check(IsInGameThread());
    int32 PendingScenes = 0;
    FString FirstPending;
    for (const auto& Pair : ActiveSceneActors)
    {
        if (IsValid(Pair.Value) && !Pair.Value->GetIsLoaded())
        {
            ++PendingScenes;
            if (FirstPending.IsEmpty())
                FirstPending = FString::Printf(TEXT("%s (%.1f%%; %s)"), *Pair.Key,
                    Pair.Value->GetLoadingStatus() * 100.0f, *Pair.Value->DescribeStreamingState());
        }
    }
    return FString::Printf(TEXT("Scenes pass=%d pending=%d/%d first=%s playerComplete=%d playerWaiting=%d failed=%d"),
        bInitialScenePassComplete, PendingScenes, ActiveSceneActors.Num(),
        FirstPending.IsEmpty() ? TEXT("<none>") : *FirstPending,
        bInitialPlayerLoadComplete, bWaitingForPlayerLoad, bStartupFailed);
}

float UWorldSceneStreamingSubsystem::GetLoadingStatus() const
{
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::GetLoadingStatus")))
    {
        return 0.0f;
    }
    if (bStartupFailed)
    {
        return 0.0f;
    }
    if (!bActive)
    {
        return 1.0f;
    }

    // Completed work closes the loading screen immediately, independent of UI smoothing.
    const bool bReady = AreInitialModelsReady() && IsPlayerLoaded();
    if (bReady)
    {
        LastReportedLoadingStatus = 1.0f;
        LastLoadingProgressFrame = GFrameCounter;
        return 1.0f;
    }

    const float DefaultProgress = bInitialScenePassComplete ? 1.0f : 0.0f;
    double ProgressSum = static_cast<double>(SceneRecords.Num()) * DefaultProgress;
    double ProgressCount = SceneRecords.Num();
    // Out-of-range summaries all have the same contribution. Visit only resident scenes.
    for (const auto& Pair : ActiveSceneActors)
        if (IsValid(Pair.Value))
            ProgressSum += FMath::Clamp(Pair.Value->GetLoadingStatus(), 0.0f, 1.0f) - DefaultProgress;

    float PlayerProgress = 0.0f;
    if (bInitialPlayerLoadComplete && !bWaitingForPlayerLoad)
    {
        PlayerProgress = 1.0f;
    }
    else if (bInitialPlayerLoadStarted)
    {
        PlayerProgress = 0.10f;
        if (bWaitingForPlayerLoad)
        {
            if (const ACharacterController* Character = GetPlayerCharacter())
            {
                PlayerProgress = 0.10f
                    + FMath::Clamp(Character->GetLoadProgress(), 0.0f, 1.0f) * 0.90f;
            }
        }
    }
    ProgressSum += PlayerProgress;
    ProgressCount += 1.0;

    const float RawProgress = ProgressCount > 0.0
        ? static_cast<float>(ProgressSum / ProgressCount) : 0.0f;
    const float Target = FMath::Min(RawProgress, 0.99f);

    if (LastLoadingProgressFrame != GFrameCounter)
    {
        constexpr float MaxVisibleAdvancePerFrame = 0.08f;
        LastReportedLoadingStatus = FMath::Max(
            LastReportedLoadingStatus,
            FMath::Min(Target, LastReportedLoadingStatus + MaxVisibleAdvancePerFrame));
        LastLoadingProgressFrame = GFrameCounter;
    }
    return FMath::Clamp(LastReportedLoadingStatus, 0.0f, 1.0f);
}

void UWorldSceneStreamingSubsystem::SetPriorityStreamingFocus(const FVector& WorldLocation)
{
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::SetPriorityStreamingFocus"))
        || !bActive
        || !FV3DRuntimeSafety::IsFiniteVector(WorldLocation))
    {
        return;
    }
    if (bHasPriorityStreamingFocus && PriorityStreamingFocus.Equals(WorldLocation, 1.0))
    {
        return;
    }

    bHasPriorityStreamingFocus = true;
    PriorityStreamingFocus = WorldLocation;
    UpdateStreaming();

    // An already-active coarse scene may cover both the live player and destination while only its
    // old fine buckets are resident. Force its next internal evaluation now so IsLocationReady()
    // cannot observe a stale bIsLoaded=true from the previous observer set.
    for (TPair<FString, TObjectPtr<AStaticActor>>& Pair : ActiveSceneActors)
    {
        if (IsValid(Pair.Value)) Pair.Value->RequestStreamingRefresh();
    }
    if (!bInitialScenePassComplete) QueueInitialStreamingBurst();
}

void UWorldSceneStreamingSubsystem::ClearPriorityStreamingFocus()
{
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::ClearPriorityStreamingFocus"))
        || !bHasPriorityStreamingFocus)
    {
        return;
    }
    bHasPriorityStreamingFocus = false;
    PriorityStreamingFocus = FVector::ZeroVector;
    if (bActive)
    {
        UpdateStreaming();
        for (TPair<FString, TObjectPtr<AStaticActor>>& Pair : ActiveSceneActors)
        {
            if (IsValid(Pair.Value)) Pair.Value->RequestStreamingRefresh();
        }
    }
}

FVector UWorldSceneStreamingSubsystem::GetStreamingLocation() const
{
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::GetStreamingLocation")))
    {
        return FVector::ZeroVector;
    }
    if (bHasPriorityStreamingFocus) return PriorityStreamingFocus;
    return GetPlayerLocation();
}

void UWorldSceneStreamingSubsystem::GetStreamingObserverLocations(TArray<FVector>& OutLocations) const
{
    check(IsInGameThread());
    OutLocations.Reset();
    OutLocations.Reserve(3);

    // Destination preloading must be additive. Put the destination first so bounded spawn/build
    // budgets favor it, but retain the live player observer until the teleport actually commits.
    if (bHasPriorityStreamingFocus && FV3DRuntimeSafety::IsFiniteVector(PriorityStreamingFocus))
    {
        OutLocations.Add(PriorityStreamingFocus);
    }

    const FVector LivePlayerLocation = GetPlayerLocation();
    if (FV3DRuntimeSafety::IsFiniteVector(LivePlayerLocation)
        && (!bHasPriorityStreamingFocus || !LivePlayerLocation.Equals(PriorityStreamingFocus, 1.0)))
    {
        OutLocations.Add(LivePlayerLocation);
    }

    // Include the rendered camera as well as the collision/pawn and preload destination.
    if (APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr)
    {
        FVector CameraLocation;
        FRotator CameraRotation;
        PC->GetPlayerViewPoint(CameraLocation, CameraRotation);
        if (FV3DRuntimeSafety::IsFiniteVector(CameraLocation)) OutLocations.AddUnique(CameraLocation);
    }

    if (OutLocations.IsEmpty())
    {
        OutLocations.Add(FVector::ZeroVector);
    }
}

bool UWorldSceneStreamingSubsystem::GetVerticalBoundsAtXY(
    const FVector& WorldLocation,
    double& OutMinZ,
    double& OutMaxZ) const
{
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::GetVerticalBoundsAtXY"))
        || !bActive || !IsValid(OwnerActor) || !FV3DRuntimeSafety::IsFiniteVector(WorldLocation))
    {
        return false;
    }
    const FTransform OwnerTransform = OwnerActor->GetActorTransform();
    bool bFound = false;
    double MinZ = TNumericLimits<double>::Max();
    double MaxZ = -TNumericLimits<double>::Max();
    constexpr double HorizontalToleranceCm = 100.0;
    for (const FWorldSceneStreamRecord& Record : SceneRecords)
    {
        if (!FV3DRuntimeSafety::IsFiniteVector(Record.Bounds.Center) || !FV3DRuntimeSafety::IsFiniteVector(Record.Bounds.Size)
            || Record.Bounds.Size.X < 0.0 || Record.Bounds.Size.Y < 0.0 || Record.Bounds.Size.Z < 0.0
            || Record.Bounds.Size.IsNearlyZero(0.001f))
        {
            continue;
        }
        const FVector HalfSize = Record.Bounds.Size.GetAbs() * 0.5;
        const FBox LocalBounds(Record.Bounds.Center - HalfSize, Record.Bounds.Center + HalfSize);
        const FBox WorldBounds = LocalBounds.TransformBy(OwnerTransform);
        if (!WorldBounds.IsValid || !FV3DRuntimeSafety::IsFiniteVector(WorldBounds.Min) || !FV3DRuntimeSafety::IsFiniteVector(WorldBounds.Max)
            || WorldLocation.X < static_cast<double>(WorldBounds.Min.X) - HorizontalToleranceCm
            || WorldLocation.X > static_cast<double>(WorldBounds.Max.X) + HorizontalToleranceCm
            || WorldLocation.Y < static_cast<double>(WorldBounds.Min.Y) - HorizontalToleranceCm
            || WorldLocation.Y > static_cast<double>(WorldBounds.Max.Y) + HorizontalToleranceCm)
        {
            continue;
        }
        MinZ = FMath::Min(MinZ, static_cast<double>(WorldBounds.Min.Z));
        MaxZ = FMath::Max(MaxZ, static_cast<double>(WorldBounds.Max.Z));
        bFound = true;
    }
    if (!bFound || !FMath::IsFinite(MinZ) || !FMath::IsFinite(MaxZ) || MaxZ < MinZ) return false;
    OutMinZ = MinZ;
    OutMaxZ = MaxZ;
    return true;
}

bool UWorldSceneStreamingSubsystem::IsLocationReady(const FVector& WorldLocation) const
{
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::IsLocationReady"))) return false;
    if (bStartupFailed) return false;
    if (!bActive) return true;
    if (!IsValid(OwnerActor) || !FV3DRuntimeSafety::IsFiniteVector(WorldLocation)) return false;

    const double ScreenDistance = V3DStreamingPolicy::GetScreenSizeDistance(this);
    const double MaxDistanceCm = V3DStreamingPolicy::GetMaxRenderDistanceCm(this);
    const FTransform OwnerTransform = OwnerActor->GetActorTransform();

    for (const FWorldSceneStreamRecord& Record : SceneRecords)
    {
        bool bInside = true;
        if (FV3DRuntimeSafety::IsFiniteVector(Record.Bounds.Center)
            && FV3DRuntimeSafety::IsFiniteVector(Record.Bounds.Size))
        {
            bInside = V3DHISMChunkPolicy::SceneInRange(Record.Bounds.Center, Record.Bounds.Size,
                OwnerTransform, WorldLocation, ScreenDistance, 1.0, MaxDistanceCm);
        }
        if (!bInside) continue;

        const TObjectPtr<AStaticActor>* Existing = ActiveSceneActors.Find(Record.RuntimeReference);
        if (!Existing || !IsValid(Existing->Get())
            || !Existing->Get()->IsLocationStreamingReady(WorldLocation))
        {
            return false;
        }
    }
    return true;
}

void UWorldSceneStreamingSubsystem::UpdateStreaming()
{
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::UpdateStreaming"))
        || !bActive || !IsValid(OwnerActor) || bUpdatingStreaming)
    {
        return;
    }
    TGuardValue<bool> UpdateGuard(bUpdatingStreaming, true);
    const uint64 Session = StreamingGeneration;

    int32 SpawnBudget = 2;
    float UnloadMultiplier = 1.10f;
    if (const UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(OwnerActor.Get()))
    {
        if (const UGameSettings* Settings = Manager->GetGameSettings())
        {
            SpawnBudget = Settings->GetStreamingSceneSpawnBudget();
            UnloadMultiplier = Settings->GetStreamingUnloadDistanceMultiplier();
        }
    }
    SpawnBudget = FMath::Max(1, SpawnBudget);

    FV3DStreamingEvaluationInputs View;
    GetStreamingObserverLocations(View.Observers);
    View.OwnerTransform = OwnerActor->GetActorTransform();
    View.ScreenDistance = V3DStreamingPolicy::GetScreenSizeDistance(this);
    View.MaxRenderDistanceCm = V3DStreamingPolicy::GetMaxRenderDistanceCm(this);
    View.UnloadMultiplier = UnloadMultiplier;
    View.bRenderOnly = bRenderOnlyStreaming;
    if (SceneEvaluation.NeedsEvaluation(View))
    {
        BuildSceneSelectionPlan(SceneRecords, View, SceneLoadOrder, SceneUnloadRange);
        SceneLoadCursor = 0;
        SceneEvaluation.Capture(MoveTemp(View));
    }

    TArray<FString> PendingUnloads;
    for (auto It = ActiveSceneActors.CreateIterator(); It; ++It)
    {
        if (!IsValid(It.Value()))
        {
            It.RemoveCurrent();
            SceneLoadCursor = 0; // An externally destroyed scene must be recreated even at rest.
            continue;
        }
        const int32* Index = SceneRecordIndices.Find(It.Key());
        if (!Index) { PendingUnloads.Add(It.Key()); continue; }
        const FWorldSceneStreamRecord& Record = SceneRecords[*Index];
        const UGravityFieldComponent* Field = It.Value()->GravityField.Get();
        const bool bActiveField = IsValid(Field) && Field->GetSettingsRef().bEnabled;
        if (!Record.bHasGravityField && !bActiveField && !SceneUnloadRange[*Index])
            PendingUnloads.Add(It.Key());
    }
    bool bHasRemainingUnloads = false;
    if (!PendingUnloads.IsEmpty())
    {
        const int32 UnloadBudget = FMath::Max(2, SpawnBudget);
        const double UnloadStart = FPlatformTime::Seconds();
        const double UnloadTimeBudget = FMath::Max(0.0005, FV3DStreamingBudget::RemainingSceneSeconds() * 0.5);
        int32 Unloaded = 0;
        for (const FString& RuntimeReference : PendingUnloads)
        {
            if (Unloaded >= UnloadBudget
                || (Unloaded > 0 && (FPlatformTime::Seconds() - UnloadStart) >= UnloadTimeBudget))
            {
                bHasRemainingUnloads = true;
                break;
            }
            DestroySceneActor(RuntimeReference);
            ++Unloaded;
            if (!bActive || StreamingGeneration != Session) return;
        }
        FV3DStreamingBudget::ChargeSceneSeconds(FPlatformTime::Seconds() - UnloadStart);
    }

    // The sorted native view plan is reused until observers/settings change. Startup no longer
    // scans all bounds and searches a top-K set again for every small scene construction batch.
    // Only the selected row is copied across Spawn/BeginPlay, which can invalidate the whole plan.
    bool bAllScenesStarted = true;
    int32 Spawned = 0;
    const double SliceStart = FPlatformTime::Seconds();
    const double SliceBudget = FV3DStreamingBudget::RemainingSceneSeconds();
    for (; SceneLoadCursor < SceneLoadOrder.Num(); ++SceneLoadCursor)
    {
        const FWorldSceneStreamRecord& Candidate = SceneRecords[SceneLoadOrder[SceneLoadCursor]];
        const TObjectPtr<AStaticActor>* Existing = ActiveSceneActors.Find(Candidate.RuntimeReference);
        if (Existing && IsValid(Existing->Get())) continue;
        // Ensure at least one request progresses even when other scenes used this frame's slice.
        if (Spawned >= SpawnBudget || (Spawned > 0 && FPlatformTime::Seconds() - SliceStart >= SliceBudget))
        {
            bAllScenesStarted = false;
            break;
        }
        const FWorldSceneStreamRecord Record = Candidate;
        const bool bSpawned = EnsureSceneActor(Record) != nullptr;
        ++Spawned;
        if (!bActive || StreamingGeneration != Session) return;
        if (!bSpawned) { bAllScenesStarted = false; break; }
    }
    FV3DStreamingBudget::ChargeSceneSeconds(FPlatformTime::Seconds() - SliceStart);
    bInitialScenePassComplete = bAllScenesStarted;
    if (!bInitialScenePassComplete || bHasRemainingUnloads) QueueInitialStreamingBurst();
    BeginInitialPlayerStreamingIfNeeded();
}

void UWorldSceneStreamingSubsystem::QueueInitialStreamingBurst()
{
    if (bInitialBurstUpdateQueued || !bActive || !IsValid(OwnerActor))
    {
        return;
    }

    if (UWorld* World = OwnerActor->GetWorld())
    {
        // During startup, advance one bounded scene batch every frame instead of waiting for the
        // normal 250 ms runtime polling interval. The configured SpawnBudget still caps per-frame
        // actor/UObject construction and therefore preserves hitch control.
        bInitialBurstUpdateQueued = true;
        World->GetTimerManager().SetTimerForNextTick(
            this, &UWorldSceneStreamingSubsystem::RunInitialStreamingBurst);
    }
}

void UWorldSceneStreamingSubsystem::RunInitialStreamingBurst()
{
    bInitialBurstUpdateQueued = false;
    UpdateStreaming();
}

void UWorldSceneStreamingSubsystem::ScheduleStreamingUpdates()
{
    if (!bActive || !IsValid(OwnerActor)) return;
    float UpdateIntervalSeconds = 0.08f;
    if (const UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(OwnerActor.Get()))
    {
        if (const UGameSettings* Settings = Manager->GetGameSettings()) UpdateIntervalSeconds = Settings->GetStreamingUpdateIntervalSeconds();
    }
    UpdateIntervalSeconds = FMath::Clamp(UpdateIntervalSeconds, 0.04f, 0.25f);
    if (UWorld* World = OwnerActor->GetWorld())
    {
        World->GetTimerManager().ClearTimer(TimerHandle_UpdateStreaming);
        World->GetTimerManager().SetTimer(TimerHandle_UpdateStreaming,
            FTimerDelegate::CreateUObject(this, &UWorldSceneStreamingSubsystem::UpdateStreaming), UpdateIntervalSeconds, true);
    }
}

FVector UWorldSceneStreamingSubsystem::GetPlayerLocation() const
{
    if (UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(OwnerActor.Get()))
    {
        return Manager->GetPlayerLocation();
    }
    return FVector::ZeroVector;
}

AStaticActor* UWorldSceneStreamingSubsystem::EnsureSceneActor(
    const FWorldSceneStreamRecord& Record)
{
    if (TObjectPtr<AStaticActor>* Existing = ActiveSceneActors.Find(Record.RuntimeReference))
    {
        if (IsValid(Existing->Get()))
        {
            return Existing->Get();
        }
        ActiveSceneActors.Remove(Record.RuntimeReference);
    }

    if (!bActive || !IsValid(OwnerActor))
    {
        return nullptr;
    }
    const uint64 Session = StreamingGeneration;
    const FString RuntimeReference = Record.RuntimeReference;
    const FTransform SceneTransform = OwnerActor->GetActorTransform();
    UWorld* World = OwnerActor->GetWorld();
    if (!World)
    {
        return nullptr;
    }

    UClass* SceneClass = AStaticActor::StaticClass();
    if (const auto* Manager = UGameManagerSubSystem::GetSubSystem(this))
    {
        UClass* Configured = Manager->StaticActorClass.Get();
        if (FV3DRuntimeSafety::IsInstantiableClass(Configured, AStaticActor::StaticClass()))
            SceneClass = Configured;
    }
    FActorSpawnParameters Parameters;
    Parameters.Owner = OwnerActor;
    // Scene container placement must never fail because it overlaps existing world geometry.
    Parameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
    AStaticActor* Actor = FActorHelper::SpawnActorDeferred<AStaticActor>(
        World,
        SceneClass,
        SceneTransform,
        Parameters);
    if (!bActive || StreamingGeneration != Session)
    {
        if (IsValid(Actor)) Actor->Destroy();
        return nullptr;
    }
    if (!IsValid(Actor) && SceneClass != AStaticActor::StaticClass())
    {
        UE_LOG(LogTemp, Warning,
            TEXT("Configured WorldStream Static class failed deferred spawn; retrying native AStaticActor. Class=%s"),
            *GetNameSafe(SceneClass));
        Actor = FActorHelper::SpawnActorDeferred<AStaticActor>(
            World, AStaticActor::StaticClass(), SceneTransform, Parameters);
    }
    if (!IsValid(Actor) || !bActive || StreamingGeneration != Session)
    {
        if (IsValid(Actor)) Actor->Destroy();
        return nullptr;
    }

    Actor->SetRenderOnlyStreaming(bRenderOnlyStreaming);
    Actor->Init(RuntimeReference);
    Actor->FinishSpawning(SceneTransform);
    if (!bActive || StreamingGeneration != Session || !IsValid(Actor))
    {
        if (IsValid(Actor))
        {
            Actor->ReleaseRuntimeResourcesForWorldExit();
            Actor->Destroy();
        }
        return nullptr;
    }
    ActiveSceneActors.Add(RuntimeReference, Actor);
    return Actor;
}

void UWorldSceneStreamingSubsystem::DestroySceneActor(const FString& RuntimeReference)
{
    TObjectPtr<AStaticActor> Existing;
    if (!ActiveSceneActors.RemoveAndCopyValue(RuntimeReference, Existing)) return;
    if (IsValid(Existing))
    {
        Existing->ReleaseRuntimeResourcesForWorldExit();
        Existing->Destroy();
    }
    FV3DStreamingBudget::NotifyUnloaded();
}

void UWorldSceneStreamingSubsystem::SetAllowInitialPlayerLoad(const bool bAllow)
{
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::SetAllowInitialPlayerLoad")))
    {
        return;
    }
    bAllowInitialPlayerLoad = bAllow;
    if (bAllowInitialPlayerLoad && bActive)
    {
        BeginInitialPlayerStreamingIfNeeded();
    }
}

void UWorldSceneStreamingSubsystem::BeginInitialPlayerStreamingIfNeeded()
{
    if (!bActive || bInitialPlayerLoadStarted)
    {
        return;
    }
    // On Host/Singleplayer, defer player loading until Static meshes and Dynamic actors are ready.
    if (!bRenderOnlyStreaming && !bAllowInitialPlayerLoad)
    {
        return;
    }

    // Character loading is independent from static scene range reads/finalization. Starting it as
    // soon as the immutable directory has been enumerated hides most character decode/build time
    // behind the initial world stream. Final player activation still waits for AreInitialModelsReady,
    // so this changes latency only, not startup correctness or collision/streaming readiness.
    bInitialPlayerLoadStarted = true;
    if (const UWorld* World = GetWorld(); World && World->GetNetMode() == NM_DedicatedServer)
    {
        bWaitingForPlayerLoad = false;
        bInitialPlayerLoadComplete = true;
        return;
    }
    if (!ResolveInitialCharacterIndex())
    {
        CompletePlayerStreamingWithExistingCharacter(
            TEXT("No selected built character is available"));
        return;
    }

    PlayerActorWaitStartedAt = FPlatformTime::Seconds();
    ScheduleWaitForPlayerActor();
}

int32 UWorldSceneStreamingSubsystem::FindPlayableCharacterBySelector(const FString& Selector) const
{
    const FString Clean = Selector.TrimStartAndEnd();
    if (Clean.IsEmpty())
    {
        return INDEX_NONE;
    }
    FGuid SelectorGuid;
    const bool bHasSelectorGuid =
        FGuid::Parse(Clean, SelectorGuid)
        || FGWorldArchive::ParseModelReference(Clean, SelectorGuid);
    for (int32 Index = 0; Index < CharacterRecords.Num(); ++Index)
    {
        const FWorldCharacterStreamRecord& Record = CharacterRecords[Index];
        if (!Record.bIsPlayer || Record.RuntimeReference.IsEmpty()
            || FailedCharacterReferences.Contains(Record.RuntimeReference))
        {
            continue;
        }
        if ((bHasSelectorGuid && Record.UUID == SelectorGuid)
            || Record.RuntimeReference.Equals(Clean, ESearchCase::IgnoreCase)
            || StableCharacterId(Record).Equals(Clean, ESearchCase::IgnoreCase)
            || Record.Name.Equals(Clean, ESearchCase::IgnoreCase)
            || Record.DisplayName.Equals(Clean, ESearchCase::IgnoreCase))
        {
            return Index;
        }
    }
    return INDEX_NONE;
}

bool UWorldSceneStreamingSubsystem::ResolveInitialCharacterIndex()
{
    PendingCharacterIndex = INDEX_NONE;
    if (CharacterRecords.IsEmpty())
    {
        return false;
    }

    // 1. Honor saved/explicit player selection when player switching is allowed
    //    and the saved selector resolves to a playable character.
    if (bAllowPlayerSwitching
        && !InitialPlayerName.IsEmpty()
        && !InitialPlayerName.Equals(TEXT("Player"), ESearchCase::IgnoreCase))
    {
        PendingCharacterIndex = FindPlayableCharacterBySelector(InitialPlayerName);
        if (PendingCharacterIndex != INDEX_NONE)
        {
            return true;
        }
    }

    // 2. Honor Project Settings DefaultPlayerCharacter when configured and playable.
    if (!DefaultPlayerCharacter.IsEmpty())
    {
        PendingCharacterIndex = FindPlayableCharacterBySelector(DefaultPlayerCharacter);
        if (PendingCharacterIndex != INDEX_NONE)
        {
            return true;
        }
        WriteLogAsync(FString::Printf(
            TEXT("Configured DefaultPlayerCharacter was not found or is not marked IsPlayer; falling back to default character. Selector=%s"),
            *DefaultPlayerCharacter));
        return false;
    }

    // 3. No DefaultPlayerCharacter configured: fall back to the built-in default character.
    WriteLogAsync(TEXT("No DefaultPlayerCharacter configured; falling back to the default character."));
    return false;
}

int32 UWorldSceneStreamingSubsystem::FindNextLoadableCharacterIndex(const int32 StartIndex) const
{
    const int32 Count = CharacterRecords.Num();
    if (Count <= 0)
    {
        return INDEX_NONE;
    }

    const int32 SafeStart = ((StartIndex % Count) + Count) % Count;
    for (int32 Offset = 0; Offset < Count; ++Offset)
    {
        const int32 Index = (SafeStart + Offset) % Count;
        const FWorldCharacterStreamRecord& Record = CharacterRecords[Index];
        if (Record.bIsPlayer
            && !Record.RuntimeReference.IsEmpty()
            && !FailedCharacterReferences.Contains(Record.RuntimeReference))
        {
            return Index;
        }
    }
    return INDEX_NONE;
}

void UWorldSceneStreamingSubsystem::WaitForPlayerActor()
{
    if (!bActive || !IsValid(OwnerActor))
    {
        return;
    }

    ACharacterController* Character = GetPlayerCharacter();
    if (!IsValid(Character))
    {
        if (FPlatformTime::Seconds() - PlayerActorWaitStartedAt
            >= PlayerActorWaitTimeoutSeconds)
        {
            CompletePlayerStreamingWithExistingCharacter(
                TEXT("Timed out waiting for the gameplay pawn"));
            return;
        }
        ScheduleWaitForPlayerActor();
        return;
    }

    ActivePlayerCharacter = Character;
    RequestCharacterAtIndex(PendingCharacterIndex, true);
}

void UWorldSceneStreamingSubsystem::RequestCharacterAtIndex(
    const int32 CharacterIndex,
    const bool bIsInitialLoad)
{
    if (!bActive || bWaitingForPlayerLoad || !CharacterRecords.IsValidIndex(CharacterIndex))
    {
        if (bIsInitialLoad)
        {
            CompletePlayerStreamingWithExistingCharacter(TEXT("Invalid character selection"));
        }
        return;
    }

    ACharacterController* Character = GetPlayerCharacter();
    if (!IsValid(Character))
    {
        if (bIsInitialLoad)
        {
            CompletePlayerStreamingWithExistingCharacter(TEXT("Gameplay pawn is unavailable"));
        }
        return;
    }

    PendingCharacterIndex = CharacterIndex;
    PendingCharacterReference = CharacterRecords[CharacterIndex].RuntimeReference;
    bPendingPlayerIsInitialLoad = bIsInitialLoad;
    bWaitingForPlayerLoad = true;
    PlayerLoadStartedAt = FPlatformTime::Seconds();
    PlayerLoadLastProgressAt = PlayerLoadStartedAt;
    LastPlayerLoadProgress = 0.0f;
    ActivePlayerCharacter = Character;

    if (bIsInitialLoad)
    {
        bInitialPlayerLoadComplete = false;
        bPlayerActivated = false;
        Character->Activate(false);
    }

    Character->bIsLoaded = false;
    Character->Load(PendingCharacterReference);
    ScheduleWaitForPlayerLoad();
}

void UWorldSceneStreamingSubsystem::WaitForPlayerLoad()
{
    if (!bActive || !IsValid(OwnerActor))
    {
        return;
    }

    ACharacterController* Character = GetPlayerCharacter();
    if (!IsValid(Character))
    {
        HandlePlayerLoadFailure(TEXT("Gameplay pawn was destroyed during character loading"));
        return;
    }
    const double Now = FPlatformTime::Seconds();
    const float CurrentProgress = Character->GetLoadProgress();
    if (CurrentProgress > LastPlayerLoadProgress + KINDA_SMALL_NUMBER)
    {
        LastPlayerLoadProgress = CurrentProgress;
        PlayerLoadLastProgressAt = Now;
    }
    const double ReferenceTime = PlayerLoadLastProgressAt > 0.0 ? PlayerLoadLastProgressAt : PlayerLoadStartedAt;
    if (Now - ReferenceTime >= PlayerLoadTimeoutSeconds)
    {
        HandlePlayerLoadFailure(TEXT("Character payload load timed out"));
        return;
    }
    if (!Character->bIsLoaded)
    {
        ScheduleWaitForPlayerLoad();
        return;
    }
    if (!Character->WasLastMeshLoadSuccessful())
    {
        HandlePlayerLoadFailure(TEXT("Character loader selected its default-mesh fallback"));
        return;
    }

    CurrentCharacterIndex = PendingCharacterIndex;
    CurrentCharacterReference = PendingCharacterReference;
    PendingCharacterIndex = INDEX_NONE;
    PendingCharacterReference.Reset();
    bPendingPlayerIsInitialLoad = false;
    bWaitingForPlayerLoad = false;
    bInitialPlayerLoadComplete = true;
    PlayerLoadStartedAt = 0.0;
    PlayerLoadLastProgressAt = 0.0;
    LastPlayerLoadProgress = -1.0f;
    PersistCurrentPlayerSelection();
    ActivatePlayerIfWorldReady();
}

void UWorldSceneStreamingSubsystem::HandlePlayerLoadFailure(const FString& Reason)
{
    const bool bWasInitialLoad = bPendingPlayerIsInitialLoad;
    if (!PendingCharacterReference.IsEmpty())
    {
        // .v3d is immutable for this session, so a failing member cannot become healthy due to
        // an in-place source-file replacement. Quarantine its UUID without further disk polling.
        FailedCharacterReferences.Add(PendingCharacterReference);
    }

    if (ACharacterController* Character = GetPlayerCharacter())
    {
        Character->CancelCharacterLoad(true);
        Character->bIsLoaded = true;
        ActivePlayerCharacter = Character;
    }

    WriteLogAsync(FString::Printf(
        TEXT("Built character isolated; default mesh retained. Reference=%s Reason=%s"),
        *PendingCharacterReference, *Reason));
    PendingCharacterIndex = INDEX_NONE;
    PendingCharacterReference.Reset();
    bPendingPlayerIsInitialLoad = false;
    bWaitingForPlayerLoad = false;
    PlayerLoadStartedAt = 0.0;
    PlayerLoadLastProgressAt = 0.0;
    LastPlayerLoadProgress = -1.0f;

    if (bWasInitialLoad)
    {
        CompletePlayerStreamingWithExistingCharacter(Reason);
    }
    else
    {
        bInitialPlayerLoadComplete = true;
        ActivatePlayerIfWorldReady();
    }
}

void UWorldSceneStreamingSubsystem::CompletePlayerStreamingWithExistingCharacter(
    const FString& Reason)
{
    ACharacterController* Character = GetPlayerCharacter();
    if (IsValid(Character))
    {
        ActivePlayerCharacter = Character;
        Character->bIsLoaded = true;
        Character->SetActorHiddenInGame(false);
        Character->SetActorEnableCollision(true);

        if (UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(OwnerActor.Get()))
        {
            Manager->SetPlayerActor(Character);
            USceneComponent* Camera = Character->GetFollowCameraComponent();
            Manager->SetCameraComponent(Camera);
            Manager->SetPlayerLocation(Character->GetActorLocation(), Character);
        }
    }

    PendingCharacterIndex = INDEX_NONE;
    PendingCharacterReference.Reset();
    bPendingPlayerIsInitialLoad = false;
    bWaitingForPlayerLoad = false;
    bInitialPlayerLoadComplete = true;
    PlayerActorWaitStartedAt = 0.0;
    PlayerLoadStartedAt = 0.0;
    PlayerLoadLastProgressAt = 0.0;
    LastPlayerLoadProgress = -1.0f;
    WriteLogAsync(FString::Printf(
        TEXT("Player streaming completed with the existing pawn. Reason=%s"), *Reason));
    ActivatePlayerIfWorldReady();
}

bool UWorldSceneStreamingSubsystem::IsPlayerSwitchingAllowed() const
{
    if (!bAllowPlayerSwitching)
    {
        return false;
    }
    const ACharacterController* Character = GetPlayerCharacter();
    return !IsValid(Character) || !Character->IsRagdollActive();
}

bool UWorldSceneStreamingSubsystem::CycleNextPlayerCharacter(const bool bIgnoreSwitchPolicy)
{
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::CycleNextPlayerCharacter"))
        || !bActive || !bInitialPlayerLoadComplete || bWaitingForPlayerLoad)
    {
        return false;
    }
    if (const ACharacterController* ActiveChar = GetPlayerCharacter(); IsValid(ActiveChar) && ActiveChar->IsRagdollActive())
    {
        return false;
    }
    if (!bIgnoreSwitchPolicy && !bAllowPlayerSwitching)
    {
        return false;
    }

    const int32 BaseIndex = CharacterRecords.IsValidIndex(CurrentCharacterIndex)
        ? CurrentCharacterIndex + 1 : 0;
    const int32 NextIndex = FindNextLoadableCharacterIndex(BaseIndex);
    if (NextIndex == INDEX_NONE || NextIndex == CurrentCharacterIndex)
    {
        return false;
    }

    RequestCharacterAtIndex(NextIndex, false);
    return bWaitingForPlayerLoad;
}

bool UWorldSceneStreamingSubsystem::SwitchToPlayerCharacter(const FString& Selector, const bool bIgnoreSwitchPolicy)
{
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::SwitchToPlayerCharacter"))
        || !bActive || !bInitialPlayerLoadComplete || bWaitingForPlayerLoad)
    {
        return false;
    }
    if (const ACharacterController* ActiveChar = GetPlayerCharacter(); IsValid(ActiveChar) && ActiveChar->IsRagdollActive())
    {
        return false;
    }
    if (!bIgnoreSwitchPolicy && !bAllowPlayerSwitching)
    {
        return false;
    }

    const int32 TargetIndex = FindPlayableCharacterBySelector(Selector);
    if (TargetIndex == INDEX_NONE)
    {
        return false;
    }
    if (TargetIndex == CurrentCharacterIndex)
    {
        return true;
    }

    RequestCharacterAtIndex(TargetIndex, false);
    return bWaitingForPlayerLoad;
}

FString UWorldSceneStreamingSubsystem::GetCurrentPlayerCharacterId() const
{
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::GetCurrentPlayerCharacterId"))
        || !CharacterRecords.IsValidIndex(CurrentCharacterIndex))
    {
        return FString();
    }
    return StableCharacterId(CharacterRecords[CurrentCharacterIndex]);
}

TArray<FWorldPlayerCharacterInfo> UWorldSceneStreamingSubsystem::GetPlayableCharacters() const
{
    TArray<FWorldPlayerCharacterInfo> Result;
    if (!EnsureStreamGameThread(TEXT("UWorldSceneStreamingSubsystem::GetPlayableCharacters")))
    {
        return Result;
    }
    Result.Reserve(CharacterRecords.Num());
    for (int32 Index = 0; Index < CharacterRecords.Num(); ++Index)
    {
        const FWorldCharacterStreamRecord& Record = CharacterRecords[Index];
        if (!Record.bIsPlayer || Record.RuntimeReference.IsEmpty()
            || FailedCharacterReferences.Contains(Record.RuntimeReference))
        {
            continue;
        }
        FWorldPlayerCharacterInfo Info;
        Info.Id = StableCharacterId(Record);
        Info.Name = Record.Name;
        Info.DisplayName = Record.DisplayName.IsEmpty() ? Record.Name : Record.DisplayName;
        Info.bIsCurrent = (Index == CurrentCharacterIndex);
        Result.Add(MoveTemp(Info));
    }
    return Result;
}

ACharacterController* UWorldSceneStreamingSubsystem::GetPlayerCharacter() const
{
    if (IsValid(ActivePlayerCharacter.Get()))
    {
        return ActivePlayerCharacter.Get();
    }
    if (UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(OwnerActor.Get()))
    {
        return Manager->GetPlayerActor<ACharacterController>();
    }
    return nullptr;
}

void UWorldSceneStreamingSubsystem::DeactivatePlayerCharacter()
{
    ACharacterController* Character = ActivePlayerCharacter.Get();
    if (!IsValid(Character))
    {
        return;
    }

    Character->Activate(false);
    Character->bIsLoaded = false;
    if (USkeletalMeshComponent* Mesh = Character->GetMesh())
    {
        Mesh->SetAllBodiesSimulatePhysics(false);
        Mesh->SetSimulatePhysics(false);
        Mesh->PutAllRigidBodiesToSleep();
        Mesh->bPauseAnims = false;
        Mesh->SetComponentTickEnabled(true);
    }
}

void UWorldSceneStreamingSubsystem::ActivatePlayerIfWorldReady()
{
    if (bPlayerActivated || !AreInitialModelsReady() || bWaitingForPlayerLoad)
    {
        return;
    }
    ACharacterController* Character = GetPlayerCharacter();
    if (!IsValid(Character) || !Character->bIsLoaded)
    {
        return;
    }

    Character->Activate(true);
    bPlayerActivated = true;
}

void UWorldSceneStreamingSubsystem::PersistCurrentPlayerSelection()
{
    if (!CharacterRecords.IsValidIndex(CurrentCharacterIndex))
    {
        return;
    }
    if (UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(OwnerActor.Get()))
    {
        // Persist a stable UUID, not a source filename. The value lives in WorldName.dat.
        Manager->SetSelectedPlayerForRuntime(StableCharacterId(CharacterRecords[CurrentCharacterIndex]));
    }
}

void UWorldSceneStreamingSubsystem::ScheduleWaitForPlayerActor()
{
    if (bActive && IsValid(OwnerActor))
    {
        if (UWorld* World = OwnerActor->GetWorld())
        {
            World->GetTimerManager().SetTimer(
                TimerHandle_WaitPlayer,
                FTimerDelegate::CreateUObject(this, &UWorldSceneStreamingSubsystem::WaitForPlayerActor),
                StreamPollIntervalSeconds,
                false);
        }
    }
}

void UWorldSceneStreamingSubsystem::ScheduleWaitForPlayerLoad()
{
    if (bActive && IsValid(OwnerActor))
    {
        if (UWorld* World = OwnerActor->GetWorld())
        {
            World->GetTimerManager().SetTimer(
                TimerHandle_WaitPlayer,
                FTimerDelegate::CreateUObject(this, &UWorldSceneStreamingSubsystem::WaitForPlayerLoad),
                StreamPollIntervalSeconds,
                false);
        }
    }
}

void UWorldSceneStreamingSubsystem::ClearTimers()
{
    UWorld* World = IsValid(OwnerActor) ? OwnerActor->GetWorld() : GetWorld();
    if (World)
    {
        World->GetTimerManager().ClearTimer(TimerHandle_UpdateStreaming);
        World->GetTimerManager().ClearTimer(TimerHandle_WaitPlayer);
        World->GetTimerManager().ClearAllTimersForObject(this);
    }
}

void UWorldSceneStreamingSubsystem::WriteLogAsync(const FString& Message) const
{
    FSimulatorFileServices::WriteLogAsync(TEXT("WorldSceneStreamingSubsystem"), Message);
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DParallelScenePlanTest,
    "V3DSimulator.World.Startup.ParallelScenePlan",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FV3DParallelScenePlanTest::RunTest(const FString&)
{
    // More than the production parallel threshold, with destinations in different worker batches.
    TArray<FWorldSceneStreamRecord> Records;
    Records.SetNum(768);
    for (int32 I = 0; I < Records.Num(); ++I)
    {
        Records[I].Bounds.Center = FVector(static_cast<double>(I) * 1000000.0, 0, 0);
        Records[I].Bounds.Size = FVector(200.0);
    }
    Records.Last().bHasGravityField = true;
    FV3DStreamingEvaluationInputs View;
    View.Observers = {Records[128].Bounds.Center, Records[512].Bounds.Center};
    View.ScreenDistance = 30.0;
    View.MaxRenderDistanceCm = 3276800.0;
    TArray<int32> Order;
    TArray<uint8> UnloadRange;
    BuildSceneSelectionPlan(Records, View, Order, UnloadRange);
    TestEqual(TEXT("Both observers and distant gravity source are selected"), Order.Num(), 3);
    if (Order.Num() == 3)
    {
        TestEqual(TEXT("Equal-distance ties preserve directory order"), Order[0], 128);
        TestEqual(TEXT("Additive destination gets its own nearby scene"), Order[1], 512);
        TestEqual(TEXT("Gravity source bypasses visual culling"), Order[2], 767);
    }
    TestEqual(TEXT("Parallel output covers every directory row"), UnloadRange.Num(), Records.Num());
    TestTrue(TEXT("Live scene retained"), UnloadRange[128] != 0);
    TestFalse(TEXT("Distant visual scene can unload"), UnloadRange[300] != 0);
    View.Observers.SetNum(1);
    BuildSceneSelectionPlan(Records, View, Order, UnloadRange);
    TestFalse(TEXT("Removing a preload focus removes obsolete visual work"), Order.Contains(512));
    Records.Empty();
    BuildSceneSelectionPlan(Records, View, Order, UnloadRange);
    TestTrue(TEXT("World reset releases the previous plan"), Order.IsEmpty() && UnloadRange.IsEmpty());
    return true;
}
#endif
