// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#include "Character/CharacterControllerMovementComponent.h"
#include "GameFramework/PhysicsVolume.h"
#include "Character/CharacterComponent.h"
#include "Character/SwimmingSurfaceMath.h"
#include "GameFramework/Character.h"
#include "Gravity/GravityFieldSubsystem.h"
#include "Gravity/GravityFieldTypes.h"
#include "Engine/World.h"
#include "Model/DynamicActor.h"
#include "PhysicsEngine/PhysicsSettings.h"

const UCharacterComponent* UCharacterControllerMovementComponent::GetCachedCharacterState() const
{
    AActor* OwnerActor = CharacterOwner;
    if (!IsValid(OwnerActor))
    {
        CachedCharacterOwner.Reset();
        CachedCharacterComponent.Reset();
        return nullptr;
    }
    if (CachedCharacterOwner.Get() == OwnerActor)
    {
        if (const UCharacterComponent* Cached = CachedCharacterComponent.Get(); IsValid(Cached))
        {
            return Cached;
        }
    }
    CachedCharacterOwner = OwnerActor;
    UCharacterComponent* Found = OwnerActor->FindComponentByClass<UCharacterComponent>();
    CachedCharacterComponent = Found;
    return Found;
}

void UCharacterControllerMovementComponent::PhysSwimming(const float DeltaTime, const int32 Iterations)
{
    if (DeltaTime <= UE_SMALL_NUMBER)
    {
        return;
    }

    // Physics/recovery owns the capsule anchor in this interval. Keep the Swimming mode
    // for animation/water queries, but do not run a second movement integrator.
    const UCharacterComponent* State = GetCachedCharacterState();
    if (State && State->IsRagdollTransitionInProgress())
    {
        StopMovementImmediately();
        ClearAccumulatedForces();
        ConsumeInputVector();
        return;
    }

    if (State && State->IsSwimmingSurfaceHeld())
    {
        // Final input gate also catches acceleration queued before surface capture.
        // Forces, impulses and root motion affect Velocity separately and survive.
        Acceleration.Z = 0.0f;
    }
    const double BeforeZ = UpdatedComponent ? UpdatedComponent->GetComponentLocation().Z : 0.0;
    const float BeforeVelocityZ = static_cast<float>(Velocity.Z);

    // UCharacterMovementComponent::PhysSwimming ultimately uses the current
    // PhysicsVolume's bWaterVolume flag (including inside Swim()) to decide that
    // the character has left water. V3DSimulator water is intentionally queried
    // through UWaterQuerySubsystem instead, so calling the stock implementation
    // would make MOVE_Swimming oscillate back to Falling every movement tick.
    //
    // PhysFlying already provides the collision-safe unrestricted 3D movement we
    // need here and does not require a water PhysicsVolume. MovementMode remains
    // MOVE_Swimming, therefore GetMaxSpeed()/GetMaxBrakingDeceleration() continue
    // to use MaxSwimSpeed and BrakingDecelerationSwimming rather than flying values.
    PhysFlying(DeltaTime, Iterations);

    float SurfaceDeltaZ = 0.0f;
    if (HasValidData() && MovementMode == MOVE_Swimming && IsValid(State)
        && SwimmingSurfaceMath::CanCorrectHeight(BeforeVelocityZ, static_cast<float>(Velocity.Z),
            UpdatedComponent->GetComponentLocation().Z - BeforeZ)
        && State->GetSwimmingSurfaceCorrection(DeltaTime, SurfaceDeltaZ))
    {
        FHitResult SurfaceHit;
        // WaterActor defines a horizontal world-Z plane even with custom gravity.
        // Sweep the capsule so surfacing cannot teleport through a low ceiling.
        SafeMoveUpdatedComponent(FVector(0.0f, 0.0f, SurfaceDeltaZ),
            UpdatedComponent->GetComponentQuat(), true, SurfaceHit, ETeleportType::None);
    }
}

void UCharacterControllerMovementComponent::PhysicsVolumeChanged(APhysicsVolume* NewVolume)
{
    if (MovementMode == MOVE_Swimming && (!NewVolume || !NewVolume->bWaterVolume))
    {
        // The authoritative exit decision is made by ACharacterController using
        // UWaterQuerySubsystem. The stock implementation would immediately switch
        // MOVE_Swimming to MOVE_Falling merely because this is not a water volume.
        return;
    }

    Super::PhysicsVolumeChanged(NewVolume);
}

