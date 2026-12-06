// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file GameUpdateSubSystem.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "System/GameUpdateSubSystem.h"
#include "System/ActorHelper.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/ActorComponent.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "Subsystems/SubsystemCollection.h"

namespace
{
    /** The dispatcher owns UObject weak pointers and callback containers, so one thread must mutate it. */
    bool EnsureGameUpdateThread(const TCHAR* Context)
    {
        return ensureMsgf(IsInGameThread(), TEXT("%s must run on the game thread"), Context);
    }
}

UGameUpdateSubSystem::UGameUpdateSubSystem()
{
}

UGameUpdateSubSystem* UGameUpdateSubSystem::Get(const UObject* WorldContextObject)
{
    if (!EnsureGameUpdateThread(TEXT("UGameUpdateSubSystem::Get")))
    {
        return nullptr;
    }
    return V3DSubsystemUtils::FindGameInstanceSubsystem<UGameUpdateSubSystem>(WorldContextObject);
}

void UGameUpdateSubSystem::Initialize(FSubsystemCollectionBase& Collection)
{
    check(IsInGameThread());
    Super::Initialize(Collection);
    ++LifecycleGeneration;
    bInitialized = true;
    MarkDispatchOrderDirty();
}

void UGameUpdateSubSystem::Deinitialize()
{
    check(IsInGameThread());
    ++LifecycleGeneration;
    bInitialized = false;
    bIsDispatching = false;
    bSortedHandlesDirty = true;
    PendingRemoveHandleSet.Empty();
    SortedHandles.Empty();
    UpdateEntries.Empty();
    NextHandle = 1;
    NextSerial = 1;
    Super::Deinitialize();
}

UWorld* UGameUpdateSubSystem::GetTickableGameObjectWorld() const
{
    const UGameInstance* GameInstance = GetGameInstance();
    return GameInstance ? GameInstance->GetWorld() : nullptr;
}

int32 UGameUpdateSubSystem::RegisterUpdate(UObject* Owner, TFunction<void(float)>&& UpdateFunction, int32 Priority)
{
    return RegisterDistanceAdaptiveUpdate(Owner, MoveTemp(UpdateFunction), FDistanceTickPolicy{}, Priority);
}

int32 UGameUpdateSubSystem::RegisterDistanceAdaptiveUpdate(
    UObject* Owner,
    TFunction<void(float)>&& UpdateFunction,
    const FDistanceTickPolicy& Policy,
    int32 Priority)
{
    if (!EnsureGameUpdateThread(TEXT("UGameUpdateSubSystem::RegisterUpdate")))
    {
        return INDEX_NONE;
    }

    if (!bInitialized || !IsValid(Owner) || !UpdateFunction)
    {
        return INDEX_NONE;
    }

    // The counter normally never wraps, but persistent game instances can run indefinitely. Skip
    // INDEX_NONE/non-positive values and any still-live handle rather than overwriting a callback.
    int32 Handle = NextHandle;
    for (int32 Attempts = 0; Attempts < MAX_int32; ++Attempts)
    {
        if (NextHandle >= MAX_int32)
        {
            NextHandle = 1;
        }
        else
        {
            ++NextHandle;
        }

        if (Handle > 0 && Handle != INDEX_NONE && !UpdateEntries.Contains(Handle))
        {
            break;
        }
        Handle = NextHandle;
    }

    if (Handle <= 0 || Handle == INDEX_NONE || UpdateEntries.Contains(Handle))
    {
        ensureMsgf(false, TEXT("UGameUpdateSubSystem exhausted all callback handles"));
        return INDEX_NONE;
    }

    FGameUpdateEntry& Entry = UpdateEntries.Add(Handle);
    Entry.Owner = Owner;
    Entry.UpdateFunction = MakeShared<TFunction<void(float)>>(MoveTemp(UpdateFunction));
    Entry.DistancePolicy = Policy;
    Entry.DistancePolicy.NearDistanceCm = FMath::Max(0.0f, Policy.NearDistanceCm);
    Entry.DistancePolicy.FarDistanceCm = FMath::Max(Entry.DistancePolicy.NearDistanceCm + 1.0f, Policy.FarDistanceCm);
    Entry.DistancePolicy.MinIntervalSeconds = FMath::Max(0.0f, Policy.MinIntervalSeconds);
    Entry.DistancePolicy.MaxIntervalSeconds = FMath::Max(Entry.DistancePolicy.MinIntervalSeconds, Policy.MaxIntervalSeconds);
    Entry.AccumulatedDelta = 0.0f;
    Entry.Priority = Priority;
    Entry.Serial = NextSerial++;

    MarkDispatchOrderDirty();
    return Handle;
}

