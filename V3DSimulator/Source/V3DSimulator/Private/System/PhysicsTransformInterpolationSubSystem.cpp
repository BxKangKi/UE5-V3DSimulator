// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file PhysicsTransformInterpolationSubSystem.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "System/PhysicsTransformInterpolationSubSystem.h"
#include "System/V3DTransformInterpolation.h"
#include "System/ActorHelper.h"
#include "System/GameUpdateSubSystem.h"
#include "Async/ParallelFor.h"
#include "Templates/UnrealTemplate.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SceneComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "Subsystems/SubsystemCollection.h"


namespace
{
    constexpr int32 ParallelTransformInterpolationThreshold = 4;

    struct FPhysicsInterpolationWorkItem
    {
        int32 EntryIndex = INDEX_NONE;
        uint64 Revision = 0;
        FTransform CurrentTransform = FTransform::Identity;
        FTransform TargetTransform = FTransform::Identity;
        FVector CurrentLinearVelocity = FVector::ZeroVector;
        FVector CurrentAngularVelocity = FVector::ZeroVector;
        FVector TargetLinearVelocity = FVector::ZeroVector;
        FVector TargetAngularVelocity = FVector::ZeroVector;
        FVector ResultLocation = FVector::ZeroVector;
        FQuat ResultRotation = FQuat::Identity;
        FVector ResultScale = FVector::OneVector;
        FVector ResultLinearVelocity = FVector::ZeroVector;
        FVector ResultAngularVelocity = FVector::ZeroVector;
        float InterpSpeed = 0.0f;
        float TeleportDistance = 0.0f;
        float DeltaTime = 0.0f;
        float MaxFeedforwardDeltaTime = 1.0f / 60.0f;
        bool bApplyScale = false;
        bool bTeleport = false;
        bool bShouldApply = false;
        bool bAtTarget = false;
    };

    static void CalculatePhysicsInterpolation(FPhysicsInterpolationWorkItem& Work)
    {
        const FVector CurrentLocation = Work.CurrentTransform.GetLocation();
        const FVector TargetLocation = Work.TargetTransform.GetLocation();
        const FQuat CurrentRotation = Work.CurrentTransform.GetRotation().GetNormalized();
        const FQuat TargetRotation = Work.TargetTransform.GetRotation().GetNormalized();
        const bool bLocationAtTarget = CurrentLocation.Equals(TargetLocation, 0.01f);
        const bool bRotationAtTarget = CurrentRotation.Equals(TargetRotation, 0.0001f);
        const bool bScaleAtTarget = !Work.bApplyScale
            || Work.CurrentTransform.GetScale3D().Equals(Work.TargetTransform.GetScale3D(), 0.001f);
        const bool bVelAtTarget = Work.CurrentLinearVelocity.SizeSquared() <= 1.0
            && Work.CurrentAngularVelocity.SizeSquared() <= 1.0e-4
            && Work.TargetLinearVelocity.SizeSquared() <= 1.0
            && Work.TargetAngularVelocity.SizeSquared() <= 1.0e-4;

        if (bLocationAtTarget && bRotationAtTarget && bScaleAtTarget && bVelAtTarget)
        {
            Work.ResultLocation = TargetLocation;
            Work.ResultRotation = TargetRotation;
            Work.ResultScale = Work.TargetTransform.GetScale3D();
            Work.ResultLinearVelocity = FVector::ZeroVector;
            Work.ResultAngularVelocity = FVector::ZeroVector;
            Work.bShouldApply = false;
            Work.bAtTarget = true;
            return;
        }

        const FV3DTransformSpringResult Step = FV3DTransformSpring::StepTransform(
            Work.CurrentTransform,
            Work.CurrentLinearVelocity,
            Work.CurrentAngularVelocity,
            Work.TargetTransform,
            Work.TargetLinearVelocity,
            Work.TargetAngularVelocity,
            Work.InterpSpeed,
            Work.TeleportDistance,
            Work.DeltaTime,
            Work.bApplyScale,
            Work.MaxFeedforwardDeltaTime);

        Work.ResultLocation = Step.Transform.GetLocation();
        Work.ResultRotation = Step.Transform.GetRotation();
        Work.ResultScale = Step.Transform.GetScale3D();
        Work.ResultLinearVelocity = Step.LinearVelocity;
        Work.ResultAngularVelocity = Step.AngularVelocity;
        Work.bTeleport = Step.bTeleported;
        Work.bShouldApply = true;
        Work.bAtTarget = Step.bAtTarget;
    }
}