void UCharacterControllerMovementComponent::RefreshGravity()
{
    UWorld* World = GetWorld();
    if (!World || !CharacterOwner || !UpdatedComponent) return;
    const auto* Fields = World->GetSubsystem<UGravityFieldSubsystem>();
    FVector GravityAcceleration;
    bInGravityField = Fields && Fields->Sample(UpdatedComponent->GetComponentLocation(), CharacterOwner, GravityAcceleration);
    const FVector OldDirection = GetGravityDirection();
    FVector Direction = World->GetGravityZ() > 0.0f ? FVector::UpVector : FVector::DownVector;
    FieldGravityMagnitude = 0.0;
    if (bInGravityField)
    {
        FieldGravityMagnitude = GravityAcceleration.Size();
        // A zero-g field/field centre has no preferred up. Retain the last valid frame.
        Direction = FieldGravityMagnitude > UE_SMALL_NUMBER ? GravityAcceleration / FieldGravityMagnitude : OldDirection;
    }
    if (!Direction.Equals(OldDirection, 1.e-6))
    {
        SetGravityDirection(Direction);
        bForceNextFloorCheck = true;
        CurrentFloor.Clear();
        // A floor that belonged to a different gravity hemisphere is no longer support.
        if (IsMovingOnGround() && FVector::DotProduct(OldDirection, Direction) < 0.9659258)
            SetMovementMode(MOVE_Falling);
    }
    // Physics interaction must use the same acceleration as locomotion after a field transition.
    const float Magnitude = FMath::Abs(GetGravityZ());
    StandingDownwardForceScale = Magnitude > UE_SMALL_NUMBER ? 1.0f : 0.0f;
}
float UCharacterControllerMovementComponent::GetGravityZ() const
{
    return bInGravityField ? -static_cast<float>(FieldGravityMagnitude) * FMath::Max(0.0f, GravityScale)
        : Super::GetGravityZ();
}
void UCharacterControllerMovementComponent::AlignWithGravity()
{
    if (!HasValidData() || !UpdatedComponent) return;
    const UCharacterComponent* State = GetCachedCharacterState();
    if (State && (State->IsRagdollTransitionInProgress() || State->IsStreamingMovementSuspended())) return;
    const FVector Up = -GetGravityDirection();
    const FQuat Current = UpdatedComponent->GetComponentQuat();
    const FQuat Target = (FQuat::FindBetweenNormals(Current.GetUpVector(), Up) * Current).GetNormalized();
    if (!Current.Equals(Target, 1.e-6)) MoveUpdatedComponent(FVector::ZeroVector, Target, true);
}
void UCharacterControllerMovementComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* TickFunction)
{
    const UCharacterComponent* State = GetCachedCharacterState();
    if (State && State->IsStreamingMovementSuspended())
    {
        StopMovementImmediately();
        ClearAccumulatedForces();
        ConsumeInputVector();
        return;
    }
    RefreshGravity();
    AlignWithGravity();
    Super::TickComponent(DeltaTime, TickType, TickFunction);
}
void UCharacterControllerMovementComponent::PerformMovement(float DeltaSeconds)
{
    const UCharacterComponent* State = GetCachedCharacterState();
    if (State && State->IsStreamingMovementSuspended())
    {
        StopMovementImmediately();
        ClearAccumulatedForces();
        ConsumeInputVector();
        return;
    }
    RefreshGravity();
    AlignWithGravity();
    Super::PerformMovement(DeltaSeconds);
}
void UCharacterControllerMovementComponent::SimulateMovement(float DeltaSeconds)
{
    const UCharacterComponent* State = GetCachedCharacterState();
    if (State && State->IsStreamingMovementSuspended())
    {
        StopMovementImmediately();
        ClearAccumulatedForces();
        ConsumeInputVector();
        return;
    }
    RefreshGravity();
    AlignWithGravity();
    Super::SimulateMovement(DeltaSeconds);
}
void UCharacterControllerMovementComponent::PhysicsRotation(float DeltaTime)
{
    const UCharacterComponent* State = GetCachedCharacterState();
    if (State && (State->IsRagdollTransitionInProgress() || State->IsStreamingMovementSuspended())) return;
    Super::PhysicsRotation(DeltaTime);
    AlignWithGravity();
}