void UGameUpdateSubSystem::UnregisterUpdate(int32 Handle)
{
    if (!EnsureGameUpdateThread(TEXT("UGameUpdateSubSystem::UnregisterUpdate")))
    {
        return;
    }

    if (Handle == INDEX_NONE)
    {
        return;
    }

    if (bIsDispatching)
    {
        PendingRemoveHandleSet.Add(Handle);
        return;
    }

    if (UpdateEntries.Remove(Handle) > 0)
    {
        if (UpdateEntries.Num() == 0)
        {
            // GameInstance subsystems survive map travel. Release all callback/capture allocator
            // storage when the last world-owned registration disappears.
            UpdateEntries.Empty();
            SortedHandles.Empty();
            PendingRemoveHandleSet.Empty();
            bSortedHandlesDirty = false;
        }
        else
        {
            MarkDispatchOrderDirty();
        }
    }
}

void UGameUpdateSubSystem::UnregisterOwner(const UObject* Owner)
{
    if (!EnsureGameUpdateThread(TEXT("UGameUpdateSubSystem::UnregisterOwner")))
    {
        return;
    }

    if (!Owner)
    {
        return;
    }

    for (const TPair<int32, FGameUpdateEntry>& Pair : UpdateEntries)
    {
        if (!Pair.Value.Owner.IsValid() || Pair.Value.Owner.Get() == Owner)
        {
            PendingRemoveHandleSet.Add(Pair.Key);
        }
    }

    // If called from inside a callback, defer physical removal until the dispatcher
    // finishes iterating the stable handle array.
    if (!bIsDispatching)
    {
        FlushPendingRemovals();
    }
}