UPhysicsTransformInterpolationSubSystem* UPhysicsTransformInterpolationSubSystem::Get(const UObject* WorldContextObject)
{
    return V3DSubsystemUtils::FindGameInstanceSubsystem<UPhysicsTransformInterpolationSubSystem>(WorldContextObject);
}

void UPhysicsTransformInterpolationSubSystem::Initialize(FSubsystemCollectionBase& Collection)
{
    Super::Initialize(Collection);
    // Register lazily only while at least one transform still needs interpolation.
}

void UPhysicsTransformInterpolationSubSystem::Deinitialize()
{
    UnregisterGameUpdate();
    Entries.Empty();
    Super::Deinitialize();
}

void UPhysicsTransformInterpolationSubSystem::RegisterGameUpdate()
{
    if (GameUpdateHandle != INDEX_NONE)
    {
        return;
    }

    if (UGameUpdateSubSystem* GameUpdate = UGameUpdateSubSystem::Get(this))
    {
        TWeakObjectPtr<UPhysicsTransformInterpolationSubSystem> WeakThis(this);
        GameUpdateHandle = GameUpdate->RegisterUpdate(
            this,
            [WeakThis](const float DeltaSeconds)
            {
                if (UPhysicsTransformInterpolationSubSystem* StrongThis = WeakThis.Get())
                {
                    StrongThis->UpdateFromGameUpdate(DeltaSeconds);
                }
            },
            -50);
    }
}

void UPhysicsTransformInterpolationSubSystem::UnregisterGameUpdate()
{
    if (GameUpdateHandle == INDEX_NONE)
    {
        return;
    }

    if (UGameUpdateSubSystem* GameUpdate = UGameUpdateSubSystem::Get(this))
    {
        GameUpdate->UnregisterUpdate(GameUpdateHandle);
    }
    GameUpdateHandle = INDEX_NONE;
}

void UPhysicsTransformInterpolationSubSystem::SubmitPhysicsTransformForComponent(
    const UObject* WorldContextObject,
    USceneComponent* Component,
    const FTransform& TargetTransform,
    float InterpSpeed,
    float TeleportDistance,
    bool bApplyScale,
    bool bCanMoveSimulatingPrimitive)
{
    if (UPhysicsTransformInterpolationSubSystem* Subsystem = Get(WorldContextObject))
    {
        Subsystem->SubmitTransform(Component, TargetTransform, InterpSpeed, TeleportDistance, bApplyScale, bCanMoveSimulatingPrimitive);
    }
}

