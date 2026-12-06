// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#include "Character/CharacterControllerMovementComponent.h"
#include "GameFramework/PhysicsVolume.h"
#include "Character/CharacterComponent.h"
#include "Character/SwimmingSurfaceMath.h"
#include "GameFramework/Character.h"
#include "Components/CapsuleComponent.h"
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
        // Keep surface freestyle strictly planar on the water surface: never rise above
        // the waterline and never sink downward while held at the surface.
        Acceleration.Z = 0.0f;
        Velocity.Z = 0.0f;
    }
    if (State && !State->IsSwimmingSurfaceHeld() && IsValid(UpdatedComponent) && IsValid(CharacterOwner))
    {
        const FVector GravityUp = -GetGravityDirection();
        const float AccelDotUp = static_cast<float>(FVector::DotProduct(Acceleration, GravityUp));
        if (AccelDotUp < -KINDA_SMALL_NUMBER && Acceleration.SizeSquared() > KINDA_SMALL_NUMBER)
        {
            const UCapsuleComponent* Capsule = CharacterOwner->GetCapsuleComponent();
            const float HalfH = IsValid(Capsule) ? Capsule->GetScaledCapsuleHalfHeight() : 88.0f;
            const float CapR = IsValid(Capsule) ? Capsule->GetScaledCapsuleRadius() : 34.0f;
            FHitResult FloorHit;
            FCollisionQueryParams FloorQuery(SCENE_QUERY_STAT(SwimFloorSlide), false, CharacterOwner);
            const FVector Start = UpdatedComponent->GetComponentLocation();
            const FVector End = Start - GravityUp * (HalfH + 14.0f);
            if (UWorld* MoveWorld = GetWorld(); IsValid(MoveWorld)
                && MoveWorld->SweepSingleByChannel(
                    FloorHit, Start, End, UpdatedComponent->GetComponentQuat(),
                    UpdatedComponent->GetCollisionObjectType(),
                    FCollisionShape::MakeSphere(FMath::Max(8.0f, CapR * 0.75f)), FloorQuery)
                && FloorHit.bBlockingHit
                && FVector::DotProduct(FloorHit.ImpactNormal, GravityUp) >= 0.60f
                && FVector::DotProduct(Acceleration, FloorHit.ImpactNormal) < 0.0f)
            {
                const float AccelMag = Acceleration.Size();
                FVector SlideDir = FVector::VectorPlaneProject(Acceleration, FloorHit.ImpactNormal).GetSafeNormal();
                if (SlideDir.IsNearlyZero())
                {
                    SlideDir = FVector::VectorPlaneProject(CharacterOwner->GetActorForwardVector(), FloorHit.ImpactNormal).GetSafeNormal();
                }
                if (!SlideDir.IsNearlyZero())
                {
                    Acceleration = SlideDir * AccelMag;
                }
                const double VelIntoFloor = FVector::DotProduct(Velocity, FloorHit.ImpactNormal);
                if (VelIntoFloor < 0.0)
                {
                    Velocity -= FloorHit.ImpactNormal * VelIntoFloor;
                }
            }
        }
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
        if (SurfaceDeltaZ < 0.0f && Velocity.Z > 0.0f)
        {
            Velocity.Z = 0.0f;
        }
        else if (State->IsSwimmingSurfaceHeld() && Velocity.Z < 0.0f)
        {
            Velocity.Z = 0.0f;
        }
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
    // Avoid swept zero-translation micro-adjustments on floating-point noise that cause visible movement jitter.
    if (!Current.Equals(Target, 1.e-4)) MoveUpdatedComponent(FVector::ZeroVector, Target, false);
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

    if (MovementMode == MOVE_Swimming)
    {
        // Water applies substantially stronger rotational drag than air/ground movement.
        constexpr float WaterRotationalDragScale = 0.36f;
        const FRotator SavedRotationRate = RotationRate;
        RotationRate = SavedRotationRate * WaterRotationalDragScale;
        Super::PhysicsRotation(DeltaTime);
        RotationRate = SavedRotationRate;
    }
    else
    {
        Super::PhysicsRotation(DeltaTime);
    }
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
        const float CharMass = FMath::Clamp(Mass, 1.0f, 10000.0f);
        const float Strength = FMath::Clamp(PushStrengthMultiplier, 0.0f, 100.0f);
        if (Strength <= KINDA_SMALL_NUMBER)
        {
            return;
        }
        const float BodyMass = FMath::Max(0.25f, ImpactComp->GetMass());
        const float EffectivePushMass = CharMass * Strength;
        const float MassStrengthScale = FMath::Clamp(EffectivePushMass / (EffectivePushMass + BodyMass), 0.05f, 0.96f);
        const double SpeedBoost = static_cast<double>(FMath::Clamp(FMath::Sqrt(Strength), 0.1f, 4.0f));
        const double MaxPushSpeed = 260.0 * static_cast<double>(FMath::Clamp(Strength, 0.1f, 10.0f));
        const double TargetSpeed = FMath::Clamp(ApproachSpeed * static_cast<double>(MassStrengthScale) * SpeedBoost, 0.0, MaxPushSpeed);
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

bool UCharacterControllerMovementComponent::DetectSteepWedgeSupport(const FVector& CapsuleLocation, FHitResult& OutSupportHit) const
{
    if (!HasValidData() || !IsValid(CharacterOwner) || !UpdatedComponent)
    {
        return false;
    }
    const UCapsuleComponent* Capsule = CharacterOwner->GetCapsuleComponent();
    UWorld* World = GetWorld();
    if (!IsValid(Capsule) || !IsValid(World))
    {
        return false;
    }

    const FVector GravityUp = -GetGravityDirection();
    const float Radius = FMath::Max(1.0f, Capsule->GetScaledCapsuleRadius() * 0.98f);
    const float HalfHeight = FMath::Max(Radius, Capsule->GetScaledCapsuleHalfHeight());
    const FQuat CapsuleQuat = UpdatedComponent->GetComponentQuat();
    const FCollisionShape CapsuleShape = FCollisionShape::MakeCapsule(Radius, HalfHeight);

    FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(SteepWedgeGroundCheck), false, CharacterOwner);
    FCollisionResponseParams ResponseParam;
    InitCollisionParams(QueryParams, ResponseParam);
    const ECollisionChannel Channel = UpdatedComponent->GetCollisionObjectType();

    // 1. Short downward sweep along gravity to detect a non-walkable steep contact plane.
    FHitResult FirstHit;
    const FVector DownEnd = CapsuleLocation - GravityUp * (MAX_FLOOR_DIST + 5.0f);
    if (!World->SweepSingleByChannel(FirstHit, CapsuleLocation, DownEnd, CapsuleQuat, Channel, CapsuleShape, QueryParams, ResponseParam)
        || !FirstHit.bBlockingHit)
    {
        return false;
    }

    const float FirstUpDot = static_cast<float>(FVector::DotProduct(FirstHit.ImpactNormal, GravityUp));
    if (FirstUpDot <= 0.02f || FirstUpDot >= GetWalkableFloorZ())
    {
        return false;
    }

    // 2. Sweep along the downslope slide tangent of the first plane to confirm a second intersecting
    //    plane blocks further descent (a V-wedge / valley where the character cannot fall further).
    const FVector SlideDir = FVector::VectorPlaneProject(-GravityUp, FirstHit.ImpactNormal).GetSafeNormal();
    if (SlideDir.IsNearlyZero())
    {
        return false;
    }

    FHitResult SecondHit;
    const FVector SlideEnd = CapsuleLocation + SlideDir * 7.0f;
    if (!World->SweepSingleByChannel(SecondHit, CapsuleLocation, SlideEnd, CapsuleQuat, Channel, CapsuleShape, QueryParams, ResponseParam)
        || !SecondHit.bBlockingHit)
    {
        return false;
    }

    const float OpposeDot = static_cast<float>(FVector::DotProduct(SecondHit.ImpactNormal, SlideDir));
    if (OpposeDot >= -0.15f)
    {
        return false;
    }

    OutSupportHit = FirstHit;
    OutSupportHit.ImpactNormal = GravityUp;
    OutSupportHit.Normal = GravityUp;
    return true;
}