void UGameUpdateSubSystem::Tick(float DeltaTime)
{
    if (!EnsureGameUpdateThread(TEXT("UGameUpdateSubSystem::Tick")))
    {
        return;
    }

    if (!bInitialized || bIsDispatching)
    {
        return;
    }

    if (UpdateEntries.Num() == 0)
    {
        return;
    }

    if (!FMath::IsFinite(DeltaTime) || DeltaTime <= 0.0f)
    {
        RemoveInvalidEntries();
        return;
    }

    RebuildDispatchOrderIfNeeded();

    struct FScopedDispatchFlag
    {
        bool& Flag;
        const bool PreviousValue;

        explicit FScopedDispatchFlag(bool& InFlag)
            : Flag(InFlag)
            , PreviousValue(InFlag)
        {
            Flag = true;
        }

        ~FScopedDispatchFlag()
        {
            Flag = PreviousValue;
        }
    } DispatchGuard(bIsDispatching);

    FVector ObserverLocation = FVector::ZeroVector;
    bool bHasObserverLocation = false;
    if (UWorld* World = GetTickableGameObjectWorld(); IsValid(World))
    {
        if (const APlayerController* PC = World->GetFirstPlayerController(); IsValid(PC))
        {
            if (const APawn* Pawn = PC->GetPawn(); IsValid(Pawn))
            {
                ObserverLocation = Pawn->GetActorLocation();
                bHasObserverLocation = !ObserverLocation.ContainsNaN();
            }
            else if (IsValid(PC->PlayerCameraManager))
            {
                ObserverLocation = PC->PlayerCameraManager->GetCameraLocation();
                bHasObserverLocation = !ObserverLocation.ContainsNaN();
            }
        }
    }

    UpdateAdaptiveAsyncPhysicsInterpolation(DeltaTime);

    const uint64 DispatchGeneration = LifecycleGeneration;
    for (const int32 Handle : SortedHandles)
    {
        // Most frames have no deferred removals. Avoid a hash lookup for every
        // registered callback unless a callback actually unregistered something.
        if (PendingRemoveHandleSet.Num() > 0 && PendingRemoveHandleSet.Contains(Handle))
        {
            continue;
        }

        FGameUpdateEntry* Entry = UpdateEntries.Find(Handle);
        if (!Entry || !Entry->Owner.IsValid() || !Entry->UpdateFunction.IsValid())
        {
            PendingRemoveHandleSet.Add(Handle);
            continue;
        }

        float EffectiveDeltaTime = DeltaTime;
        if (Entry->DistancePolicy.bEnabled && bHasObserverLocation)
        {
            const AActor* OwnerActor = Cast<AActor>(Entry->Owner.Get());
            if (!OwnerActor)
            {
                if (const UActorComponent* OwnerComp = Cast<UActorComponent>(Entry->Owner.Get()))
                {
                    OwnerActor = OwnerComp->GetOwner();
                }
            }
            if (IsValid(OwnerActor))
            {
                const FVector OwnerLoc = OwnerActor->GetActorLocation();
                if (!OwnerLoc.ContainsNaN())
                {
                    const float DistCm = static_cast<float>(FVector::Dist(OwnerLoc, ObserverLocation));
                    float TargetInterval = Entry->DistancePolicy.MinIntervalSeconds;
                    if (DistCm > Entry->DistancePolicy.NearDistanceCm)
                    {
                        const float Span = Entry->DistancePolicy.FarDistanceCm - Entry->DistancePolicy.NearDistanceCm;
                        const float Alpha = FMath::Clamp((DistCm - Entry->DistancePolicy.NearDistanceCm) / Span, 0.0f, 1.0f);
                        // Quadratic ramp keeps near/mid-range objects responsive while stretching far tick deltas.
                        TargetInterval = FMath::Lerp(
                            Entry->DistancePolicy.MinIntervalSeconds,
                            Entry->DistancePolicy.MaxIntervalSeconds,
                            Alpha * Alpha);
                    }
                    Entry->AccumulatedDelta += DeltaTime;
                    if (TargetInterval > KINDA_SMALL_NUMBER && Entry->AccumulatedDelta < TargetInterval)
                    {
                        continue;
                    }
                    EffectiveDeltaTime = Entry->AccumulatedDelta;
                    Entry->AccumulatedDelta = 0.0f;
                }
            }
        }

        // Keep the callable stable when registration reallocates the map or teardown clears it.
        const TSharedPtr<TFunction<void(float)>> Callback = Entry->UpdateFunction;
        (*Callback)(EffectiveDeltaTime);
        if (!bInitialized || LifecycleGeneration != DispatchGeneration)
        {
            return; // SortedHandles may have been cleared by world/game-instance teardown.
        }
    }

    FlushPendingRemovals();
}