void UPhysicsTransformInterpolationSubSystem::SubmitTransform(
    USceneComponent* Component,
    const FTransform& TargetTransform,
    float InterpSpeed,
    float TeleportDistance,
    bool bApplyScale,
    bool bCanMoveSimulatingPrimitive)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("SubmitTransform must run on the game thread"))
        || !IsValid(Component) || !Component->IsRegistered() || TargetTransform.ContainsNaN()
        || !TargetTransform.GetRotation().IsNormalized()
        || !FMath::IsFinite(InterpSpeed) || !FMath::IsFinite(TeleportDistance))
    {
        return;
    }

    const float SafeInterpSpeed = FMath::Max(0.0f, InterpSpeed);
    const float SafeTeleportDistance = FMath::Max(0.0f, TeleportDistance);

    for (FInterpolatedTransformEntry& Entry : Entries)
    {
        if (Entry.Component.Get() == Component)
        {
            const bool bSettingsChanged =
                !FMath::IsNearlyEqual(Entry.InterpSpeed, SafeInterpSpeed) ||
                !FMath::IsNearlyEqual(Entry.TeleportDistance, SafeTeleportDistance) ||
                Entry.bApplyScale != bApplyScale ||
                Entry.bCanMoveSimulatingPrimitive != bCanMoveSimulatingPrimitive;
            const bool bTargetChanged = !Entry.TargetTransform.Equals(TargetTransform, 0.001f);
            const bool bDiscontinuity = SafeTeleportDistance > 0.0f
                && FVector::DistSquared(Entry.TargetTransform.GetLocation(), TargetTransform.GetLocation()) > FMath::Square(SafeTeleportDistance);

            if (bDiscontinuity)
            {
                Entry.PrevTargetTransform = TargetTransform;
                Entry.bHasPrevTarget = true;
                Entry.RenderLinearVelocity = FVector::ZeroVector;
                Entry.RenderAngularVelocity = FVector::ZeroVector;
                Entry.TargetLinearVelocity = FVector::ZeroVector;
                Entry.TargetAngularVelocity = FVector::ZeroVector;
                Entry.LastTargetChangeClock = ElapsedClock;
            }
            else if (bTargetChanged)
            {
                Entry.PrevTargetTransform = Entry.TargetTransform;
                Entry.bHasPrevTarget = true;
                const double Dt = ElapsedClock - Entry.LastTargetChangeClock;
                if (Dt >= 0.002 && Dt <= 0.25)
                {
                    if (Dt >= 0.004 && Dt <= 0.10)
                    {
                        Entry.SmoothedStepInterval = FMath::Lerp(Entry.SmoothedStepInterval, Dt, 0.20);
                    }
                    const double LowFpsVelBlend = FMath::Clamp((static_cast<double>(SmoothedDeltaTime) - (1.0 / 60.0)) / (2.0 / 60.0), 0.0, 1.0);
                    const double VelEmaAlpha = FMath::Lerp(0.38, 0.16, LowFpsVelBlend);
                    const FVector RawVel = (TargetTransform.GetLocation() - Entry.TargetTransform.GetLocation()) / Dt;
                    if (!RawVel.ContainsNaN())
                    {
                        Entry.TargetLinearVelocity = FMath::Lerp(
                            Entry.TargetLinearVelocity,
                            RawVel.GetClampedToMaxSize(12000.0),
                            VelEmaAlpha);
                    }
                    const FQuat PrevQ = Entry.TargetTransform.GetRotation().GetNormalized();
                    const FQuat NextQ = TargetTransform.GetRotation().GetNormalized();
                    FQuat DeltaQ = ((PrevQ | NextQ) < 0.0 ? -NextQ : NextQ) * PrevQ.Inverse();
                    DeltaQ.Normalize();
                    if (DeltaQ.W < 0.0)
                    {
                        DeltaQ = -DeltaQ;
                    }
                    const FVector RawAngVel = DeltaQ.ToRotationVector() / Dt;
                    if (!RawAngVel.ContainsNaN())
                    {
                        Entry.TargetAngularVelocity = FMath::Lerp(
                            Entry.TargetAngularVelocity,
                            RawAngVel.GetClampedToMaxSize(30.0),
                            VelEmaAlpha);
                    }
                }
                else
                {
                    Entry.TargetLinearVelocity = FVector::ZeroVector;
                    Entry.TargetAngularVelocity = FVector::ZeroVector;
                }
                Entry.LastTargetChangeClock = ElapsedClock;
            }
            else if ((ElapsedClock - Entry.LastTargetChangeClock) > 0.06)
            {
                // Preserve velocity across intermediate high-FPS frames between async physics steps;
                // only clear once the target has remained stationary past the physics step window.
                Entry.TargetLinearVelocity = FVector::ZeroVector;
                Entry.TargetAngularVelocity = FVector::ZeroVector;
            }

            Entry.LastSubmitClock = ElapsedClock;
            Entry.Revision = NextRevision++;
            Entry.TargetTransform = TargetTransform;
            Entry.InterpSpeed = SafeInterpSpeed;
            Entry.TeleportDistance = SafeTeleportDistance;
            Entry.bApplyScale = bApplyScale;
            Entry.bCanMoveSimulatingPrimitive = bCanMoveSimulatingPrimitive;
            Entry.bAtTarget = Entry.bAtTarget && !bTargetChanged && !bSettingsChanged;
            if (!Entry.bAtTarget)
            {
                RegisterGameUpdate();
            }
            return;
        }
    }

    FInterpolatedTransformEntry NewEntry;
    NewEntry.Component = Component;
    NewEntry.Revision = NextRevision++;
    NewEntry.PrevTargetTransform = Component->GetComponentTransform();
    NewEntry.TargetTransform = TargetTransform;
    NewEntry.bHasPrevTarget = true;
    NewEntry.LastSubmitClock = ElapsedClock;
    NewEntry.LastTargetChangeClock = ElapsedClock;
    NewEntry.InterpSpeed = SafeInterpSpeed;
    NewEntry.TeleportDistance = SafeTeleportDistance;
    NewEntry.bApplyScale = bApplyScale;
    NewEntry.bCanMoveSimulatingPrimitive = bCanMoveSimulatingPrimitive;
    Entries.Add(MoveTemp(NewEntry));
    RegisterGameUpdate();
}