void UCharacterControllerMovementComponent::ApplyDownwardForce(float DeltaSeconds)
{
    // Never inject raw Game-Thread downward forces into a simulating ADynamicActor underfoot:
    // off-center capsule downward forces slam dynamic physics boxes into the floor, triggering
    // Chaos depenetration launches or floor tunneling while the player is standing on them.
    if (CurrentFloor.IsWalkableFloor() && Cast<ADynamicActor>(CurrentFloor.HitResult.GetActor()))
    {
        return;
    }
    Super::ApplyDownwardForce(DeltaSeconds);
}

void UCharacterControllerMovementComponent::ApplyImpactPhysicsForces(
    const FHitResult& Impact,
    const FVector& ImpactAcceleration,
    const FVector& ImpactVelocity)
{
    if (ADynamicActor* DynActor = Cast<ADynamicActor>(Impact.GetActor()); IsValid(DynActor))
    {
        if (!bEnablePhysicsInteraction)
        {
            return;
        }
        UPrimitiveComponent* ImpactComp = Impact.GetComponent();
        if (!IsValid(ImpactComp) || !ImpactComp->IsSimulatingPhysics())
        {
            return;
        }

        // Standing, landing, or walking on top of a dynamic entity must never kick it sideways or down.
        const float WalkableTopThreshold = FMath::Max(0.55f, GetWalkableFloorZ());
        if (Impact.ImpactNormal.Z >= WalkableTopThreshold
            || (CurrentFloor.IsWalkableFloor() && CurrentFloor.HitResult.GetActor() == DynActor))
        {
            return;
        }

        // Compute a smooth, velocity-matched horizontal push target scaled by mass ratio so the
        // entity glides continuously in front of the player instead of pulsing from discrete kicks.
        const FVector PushDir = (-Impact.ImpactNormal).GetSafeNormal2D();
        if (PushDir.IsNearlyZero())
        {
            return;
        }
        const double ApproachSpeed = FMath::Max(0.0, FVector::DotProduct(ImpactVelocity, PushDir));
        if (ApproachSpeed <= 2.0)
        {
            return;
        }
        const float CharMass = FMath::Clamp(Mass, 30.0f, 150.0f);
        const float BodyMass = FMath::Max(0.25f, ImpactComp->GetMass());
        const float MassScale = FMath::Clamp(CharMass / (CharMass + BodyMass), 0.15f, 0.90f);
        const double TargetSpeed = FMath::Clamp(ApproachSpeed * static_cast<double>(MassScale), 0.0, 260.0);
        DynActor->QueuePlayerInteractionPush(PushDir * TargetSpeed, Impact.ImpactPoint);
        return;
    }

    Super::ApplyImpactPhysicsForces(Impact, ImpactAcceleration, ImpactVelocity);
}

void UCharacterControllerMovementComponent::ApplyRepulsionForce(float DeltaSeconds)
{
    // When Chaos Async Physics Tick is enabled, skip stock Game-Thread repulsion impulses on
    // ADynamicActor bodies because ApplyImpactPhysicsForces already routes bounded pushes to AsyncPhysicsTickActor.
    const UPhysicsSettings* PhysSettings = UPhysicsSettings::Get();
    if (PhysSettings && PhysSettings->bTickPhysicsAsync)
    {
        if (UpdatedPrimitive && UpdatedPrimitive->GetOverlapInfos().Num() > 0)
        {
            bool bOnlyDynamicActors = true;
            for (const FOverlapInfo& Overlap : UpdatedPrimitive->GetOverlapInfos())
            {
                const UPrimitiveComponent* OtherComp = Overlap.OverlapInfo.GetComponent();
                if (IsValid(OtherComp) && OtherComp->IsSimulatingPhysics() && !Cast<ADynamicActor>(OtherComp->GetOwner()))
                {
                    bOnlyDynamicActors = false;
                    break;
                }
            }
            if (bOnlyDynamicActors)
            {
                return;
            }
        }
    }

    Super::ApplyRepulsionForce(DeltaSeconds);
}