void UGameUpdateSubSystem::UpdateAdaptiveAsyncPhysicsInterpolation(const float DeltaTime)
{
    const UPhysicsSettings* PhysSettings = UPhysicsSettings::Get();
    if (!PhysSettings || !PhysSettings->bTickPhysicsAsync || !FMath::IsFinite(DeltaTime) || DeltaTime <= 0.0f)
    {
        return;
    }

    const float AsyncFixedStep = (FMath::IsFinite(PhysSettings->AsyncFixedTimeStepSize)
        && PhysSettings->AsyncFixedTimeStepSize > KINDA_SMALL_NUMBER)
        ? FMath::Clamp(PhysSettings->AsyncFixedTimeStepSize, 1.0f / 240.0f, 0.05f)
        : (1.0f / 60.0f);
    const float SampleDt = FMath::Clamp(DeltaTime, 0.001f, 0.12f);
    // Fast attack when frame time rises (prevents buffer underflow immediately), slow release when FPS recovers.
    const float Alpha = (SampleDt > SmoothedRenderDeltaSeconds) ? 0.35f : 0.04f;
    SmoothedRenderDeltaSeconds = FMath::Lerp(SmoothedRenderDeltaSeconds, SampleDt, Alpha);

    // Keep p.AsyncInterpolationMultiplier fixed at a steady 2.5x buffer depth; mutating it
    // dynamically across FPS fluctuations shifts Chaos's interpolation clock and causes visible hitches.
    constexpr float SteadyMultiplier = 2.5f;
    if (LastAppliedAsyncInterpMultiplier < 0.0f)
    {
        if (IConsoleVariable* InterpMultCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("p.AsyncInterpolationMultiplier")))
        {
            InterpMultCVar->Set(SteadyMultiplier, ECVF_SetByCode);
        }
        LastAppliedAsyncInterpMultiplier = SteadyMultiplier;
    }

    // Ensure Chaos solver catch-up cap covers at least one render frame so low-FPS / high-physics-Hz
    // sessions never drop substeps and stutter.
    const float DesiredMaxDelta = FMath::Clamp(SmoothedRenderDeltaSeconds * 1.25f, 0.05f, 0.12f);
    if (LastAppliedChaosMaxDelta < 0.0f || FMath::Abs(DesiredMaxDelta - LastAppliedChaosMaxDelta) >= 0.01f)
    {
        if (IConsoleVariable* MaxDtCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("p.Chaos.Solver.MaxDeltaTime")))
        {
            MaxDtCVar->Set(DesiredMaxDelta, ECVF_SetByCode);
        }
        LastAppliedChaosMaxDelta = DesiredMaxDelta;
    }
}

void UGameUpdateSubSystem::MarkDispatchOrderDirty()
{
    bSortedHandlesDirty = true;
}

void UGameUpdateSubSystem::RebuildDispatchOrderIfNeeded()
{
    if (!bSortedHandlesDirty)
    {
        return;
    }

    SortedHandles.Reset(UpdateEntries.Num());
    for (const TPair<int32, FGameUpdateEntry>& Pair : UpdateEntries)
    {
        if (Pair.Value.Owner.IsValid() && Pair.Value.UpdateFunction.IsValid())
        {
            SortedHandles.Add(Pair.Key);
        }
        else
        {
            PendingRemoveHandleSet.Add(Pair.Key);
        }
    }

    SortedHandles.Sort([this](const int32 A, const int32 B)
    {
        const FGameUpdateEntry* EntryA = UpdateEntries.Find(A);
        const FGameUpdateEntry* EntryB = UpdateEntries.Find(B);
        if (!EntryA || !EntryB)
        {
            return A < B;
        }
        if (EntryA->Priority != EntryB->Priority)
        {
            return EntryA->Priority < EntryB->Priority;
        }
        return EntryA->Serial < EntryB->Serial;
    });

    bSortedHandlesDirty = false;
}

void UGameUpdateSubSystem::RemoveInvalidEntries()
{
    for (const TPair<int32, FGameUpdateEntry>& Pair : UpdateEntries)
    {
        if (!Pair.Value.Owner.IsValid() || !Pair.Value.UpdateFunction.IsValid())
        {
            PendingRemoveHandleSet.Add(Pair.Key);
        }
    }

    FlushPendingRemovals();
}

void UGameUpdateSubSystem::FlushPendingRemovals()
{
    if (PendingRemoveHandleSet.Num() == 0)
    {
        return;
    }

    int32 RemovedCount = 0;
    for (const int32 Handle : PendingRemoveHandleSet)
    {
        RemovedCount += UpdateEntries.Remove(Handle);
    }
    PendingRemoveHandleSet.Empty();

    if (RemovedCount > 0)
    {
        if (UpdateEntries.Num() == 0)
        {
            UpdateEntries.Empty();
            SortedHandles.Empty();
            PendingRemoveHandleSet.Empty();
            bSortedHandlesDirty = false;
        }
        else
        {
            MarkDispatchOrderDirty();
        }
    }
}