void UPhysicsTransformInterpolationSubSystem::ClearComponent(USceneComponent* Component)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("ClearComponent must run on the game thread")) || !Component)
    {
        return;
    }

    Entries.RemoveAllSwap([Component](const FInterpolatedTransformEntry& Entry)
    {
        return !Entry.Component.IsValid() || Entry.Component.Get() == Component;
    }, EAllowShrinking::No);
    if (Entries.Num() == 0)
    {
        Entries.Empty();
        UnregisterGameUpdate();
    }
}

void UPhysicsTransformInterpolationSubSystem::ClearOwner(const UObject* Owner)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("ClearOwner must run on the game thread")) || !Owner)
    {
        return;
    }

    Entries.RemoveAllSwap([Owner](const FInterpolatedTransformEntry& Entry)
    {
        const USceneComponent* Component = Entry.Component.Get();
        return !Component || Component->GetOwner() == Owner;
    }, EAllowShrinking::No);
    if (Entries.Num() == 0)
    {
        Entries.Empty();
        UnregisterGameUpdate();
    }
}

bool UPhysicsTransformInterpolationSubSystem::ShouldSkipComponent(
    const USceneComponent* Component, bool bCanMoveSimulatingPrimitive, bool bTickPhysicsAsync) const
{
    if (!IsValid(Component))
    {
        return true;
    }

    const USkeletalMeshComponent* SkeletalMesh = Cast<USkeletalMeshComponent>(Component);
    if (SkeletalMesh && SkeletalMesh->IsSimulatingPhysics())
    {
        return true;
    }

    const UPrimitiveComponent* Primitive = Cast<UPrimitiveComponent>(Component);
    if (Primitive && Primitive->IsSimulatingPhysics())
    {
        // Under Chaos Async Physics, never teleport a simulating rigid body backwards on GT;
        // Chaos owns its built-in render interpolation for simulating particles.
        if (!bCanMoveSimulatingPrimitive || bTickPhysicsAsync)
        {
            return true;
        }
    }

    return false;
}