void UCharacterControllerMovementComponent::OnMovementModeChanged(EMovementMode PreviousMovementMode, uint8 PreviousCustomMode)
{
    if (MovementMode != MOVE_Walking)
    {
        bStandingInSteepWedge = false;
    }
    if (MovementMode != MOVE_Falling)
    {
        SteepWedgeStuckTime = 0.0f;
    }
    Super::OnMovementModeChanged(PreviousMovementMode, PreviousCustomMode);
}

void UCharacterControllerMovementComponent::PhysFalling(float DeltaTime, int32 Iterations)
{
    const FVector BeforeLoc = UpdatedComponent ? UpdatedComponent->GetComponentLocation() : FVector::ZeroVector;
    Super::PhysFalling(DeltaTime, Iterations);

    if (MovementMode != MOVE_Falling || !HasValidData() || !UpdatedComponent || DeltaTime <= UE_SMALL_NUMBER)
    {
        SteepWedgeStuckTime = 0.0f;
        return;
    }

    const UCharacterComponent* State = GetCachedCharacterState();
    if (State && (State->IsRagdollTransitionInProgress() || State->IsStreamingMovementSuspended()))
    {
        SteepWedgeStuckTime = 0.0f;
        return;
    }

    const FVector GravityUp = -GetGravityDirection();
    const float VertVel = static_cast<float>(FVector::DotProduct(Velocity, GravityUp));
    const float VertDelta = static_cast<float>(FVector::DotProduct(UpdatedComponent->GetComponentLocation() - BeforeLoc, GravityUp));

    // When trapped at the intersection of two non-walkable steep planes and no longer descending,
    // treat the stable V-wedge support as walkable ground so the character can stand, walk, and jump cleanly.
    if (FMath::Abs(VertVel) < 20.0f && VertDelta > -1.5f)
    {
        FHitResult WedgeHit;
        if (DetectSteepWedgeSupport(UpdatedComponent->GetComponentLocation(), WedgeHit))
        {
            SteepWedgeStuckTime += DeltaTime;
            if (SteepWedgeStuckTime >= 0.08f)
            {
                SteepWedgeStuckTime = 0.0f;
                bStandingInSteepWedge = true;
                Velocity -= GravityUp * FVector::DotProduct(Velocity, GravityUp);
                CurrentFloor.SetFromSweep(WedgeHit, FMath::Max(0.0f, WedgeHit.Distance), true);
                CurrentFloor.bWalkableFloor = true;
                ProcessLanded(WedgeHit, 0.0f, Iterations);
            }
            return;
        }
    }

    SteepWedgeStuckTime = 0.0f;
}

void UCharacterControllerMovementComponent::FindFloor(
    const FVector& CapsuleLocation,
    FFindFloorResult& OutFloorResult,
    bool bCanUseCachedLocation,
    const FHitResult* DownwardSweepResult) const
{
    Super::FindFloor(CapsuleLocation, OutFloorResult, bCanUseCachedLocation, DownwardSweepResult);

    if (!OutFloorResult.IsWalkableFloor() && (bStandingInSteepWedge || MovementMode == MOVE_Walking))
    {
        FHitResult WedgeHit;
        if (DetectSteepWedgeSupport(CapsuleLocation, WedgeHit))
        {
            OutFloorResult.SetFromSweep(WedgeHit, FMath::Max(0.0f, WedgeHit.Distance), true);
            OutFloorResult.bWalkableFloor = true;
        }
    }
}