void UPhysicsTransformInterpolationSubSystem::UpdateFromGameUpdate(float DeltaTime)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("Interpolation must run on the game thread"))
        || bIsUpdating || !FMath::IsFinite(DeltaTime))
    {
        return;
    }
    TGuardValue<bool> UpdateGuard(bIsUpdating, true);
    // Allow low render FPS (< 20 FPS) to maintain real-time pacing while still capping extreme hitches.
    const float SafeDeltaTime = FMath::Clamp(DeltaTime, 0.0f, 0.15f);
    if (SafeDeltaTime <= 0.0f)
    {
        return;
    }
    ElapsedClock += static_cast<double>(SafeDeltaTime);

    // Compact first so entry indices remain stable for the immutable worker snapshots below.
    Entries.RemoveAllSwap([](const FInterpolatedTransformEntry& Entry)
    {
        return !Entry.Component.IsValid() || !Entry.Component->IsRegistered();
    }, EAllowShrinking::No);

    const UPhysicsSettings* PhysSettings = UPhysicsSettings::Get();
    const bool bTickPhysicsAsync = PhysSettings && PhysSettings->bTickPhysicsAsync;
    const float AsyncFixedStep = (bTickPhysicsAsync && FMath::IsFinite(PhysSettings->AsyncFixedTimeStepSize)
        && PhysSettings->AsyncFixedTimeStepSize > KINDA_SMALL_NUMBER)
        ? FMath::Clamp(PhysSettings->AsyncFixedTimeStepSize, 1.0f / 240.0f, 0.05f)
        : (1.0f / 60.0f);
    SmoothedDeltaTime = FMath::Lerp(SmoothedDeltaTime, FMath::Clamp(SafeDeltaTime, 0.001f, 0.12f), 0.10f);
    // Bound spring stiffness gently only under severe frame drops so critically-damped tracking
    // remains crisp across 30-240+ FPS without staircase snapping.
    const float MaxLowFpsSpringSpeed = FMath::Clamp(
        1.35f / (2.421265f * FMath::Max(SmoothedDeltaTime, AsyncFixedStep)),
        10.0f,
        24.0f);
    const float SpringDeltaTime = bTickPhysicsAsync
        ? FMath::Clamp(SafeDeltaTime, 0.001f, FMath::Clamp(FMath::Max(SmoothedDeltaTime * 1.5f, AsyncFixedStep * 2.0f), 0.004f, 0.10f))
        : FMath::Min(SafeDeltaTime, 0.10f);

    TArray<FPhysicsInterpolationWorkItem, TInlineAllocator<64>> WorkItems;
    WorkItems.Reserve(Entries.Num());
    for (int32 EntryIndex = 0; EntryIndex < Entries.Num(); ++EntryIndex)
    {
        FInterpolatedTransformEntry& Entry = Entries[EntryIndex];
        USceneComponent* Component = Entry.Component.Get();
        if (!IsValid(Component) || ShouldSkipComponent(Component, Entry.bCanMoveSimulatingPrimitive, bTickPhysicsAsync) || Entry.bAtTarget)
        {
            continue;
        }

        const FTransform CurrentTransform = Component->GetComponentTransform();
        if (CurrentTransform.ContainsNaN() || Entry.TargetTransform.ContainsNaN())
        {
            continue;
        }

        // Smoothly decay stale velocity across [2.5 * AsyncFixedStep, 6.5 * AsyncFixedStep] and
        // advance the target continuously by elapsed phase time since the last async physics step.
        const double TimeSinceChange = FMath::Max(0.0, ElapsedClock - Entry.LastTargetChangeClock);
        const double VelHoldWindow = FMath::Max(0.06, static_cast<double>(AsyncFixedStep) * 2.5);
        const double VelDecayWindow = FMath::Max(0.14, static_cast<double>(AsyncFixedStep) * 4.0);
        const double VelKeepAlpha = (TimeSinceChange <= VelHoldWindow)
            ? 1.0
            : FMath::Clamp(1.0 - (TimeSinceChange - VelHoldWindow) / VelDecayWindow, 0.0, 1.0);
        const FVector EffectiveTargetVel = Entry.TargetLinearVelocity * VelKeepAlpha;
        const FVector EffectiveTargetAngVel = Entry.TargetAngularVelocity * VelKeepAlpha;

        FTransform ContinuousTarget = Entry.TargetTransform;
        if (bTickPhysicsAsync)
        {
            const double StepInterval = FMath::Clamp(
                Entry.SmoothedStepInterval,
                static_cast<double>(AsyncFixedStep) * 0.5,
                static_cast<double>(AsyncFixedStep) * 2.5);
            if (Entry.bHasPrevTarget)
            {
                const double InterpAlpha = FMath::Clamp(TimeSinceChange / StepInterval, 0.0, 1.0);
                ContinuousTarget = FV3DTransformSpring::InterpolatePhysicsSnapshots(
                    Entry.PrevTargetTransform,
                    Entry.TargetTransform,
                    InterpAlpha,
                    Entry.bApplyScale);
            }
            const double OverrunDt = FMath::Clamp(TimeSinceChange - StepInterval, 0.0, static_cast<double>(AsyncFixedStep) * 0.35);
            if (OverrunDt > UE_DOUBLE_SMALL_NUMBER)
            {
                FVector PosOffset = EffectiveTargetVel * OverrunDt;
                if (PosOffset.SizeSquared() > 120.0 * 120.0)
                {
                    PosOffset = PosOffset.GetClampedToMaxSize(120.0);
                }
                ContinuousTarget.AddToTranslation(PosOffset);
                FVector AngOffset = EffectiveTargetAngVel * OverrunDt;
                const double AngMag = AngOffset.Size();
                if (AngMag > UE_DOUBLE_SMALL_NUMBER)
                {
                    if (AngMag > UE_DOUBLE_PI * 0.15)
                    {
                        AngOffset *= ((UE_DOUBLE_PI * 0.15) / AngMag);
                    }
                    ContinuousTarget.SetRotation((FQuat::MakeFromRotationVector(AngOffset) * ContinuousTarget.GetRotation()).GetNormalized());
                }
            }
        }

        const float EffectiveInterpSpeed = bTickPhysicsAsync
            ? FMath::Clamp(FMath::Max(Entry.InterpSpeed, 14.0f), FMath::Min(12.0f, MaxLowFpsSpringSpeed), MaxLowFpsSpringSpeed)
            : Entry.InterpSpeed;

        FPhysicsInterpolationWorkItem& Work = WorkItems.AddDefaulted_GetRef();
        Work.EntryIndex = EntryIndex;
        Work.Revision = Entry.Revision;
        Work.CurrentTransform = CurrentTransform;
        Work.TargetTransform = ContinuousTarget;
        Work.CurrentLinearVelocity = Entry.RenderLinearVelocity;
        Work.CurrentAngularVelocity = Entry.RenderAngularVelocity;
        Work.TargetLinearVelocity = EffectiveTargetVel;
        Work.TargetAngularVelocity = EffectiveTargetAngVel;
        Work.InterpSpeed = EffectiveInterpSpeed;
        Work.TeleportDistance = Entry.TeleportDistance;
        Work.DeltaTime = SpringDeltaTime;
        Work.MaxFeedforwardDeltaTime = 0.0f;
        Work.bApplyScale = Entry.bApplyScale;
    }

    auto CalculateItem = [&WorkItems](const int32 Index)
    {
        CalculatePhysicsInterpolation(WorkItems[Index]);
    };
    if (WorkItems.Num() >= ParallelTransformInterpolationThreshold)
    {
        // Workers operate only on value snapshots and disjoint output elements with zero-latency
        // unbalanced work stealing. UObject access and scene-transform writes remain on the game thread.
        ParallelFor(WorkItems.Num(), CalculateItem, EParallelForFlags::Unbalanced);
    }
    else
    {
        for (int32 Index = 0; Index < WorkItems.Num(); ++Index)
        {
            CalculateItem(Index);
        }
    }

    // Scene-transform setters can synchronously broadcast overlap/transform
    // callbacks. Those callbacks may remove, swap, resubmit or append Entries.
    // A valid array index alone does not identify the work that was calculated.
    const auto FindCurrentEntry = [this](const FPhysicsInterpolationWorkItem& Work) -> FInterpolatedTransformEntry*
    {
        if (Entries.IsValidIndex(Work.EntryIndex) && Entries[Work.EntryIndex].Revision == Work.Revision)
        {
            return &Entries[Work.EntryIndex];
        }
        return Entries.FindByPredicate([&Work](const FInterpolatedTransformEntry& Candidate)
        {
            return Candidate.Revision == Work.Revision;
        });
    };

    for (const FPhysicsInterpolationWorkItem& Work : WorkItems)
    {
        FInterpolatedTransformEntry* Entry = FindCurrentEntry(Work);
        if (!Entry) continue;
        const TWeakObjectPtr<USceneComponent> WeakComponent = Entry->Component;
        USceneComponent* Component = WeakComponent.Get();
        // An earlier component's transform callback may unregister this one without destroying
        // its UObject. Recheck registration at the write boundary, after snapshot calculation.
        if (!IsValid(Component) || !Component->IsRegistered()
            || ShouldSkipComponent(Component, Entry->bCanMoveSimulatingPrimitive, bTickPhysicsAsync)) continue;

        if (Work.bShouldApply)
        {
            // Preserve physics interpolation history on smooth steps; only teleport on actual discontinuities.
            Component->SetWorldLocationAndRotation(
                Work.ResultLocation,
                Work.ResultRotation,
                false,
                nullptr,
                Work.bTeleport ? ETeleportType::TeleportPhysics : ETeleportType::None);

            // Never dereference Entry or the raw component retained across a callback.
            Entry = FindCurrentEntry(Work);
            Component = WeakComponent.Get();
            if (!Entry || !IsValid(Component) || !Component->IsRegistered()
                || ShouldSkipComponent(Component, Entry->bCanMoveSimulatingPrimitive, bTickPhysicsAsync)) continue;
            if (Work.bApplyScale)
            {
                Component->SetWorldScale3D(Work.ResultScale);
            }
        }

        Entry = FindCurrentEntry(Work);
        if (Entry && WeakComponent.IsValid())
        {
            Entry->RenderLinearVelocity = Work.ResultLinearVelocity;
            Entry->RenderAngularVelocity = Work.ResultAngularVelocity;
            Entry->bAtTarget = Work.bAtTarget;
        }
    }

    // Release completed/dead entries even while another target is still moving.
    Entries.RemoveAllSwap([](const FInterpolatedTransformEntry& Entry)
    {
        return !Entry.Component.IsValid() || !Entry.Component->IsRegistered() || Entry.bAtTarget;
    }, EAllowShrinking::No);
    const bool bHasPendingInterpolation = !Entries.IsEmpty();
    if (!bHasPendingInterpolation)
    {
        // Completed targets do not need to remain in a persistent GameInstance subsystem. A later
        // submission recreates its compact entry and re-registers the dispatcher on demand.
        Entries.Empty();
        UnregisterGameUpdate();
    }
}
