// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file VehicleSubSystem.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks and Chaos PT callbacks receive detached native data only.
 */

#include "Vehicle/VehicleSubSystem.h"

#include "Async/ParallelFor.h"
#include "Chaos/PhysicsObjectInternalInterface.h"
#include "Chaos/SimCallbackObject.h"
#include "Engine/World.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "Subsystems/SubsystemCollection.h"
#include "System/GameUpdateSubSystem.h"
#include "Vehicle/V3DVehicleSuspensionPolicy.h"
#include "Vehicle/VehiclePawn.h"

struct FVehicleChaosSimInput : public Chaos::FSimCallbackInput
{
    TArray<AVehiclePawn::FVehicleAsyncStepSnapshot> Vehicles;
    bool bHasSnapshotUpdate = false;

    void Reset()
    {
        Vehicles.Reset();
        bHasSnapshotUpdate = false;
    }
};

struct FVehicleChaosSimOutput : public Chaos::FSimCallbackOutput
{
    void Reset() {}
};

/**
 * Runs closed-loop vehicle suspension, anti-roll, tire, attitude, and yaw forces directly on the
 * Chaos Physics Thread (once per fixed PT substep using live particle X/R/V/W). This eliminates
 * the 1-2+ frame transport lag and 0x/1x/2x GT->PT force pulse train that caused async jitter.
 */
class FVehicleChaosSimCallback : public Chaos::TSimCallbackObject<
    FVehicleChaosSimInput,
    FVehicleChaosSimOutput,
    Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::PhysicsObjectUnregister>
{
public:
    virtual void OnPhysicsObjectUnregistered_Internal(Chaos::FConstPhysicsObjectHandle Object) override
    {
        if (!Object)
        {
            return;
        }
        ActiveSnapshots.RemoveAllSwap([Object](const AVehiclePawn::FVehicleAsyncStepSnapshot& Snap)
        {
            return Snap.PhysicsObject == Object;
        }, EAllowShrinking::No);
    }

    virtual void OnPreSimulate_Internal() override
    {
        if (const FVehicleChaosSimInput* AsyncInput = GetConsumerInput_Internal())
        {
            if (AsyncInput->bHasSnapshotUpdate)
            {
                // Reuse existing PT array capacity to avoid per-frame heap allocations on the physics thread.
                ActiveSnapshots.Reset();
                ActiveSnapshots.Append(AsyncInput->Vehicles);
            }
        }

        if (ActiveSnapshots.IsEmpty())
        {
            return;
        }

        const float RawDt = static_cast<float>(GetDeltaTime_Internal());
        const float SimDt = FMath::IsFinite(RawDt) ? FMath::Clamp(RawDt, 0.001f, 0.1f) : (1.0f / 60.0f);

        Chaos::FWritePhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetWrite();

        for (const AVehiclePawn::FVehicleAsyncStepSnapshot& Snap : ActiveSnapshots)
        {
            if (!Snap.bValid || !Snap.PhysicsObject)
            {
                continue;
            }

            Chaos::FPBDRigidParticleHandle* Handle = Interface.GetRigidParticle(Snap.PhysicsObject);
            if (!Handle || Handle->ObjectState() != Chaos::EObjectStateType::Dynamic)
            {
                continue;
            }

            const FVector X = Handle->GetX();
            const FQuat R = Handle->GetR();
            const FVector V = Handle->GetV();
            const FVector W = Handle->GetW();
            if (X.ContainsNaN() || R.ContainsNaN() || V.ContainsNaN() || W.ContainsNaN())
            {
                continue;
            }

            const FVector WorldCoM = X + R.RotateVector(Handle->CenterOfMass());
            const FVector Up = R.GetAxisZ().GetSafeNormal();
            const FVector Forward = R.GetAxisX().GetSafeNormal();
            const FVector Right = R.GetAxisY().GetSafeNormal();
            const FVector GravityUp = Snap.GravityUp.GetSafeNormal();
            if (Up.IsNearlyZero() || Forward.IsNearlyZero() || Right.IsNearlyZero() || GravityUp.IsNearlyZero())
            {
                continue;
            }

            FVector TotalForce = Snap.ExtraWorldForce.ContainsNaN() ? FVector::ZeroVector : Snap.ExtraWorldForce;
            FVector TotalTorque = Snap.ExtraWorldTorque.ContainsNaN() ? FVector::ZeroVector : Snap.ExtraWorldTorque;

            auto AccumulateForceAtLocation = [&TotalForce, &TotalTorque, &WorldCoM](const FVector& Force, const FVector& Location)
            {
                if (Force.ContainsNaN() || Location.ContainsNaN() || Force.IsNearlyZero(1.0f))
                {
                    return;
                }
                const FVector Clamped = Force.GetClampedToMaxSize(1.0e9);
                TotalForce += Clamped;
                TotalTorque += FVector::CrossProduct(Location - WorldCoM, Clamped);
            };

            const float SafeMass = FMath::Max(10.0f, Snap.VehicleMassKg);
            const float MassScale = FMath::Max(0.01f, Snap.MassScale);
            const int32 NumWheels = FMath::Max(1, Snap.Wheels.Num());
            const float WheelSprungMass = SafeMass / static_cast<float>(NumWheels);

            struct FLiveWheel
            {
                FVector MountWorld = FVector::ZeroVector;
                FVector ContactWorld = FVector::ZeroVector;
                FVector WheelForward = FVector::ForwardVector;
                FVector WheelRight = FVector::RightVector;
                FVector LocalOffset = FVector::ZeroVector;
                float Compression = 0.0f;
                float NormalForce = 0.0f;
                float ForwardSpeed = 0.0f;
                float LateralSpeed = 0.0f;
                bool bGrounded = false;
                bool bFront = false;
                bool bRightSide = false;
            };

            TArray<FLiveWheel, TInlineAllocator<8>> LiveWheels;
            LiveWheels.Reserve(Snap.Wheels.Num());

            int32 GroundedWheels = 0;
            int32 GroundedFrontWheels = 0;
            int32 GroundedRearWheels = 0;

            for (const AVehiclePawn::FVehicleAsyncWheelSnapshot& Wheel : Snap.Wheels)
            {
                FLiveWheel& LW = LiveWheels.AddDefaulted_GetRef();
                LW.LocalOffset = Wheel.LocalOffset;
                LW.bFront = Wheel.bFront;
                LW.bRightSide = Wheel.bRightSide;

                if (!Wheel.bHasContact)
                {
                    continue;
                }

                const FVector HitNormal = Wheel.ImpactNormal.GetSafeNormal();
                if (HitNormal.IsNearlyZero())
                {
                    continue;
                }

                const FVector MountWorld = X + R.RotateVector(Wheel.LocalOffset);
                // Re-project wheel mount distance onto the traced road plane using live PT (X, R).
                const float PlaneDistAlongUp = static_cast<float>(FVector::DotProduct(MountWorld - Wheel.ImpactPoint, Up));
                const float UnclampedSpringLength = PlaneDistAlongUp - Wheel.WheelRadius;
                if (UnclampedSpringLength > Wheel.MaxSpringLength + 2.0f)
                {
                    continue;
                }

                const float ClampedSpringLength = FMath::Clamp(UnclampedSpringLength, Wheel.MinSpringLength, Wheel.MaxSpringLength);
                const float Compression = FMath::Max(0.0f, Wheel.MaxSpringLength - ClampedSpringLength);
                const float DeepCompressionAlpha = FMath::Clamp(
                    (Wheel.TargetRideSpringLength - ClampedSpringLength) / FMath::Max(1.0f, Wheel.TargetRideSpringLength - Wheel.MinSpringLength),
                    0.0f,
                    1.0f);
                const float BottomOutDepth = V3DVehicleSuspensionPolicy::BottomOutDepth(Wheel.MinSpringLength, UnclampedSpringLength);

                const FVector MountVel = V + FVector::CrossProduct(W, MountWorld - WorldCoM) - Wheel.GroundVelocity;
                const float SlopeAmount = FMath::Clamp(1.0f - static_cast<float>(FVector::DotProduct(HitNormal, GravityUp)), 0.0f, 1.0f);
                const float UpBlend = FMath::Lerp(0.42f, 0.24f, SlopeAmount);
                const FVector SuspensionAxis = FMath::Lerp(HitNormal, Up, UpBlend).GetSafeNormal();
                const float CompressionVelocity = -static_cast<float>(FVector::DotProduct(MountVel, SuspensionAxis));

                const float ProgressiveMult = FMath::Lerp(1.0f, 1.35f, DeepCompressionAlpha);
                float SpringForce = Compression * Wheel.EffectiveSpringRate * ProgressiveMult * Wheel.SlopeSupportMultiplier;
                float SpringRate = Wheel.EffectiveSpringRate * ProgressiveMult * Wheel.SlopeSupportMultiplier;
                float Damping = Wheel.EffectiveDamping;

                if (BottomOutDepth > KINDA_SMALL_NUMBER && Wheel.GroundContactGuardStrength > 0.0f)
                {
                    const float GuardLinear = FMath::Min(
                        BottomOutDepth * Wheel.GroundContactGuardStrength * MassScale,
                        FMath::Max(0.0f, Wheel.GroundContactGuardForceLimit));
                    SpringForce += GuardLinear;
                    SpringRate += Wheel.GroundContactGuardStrength * MassScale;
                    Damping += FMath::Max(0.0f, Wheel.GroundContactGuardDamping) * MassScale;
                }

                if (ClampedSpringLength < Wheel.BumpStopStartLength)
                {
                    const float BumpAlpha = FMath::Clamp(
                        (Wheel.BumpStopStartLength - ClampedSpringLength) / FMath::Max(1.0f, Wheel.BumpStopStartLength),
                        0.0f,
                        1.0f);
                    const float BumpRate = FMath::Max(0.0f, Wheel.SuspensionStrength) * MassScale * FMath::Lerp(0.32f, 0.62f, DeepCompressionAlpha);
                    SpringForce += BumpAlpha * BumpAlpha * Wheel.RequiredSupportForce * 1.05f
                        + (Wheel.BumpStopStartLength - ClampedSpringLength) * BumpRate;
                    SpringRate += BumpRate + 2.0f * BumpAlpha * Wheel.RequiredSupportForce * 1.05f / FMath::Max(1.0f, Wheel.BumpStopStartLength);
                    Damping += FMath::Max(0.0f, Wheel.SuspensionDamping) * MassScale * 0.24f * BumpAlpha;
                }

                const float SupportForce = FMath::Clamp(
                    V3DVehicleSuspensionPolicy::StableSupportForce(
                        Wheel.RequiredSupportForce * Wheel.SlopeSupportMultiplier,
                        SpringForce,
                        CompressionVelocity,
                        SpringRate,
                        Damping,
                        WheelSprungMass,
                        SimDt) * Wheel.SuspensionForceScale,
                    0.0f,
                    FMath::Max(1.0f, Wheel.SuspensionForceLimit));

                const FVector ContactWorld = MountWorld - Up * (ClampedSpringLength + Wheel.WheelRadius);
                const FVector SuspensionForceLocation = FMath::Lerp(ContactWorld, MountWorld, 0.34f);
                if (SupportForce > KINDA_SMALL_NUMBER)
                {
                    AccumulateForceAtLocation(SuspensionAxis * SupportForce, SuspensionForceLocation);
                }

                const FQuat SteerQuat(Up, Wheel.SteerAngleRad);
                FVector WheelForward = FVector::VectorPlaneProject(SteerQuat.RotateVector(Forward), HitNormal).GetSafeNormal();
                if (WheelForward.IsNearlyZero())
                {
                    WheelForward = SteerQuat.RotateVector(Forward).GetSafeNormal();
                }
                FVector WheelRight = FVector::CrossProduct(HitNormal, WheelForward).GetSafeNormal();
                if (WheelRight.IsNearlyZero())
                {
                    WheelRight = FVector::CrossProduct(Up, WheelForward).GetSafeNormal();
                }

                const FVector ContactVel = V + FVector::CrossProduct(W, ContactWorld - WorldCoM) - Wheel.GroundVelocity;
                LW.MountWorld = MountWorld;
                LW.ContactWorld = ContactWorld;
                LW.WheelForward = WheelForward;
                LW.WheelRight = WheelRight;
                LW.Compression = Compression;
                LW.NormalForce = SupportForce;
                LW.ForwardSpeed = static_cast<float>(FVector::DotProduct(ContactVel, WheelForward));
                LW.LateralSpeed = static_cast<float>(FVector::DotProduct(ContactVel, WheelRight));
                LW.bGrounded = true;

                ++GroundedWheels;
                if (LW.bFront) ++GroundedFrontWheels; else ++GroundedRearWheels;
            }

            // 1. Damped, inertia-bounded Anti-Roll Bar per axle
            const float EstRollInertia = (SafeMass / 3.0f) * (Snap.BodyExtent.Y * Snap.BodyExtent.Y + Snap.BodyExtent.Z * Snap.BodyExtent.Z);
            const float RollRate = static_cast<float>(FVector::DotProduct(W, Forward));
            auto ApplyAntiRollPT = [&](const bool bFrontAxle)
            {
                const FLiveWheel* LeftW = nullptr;
                const FLiveWheel* RightW = nullptr;
                for (const FLiveWheel& LW : LiveWheels)
                {
                    if (!LW.bGrounded || LW.bFront != bFrontAxle) continue;
                    if (LW.bRightSide) RightW = &LW; else LeftW = &LW;
                }
                if (!LeftW || !RightW) return;
                const float CompDiff = RightW->Compression - LeftW->Compression;
                const float TrackWidth = FMath::Max(40.0f, static_cast<float>((RightW->LocalOffset - LeftW->LocalOffset).Size2D()));
                const float AntiRollForce = V3DVehicleSuspensionPolicy::DampedAntiRollForce(
                    CompDiff,
                    RollRate,
                    TrackWidth,
                    Snap.AntiRollBarStiffness,
                    MassScale,
                    Snap.MaxAntiRollForce * MassScale,
                    EstRollInertia,
                    SimDt);
                if (!FMath::IsNearlyZero(AntiRollForce, 1.0f))
                {
                    const FVector AntiRollAxis = FMath::Lerp(GravityUp, Up, 0.35f).GetSafeNormal();
                    AccumulateForceAtLocation(AntiRollAxis * AntiRollForce, RightW->MountWorld);
                    AccumulateForceAtLocation(-AntiRollAxis * AntiRollForce, LeftW->MountWorld);
                }
            };
            ApplyAntiRollPT(true);
            ApplyAntiRollPT(false);

            // 2. Longitudinal & Pacejka Lateral Tire Forces (smooth zero-crossing + non-reversing caps)
            if (GroundedWheels > 0)
            {
                const float BodyForwardSpeed = static_cast<float>(FVector::DotProduct(V, Forward));
                const float AbsBodyForwardSpeed = FMath::Abs(BodyForwardSpeed);
                const float AbsThrottle = FMath::Abs(Snap.SmoothedThrottleInput);
                const float SpeedLimitAlpha = FMath::Clamp((AbsBodyForwardSpeed - Snap.MaxSpeedForward * 0.96f) / FMath::Max(1.0f, Snap.MaxSpeedForward * 0.04f), 0.0f, 1.0f);
                const bool bAccelTowardLimit = !FMath::IsNearlyZero(Snap.SmoothedThrottleInput, 0.01f) && FMath::Sign(Snap.SmoothedThrottleInput) == FMath::Sign(BodyForwardSpeed);
                const float SpeedLimiter = bAccelTowardLimit ? (1.0f - SpeedLimitAlpha) : 1.0f;
                const float FrontShare = FMath::Clamp(Snap.DrivenFrontTorqueShare, 0.0f, 1.0f);
                const float RearShare = 1.0f - FrontShare;

                for (const FLiveWheel& LW : LiveWheels)
                {
                    if (!LW.bGrounded || LW.NormalForce <= KINDA_SMALL_NUMBER) continue;
                    const float TireNormalLoad = LW.NormalForce;
                    const float AxleDriveShare = LW.bFront ? FrontShare : RearShare;
                    const int32 GroundedAxleCount = FMath::Max(1, LW.bFront ? GroundedFrontWheels : GroundedRearWheels);
                    const bool bThrottleIsBrake = (AbsThrottle > 0.05f) && (FMath::Abs(LW.ForwardSpeed) > 40.0f)
                        && (FMath::Sign(Snap.SmoothedThrottleInput) != FMath::Sign(LW.ForwardSpeed));
                    const bool bRearHandbrakeWheel = Snap.bHandbrakeInput && !LW.bFront;

                    float LongDemand = 0.0f;
                    if (bRearHandbrakeWheel)
                    {
                        LongDemand = -V3DVehicleSuspensionPolicy::SmoothLowSpeedSign(LW.ForwardSpeed, 30.0f)
                            * Snap.BrakeForce * 0.72f * MassScale / static_cast<float>(FMath::Max(1, GroundedRearWheels));
                    }
                    else if (bThrottleIsBrake)
                    {
                        LongDemand = -FMath::Sign(LW.ForwardSpeed) * Snap.BrakeForce * MassScale * AbsThrottle / static_cast<float>(GroundedWheels);
                    }
                    else if (AbsThrottle > 0.02f)
                    {
                        const float ProgressiveThrottle = FMath::Sign(Snap.SmoothedThrottleInput) * FMath::Pow(AbsThrottle, 1.35f);
                        const float BaseDrive = (Snap.SmoothedThrottleInput >= 0.0f ? Snap.EngineForce * Snap.GearTorqueMultiplier : Snap.ReverseForce) * MassScale;
                        LongDemand = ProgressiveThrottle * BaseDrive * AxleDriveShare * SpeedLimiter / static_cast<float>(GroundedAxleCount);
                    }
                    else if (FMath::Abs(LW.ForwardSpeed) > 1.0f)
                    {
                        LongDemand = -V3DVehicleSuspensionPolicy::SmoothLowSpeedSign(LW.ForwardSpeed, 35.0f)
                            * Snap.EngineBrakingForce * MassScale / static_cast<float>(GroundedWheels);
                    }

                    if (FMath::Abs(LW.ForwardSpeed) > 1.0f && Snap.RollingResistance > 0.0f)
                    {
                        LongDemand += -V3DVehicleSuspensionPolicy::SmoothLowSpeedSign(LW.ForwardSpeed, 25.0f)
                            * TireNormalLoad * Snap.RollingResistance;
                    }

                    if (!bThrottleIsBrake && AbsThrottle <= 0.02f)
                    {
                        const float MaxPassiveLong = V3DVehicleSuspensionPolicy::NonReversingForceCap(WheelSprungMass, FMath::Abs(LW.ForwardSpeed), SimDt, 0.55f);
                        LongDemand = FMath::Clamp(LongDemand, -MaxPassiveLong, MaxPassiveLong);
                    }

                    const float UphillAmount = FMath::Clamp(static_cast<float>(FVector::DotProduct(LW.WheelForward, GravityUp)) * FMath::Sign(Snap.SmoothedThrottleInput), 0.0f, 0.40f);
                    const float SlopeAssist = FMath::Clamp(UphillAmount / 0.20f, 0.0f, 1.0f);
                    const float LongLimit = FMath::Max(1.0f, TireNormalLoad * Snap.TireLongitudinalFriction * FMath::Lerp(1.0f, 1.28f, SlopeAssist));
                    float LongForce = FMath::Clamp(LongDemand, -LongLimit, LongLimit);

                    const float SteeringReserveActivity = FMath::Clamp(FMath::Abs(Snap.SmoothedSteeringInput), 0.0f, 1.0f) * FMath::Lerp(0.25f, 1.0f, Snap.HighSpeedGripAlpha);
                    const float AxleReserveScale = LW.bFront ? 1.0f : 0.72f;
                    const float LatReserve = FMath::Clamp(Snap.SteeringLateralGripReserve * FMath::Lerp(1.0f, Snap.HighSpeedSteeringAuthority, Snap.HighSpeedGripAlpha) * SteeringReserveActivity * AxleReserveScale, 0.0f, 0.90f);
                    const float SteerLongLimit = LongLimit * FMath::Sqrt(FMath::Max(0.0f, 1.0f - LatReserve * LatReserve));
                    LongForce = FMath::Clamp(LongForce, -SteerLongLimit, SteerLongLimit);

                    // Speed-adaptive slip reference prevents low-speed steering angles from being diluted by a 200 cm/s floor.
                    const float LowSpeedSlipFloor = FMath::Lerp(
                        FMath::Min(65.0f, Snap.TireSlipReferenceSpeed),
                        Snap.TireSlipReferenceSpeed,
                        FMath::Clamp(AbsBodyForwardSpeed / 500.0f, 0.0f, 1.0f));
                    const float SlipRefSpeed = FMath::Max(1.0f, LowSpeedSlipFloor + FMath::Abs(LW.ForwardSpeed) * 0.04f);
                    const float EffLongSpeed = FMath::Max(SlipRefSpeed, FMath::Abs(LW.ForwardSpeed));
                    const float SlipAngle = FMath::Atan2(LW.LateralSpeed, EffLongSpeed);
                    const float HandbrakeLatScale = Snap.bHandbrakeInput ? (LW.bFront ? 1.05f : 0.30f) : 1.0f;
                    const float SteerGripMult = (LW.bFront ? FMath::Max(0.1f, Snap.FrontSteeringGripMultiplier) : FMath::Max(0.1f, Snap.RearSteeringGripMultiplier)) * HandbrakeLatScale;
                    const float SteerAct = FMath::Clamp(FMath::Abs(Snap.SmoothedSteeringInput), 0.0f, 1.0f);
                    const float EffFrontBoost = FMath::Clamp(1.0f + (FMath::Clamp(Snap.HighSpeedFrontGripBoost, 1.0f, 2.0f) - 1.0f) * Snap.HighSpeedSteeringAuthority, 1.0f, 2.0f);
                    const float FrontBoost = LW.bFront ? FMath::Lerp(1.0f, EffFrontBoost, Snap.HighSpeedGripAlpha * SteerAct) : 1.0f;
                    const float CornerStiff = FMath::Max(0.1f, Snap.TireCorneringStiffness) * FMath::Max(0.1f, Snap.LateralGrip) * SteerGripMult * FrontBoost;
                    const float LatCapBoost = LW.bFront ? FMath::Lerp(1.0f, FrontBoost, 0.45f) : 1.0f;
                    const float LatLimitBase = FMath::Min(TireNormalLoad * Snap.TireLateralFriction * SteerGripMult, Snap.MaxLateralGripForce * MassScale)
                        * Snap.SpeedLateralGripScale * LatCapBoost;
                    const float LongUsage = FMath::Clamp(FMath::Abs(LongForce) / LongLimit, 0.0f, 1.0f);
                    const float LatLimit = LatLimitBase * FMath::Sqrt(FMath::Max(0.0f, 1.0f - LongUsage * LongUsage));
                    constexpr float PacejkaC = 1.35f;
                    const float PacejkaB = CornerStiff / FMath::Max(0.5f, PacejkaC * Snap.TireLateralFriction);
                    const float PacejkaNorm = -FMath::Sin(PacejkaC * FMath::Atan(PacejkaB * SlipAngle));
                    float LatForce = FMath::Clamp(PacejkaNorm * LatLimit, -LatLimit, LatLimit) * Snap.TireLateralForceScale;

                    const float AbsLatSpeed = FMath::Abs(LW.LateralSpeed);
                    // Only soften lateral force inside a tiny 2 cm/s deadband near zero slip so cornering bite stays crisp.
                    LatForce *= FMath::Clamp(AbsLatSpeed / 2.5f, 0.0f, 1.0f);
                    const float MaxLatForce = V3DVehicleSuspensionPolicy::NonReversingForceCap(WheelSprungMass, AbsLatSpeed, SimDt, 0.85f);
                    LatForce = FMath::Clamp(LatForce, -MaxLatForce, MaxLatForce);

                    const float HeightToCoM = static_cast<float>(FVector::DotProduct(WorldCoM - LW.ContactWorld, Up));
                    const FVector CenterHeightLoc = LW.ContactWorld + Up * HeightToCoM;
                    FVector LongLoc = FMath::Lerp(LW.ContactWorld, CenterHeightLoc, FMath::Clamp(Snap.DriveForceCenterOfMassHeightBlend, 0.0f, 1.0f));
                    if (Snap.bStraightLineDrive)
                    {
                        const float LatOff = static_cast<float>(FVector::DotProduct(LongLoc - WorldCoM, LW.WheelRight));
                        LongLoc -= LW.WheelRight * LatOff;
                    }
                    const FVector LatLoc = FMath::Lerp(LW.ContactWorld, CenterHeightLoc, FMath::Clamp(Snap.LateralForceCenterOfMassHeightBlend, 0.0f, 1.0f));

                    AccumulateForceAtLocation(LW.WheelForward * LongForce, LongLoc);
                    AccumulateForceAtLocation(LW.WheelRight * LatForce, LatLoc);
                }

                // 3. Unified, inertia-bounded Pitch/Roll Attitude & Damping Torque
                const float GroundedRatio = static_cast<float>(GroundedWheels) / static_cast<float>(NumWheels);
                const float PitchRate = static_cast<float>(FVector::DotProduct(W, Right));
                const FVector PitchRollAngVel = Right * PitchRate + Forward * RollRate;
                const float EstPRInertia = (SafeMass / 3.0f) * (Snap.BodyExtent.X * Snap.BodyExtent.X + Snap.BodyExtent.Z * Snap.BodyExtent.Z);
                const float MaxPRTorque = V3DVehicleSuspensionPolicy::NonReversingTorqueCap(EstPRInertia, static_cast<float>(PitchRollAngVel.Size()), SimDt, 0.50f);

                if (Snap.bHasTargetRoadUp && Snap.TerrainAttitudeTorqueStrength > 0.0f)
                {
                    const FVector AttitudeErr = FVector::CrossProduct(Up, Snap.TargetRoadUp.GetSafeNormal());
                    const float CombinedDampGain = FMath::Max(Snap.GroundedPitchRollDampingTorque, Snap.TerrainAttitudeTorqueDamping);
                    const FVector PRDamper = (-PitchRollAngVel * CombinedDampGain * MassScale).GetClampedToMaxSize(FMath::Max(1.0f, MaxPRTorque));
                    const FVector AttTorque = (AttitudeErr * Snap.TerrainAttitudeTorqueStrength * MassScale + PRDamper)
                        .GetClampedToMaxSize(FMath::Max(1.0f, Snap.MaxTerrainAttitudeTorque * MassScale));
                    TotalTorque += AttTorque * FMath::Clamp(GroundedRatio, 0.25f, 1.0f);
                }
                else if (Snap.GroundedPitchRollDampingTorque > 0.0f)
                {
                    const float TorqueCap = FMath::Min(FMath::Max(1.0f, Snap.MaxGroundedPitchRollDampingTorque * MassScale), FMath::Max(1.0f, MaxPRTorque));
                    TotalTorque += (-PitchRollAngVel * Snap.GroundedPitchRollDampingTorque * MassScale * FMath::Clamp(GroundedRatio, 0.25f, 1.0f))
                        .GetClampedToMaxSize(TorqueCap);
                }

                // 4. Crisp Bicycle-Model Yaw Assist + Conditional ESC Yaw Damping + Lateral-to-Forward Cornering Alignment
                const float YawRate = static_cast<float>(FVector::DotProduct(W, Up));
                const float YawDirectionSign = AbsBodyForwardSpeed > 35.0f
                    ? FMath::Sign(BodyForwardSpeed)
                    : (FMath::Abs(Snap.SmoothedThrottleInput) > 0.05f ? FMath::Sign(Snap.SmoothedThrottleInput) : 1.0f);
                const float SteeringAmount = FMath::Clamp(FMath::Abs(Snap.SmoothedSteeringInput), 0.0f, 1.0f);
                const float ThrottleTurnActivity = FMath::Clamp(FMath::Abs(Snap.SmoothedThrottleInput), 0.0f, 1.0f);
                const float CoastingAlpha = 1.0f - FMath::Clamp(ThrottleTurnActivity / 0.25f, 0.0f, 1.0f);
                // Allow crisp, generous turning both under throttle and especially while coasting off-throttle.
                const float CoastingTurnActivity = FMath::Clamp((AbsBodyForwardSpeed - 12.0f) / 70.0f, 0.0f, 1.0f);
                const float EffectiveTurnActivity = FMath::Max(ThrottleTurnActivity, CoastingTurnActivity);
                const float LowSpeedAssistSpeed = FMath::Max(0.0f, Snap.LowSpeedSteeringYawAssistSpeed)
                    * FMath::Lerp(1.0f, 1.35f, CoastingAlpha) * SteeringAmount * EffectiveTurnActivity;
                const float EffectiveYawSpeed = FMath::Max(AbsBodyForwardSpeed, LowSpeedAssistSpeed);
                const float BicycleYawRate = YawDirectionSign * EffectiveYawSpeed * FMath::Tan(Snap.BaseSteeringAngleRad) / FMath::Max(80.0f, Snap.Wheelbase);
                const float CentripetalYawCap = FMath::Lerp(1150.0f, 1450.0f, CoastingAlpha) / FMath::Max(450.0f, AbsBodyForwardSpeed);
                const float HandbrakeYawBoost = Snap.bHandbrakeInput ? 1.38f : 1.0f;
                const float PhysicalYawRateLimit = FMath::Min(FMath::Max(1.0f, Snap.MaxAngularVelocityRadians), CentripetalYawCap * HandbrakeYawBoost);
                const float DesiredYawRate = FMath::Clamp(BicycleYawRate * (Snap.bHandbrakeInput ? 1.32f : 1.0f), -PhysicalYawRateLimit, PhysicalYawRateLimit);

                const float DesiredYawAbs = FMath::Abs(DesiredYawRate);
                const float YawRateAbs = FMath::Abs(YawRate);
                const float YawRateError = DesiredYawRate - YawRate;

                int32 FrontWheelCount = 0;
                for (const FLiveWheel& LW : LiveWheels)
                {
                    if (LW.bFront) ++FrontWheelCount;
                }
                const float FrontGroundedRatio = static_cast<float>(GroundedFrontWheels) / static_cast<float>(FMath::Max(1, FrontWheelCount));
                const float LowSpeedAssistAlpha = FMath::Clamp(1.0f - AbsBodyForwardSpeed / 1450.0f, 0.0f, 1.0f);
                const float HighSpeedAssistStart = FMath::Max(100.0f, Snap.HighSpeedYawAssistStartSpeed);
                const float HighSpeedAssistFullSpeed = FMath::Max(
                    HighSpeedAssistStart + 600.0f,
                    FMath::Min(FMath::Max(HighSpeedAssistStart + 1.0f, Snap.SteeringSpeedForFullAssist), HighSpeedAssistStart + 1800.0f));
                const float HighSpeedAssistRange = FMath::Max(300.0f, HighSpeedAssistFullSpeed - HighSpeedAssistStart);
                const float HighSpeedAssistAlpha = FMath::Clamp((AbsBodyForwardSpeed - HighSpeedAssistStart) / HighSpeedAssistRange, 0.0f, 1.0f);
                const float DesiredYawDirection = FMath::Sign(DesiredYawRate);
                const float DirectedCurrentYawRate = DesiredYawDirection == 0.0f ? 0.0f : (YawRate * DesiredYawDirection);
                const float UndersteerAlpha = SteeringAmount > 0.02f
                    ? FMath::Clamp((DesiredYawAbs - FMath::Max(0.0f, DirectedCurrentYawRate)) / FMath::Max(0.12f, DesiredYawAbs), 0.0f, 1.0f)
                    : 0.0f;
                const float AssistBlend = FMath::Max(LowSpeedAssistAlpha * 1.10f, HighSpeedAssistAlpha);
                const float AssistStrength = FMath::Lerp(
                    Snap.SteeringYawRateAssist,
                    FMath::Max(Snap.SteeringYawRateAssist, Snap.HighSpeedYawAssistStrength) * Snap.HighSpeedSteeringAuthority,
                    HighSpeedAssistAlpha) * FMath::Lerp(1.0f, 1.32f, CoastingAlpha);
                const float YawAssistAlpha = SteeringAmount * UndersteerAlpha * AssistBlend * FMath::Clamp(FrontGroundedRatio, 0.0f, 1.0f);
                const float YawAssistTorque = YawRateError * AssistStrength * MassScale * GroundedRatio * YawAssistAlpha;

                const float AllowedYawRate = FMath::Max(0.12f, DesiredYawAbs * FMath::Lerp(1.15f, 1.32f, CoastingAlpha) + 0.08f);
                const float OvershootAlpha = FMath::Clamp((YawRateAbs - AllowedYawRate) / FMath::Max(0.08f, AllowedYawRate), 0.0f, 1.0f);
                const float IdleYawDampingAlpha = SteeringAmount < 0.02f ? 1.25f : (SteeringAmount < 0.06f ? 0.85f : 0.0f);
                const float DampingTargetYaw = SteeringAmount > 0.06f ? DesiredYawRate : 0.0f;
                const float DampingError = DampingTargetYaw - YawRate;
                const float EstYawInertia = (SafeMass / 3.0f) * (Snap.BodyExtent.X * Snap.BodyExtent.X + Snap.BodyExtent.Y * Snap.BodyExtent.Y);
                const float MaxYawDampTorque = V3DVehicleSuspensionPolicy::NonReversingTorqueCap(EstYawInertia, FMath::Abs(DampingError), SimDt, 0.72f);
                const float RawYawDamp = DampingError * Snap.SteeringYawDamping * MassScale * GroundedRatio
                    * FMath::Max(IdleYawDampingAlpha, FMath::Max(0.28f, OvershootAlpha * 1.35f));
                const float YawDampTorque = (SteeringAmount < 0.02f && YawRateAbs < 0.03f)
                    ? 0.0f
                    : FMath::Clamp(RawYawDamp, -MaxYawDampTorque, MaxYawDampTorque);

                const float EffectiveSteeringTorqueLimit = FMath::Max(1.0f, Snap.MaxSteeringAssistTorque * MassScale
                    * FMath::Lerp(1.0f, Snap.HighSpeedSteeringAuthority, HighSpeedAssistAlpha));
                const float SteeringTotalTorque = FMath::Clamp(
                    YawAssistTorque + YawDampTorque,
                    -EffectiveSteeringTorqueLimit,
                    EffectiveSteeringTorqueLimit);
                if (!FMath::IsNearlyZero(SteeringTotalTorque, 1.0f))
                {
                    TotalTorque += Up * SteeringTotalTorque;
                }

                // Live PT traction vector alignment (GTA-style planted cornering): smoothly converts
                // sideways sliding velocity into forward arc momentum with zero GT lag.
                if (GroundedWheels >= 2)
                {
                    const FVector FlatForward = FVector::VectorPlaneProject(Forward, GravityUp).GetSafeNormal();
                    const FVector FlatRight = FVector::VectorPlaneProject(Right, GravityUp).GetSafeNormal();
                    if (!FlatForward.IsNearlyZero() && !FlatRight.IsNearlyZero())
                    {
                        const float ForwardComp = static_cast<float>(FVector::DotProduct(V, FlatForward));
                        const float SideComp = static_cast<float>(FVector::DotProduct(V, FlatRight));
                        const float PlanarSpeed = FMath::Sqrt(ForwardComp * ForwardComp + SideComp * SideComp);
                        if (PlanarSpeed > 30.0f && FMath::Abs(SideComp) > 3.0f)
                        {
                            const float HandbrakeEscScale = Snap.bHandbrakeInput ? 0.15f : 1.0f;
                            const float GripStrength = FMath::Clamp(GroundedRatio * FMath::Clamp(Snap.LateralGrip, 0.5f, 2.5f), 0.25f, 2.0f);
                            const float SideKillAlpha = FMath::Clamp((1.0f - FMath::Exp(-4.2f * GripStrength * SimDt)) * HandbrakeEscScale, 0.0f, 0.65f);
                            const float RemovedSide = SideComp * SideKillAlpha;
                            const float RedirectedForwardBoost = FMath::Abs(RemovedSide) * 0.35f * (ForwardComp >= 0.0f ? 1.0f : -1.0f);
                            const FVector EscAccel = ((-FlatRight * RemovedSide) + (FlatForward * RedirectedForwardBoost)) / FMath::Max(0.004f, SimDt);
                            TotalForce += (EscAccel * SafeMass).GetClampedToMaxSize(SafeMass * 2200.0f);
                        }
                    }
                }
            }
            else
            {
                if (Snap.AirborneAngularDampingTorque > 0.0f)
                {
                    const FVector AirDamp = (-W * Snap.AirborneAngularDampingTorque * MassScale)
                        .GetClampedToMaxSize(FMath::Max(1.0f, Snap.MaxAirborneAngularDampingTorque * MassScale));
                    TotalTorque += AirDamp;
                }
                // GTA5-style mid-air pitch/roll control & upside-down self-righting when occupied.
                if (Snap.bIsOccupied)
                {
                    const bool bUpsideDown = FVector::DotProduct(Up, GravityUp) < 0.25f && V.SizeSquared() < FMath::Square(320.0f);
                    const float RollStrength = bUpsideDown ? 420000.0f : 185000.0f;
                    TotalTorque += Forward * (Snap.SmoothedSteeringInput * RollStrength * MassScale);
                    if (!bUpsideDown)
                    {
                        TotalTorque += Right * (-Snap.SmoothedThrottleInput * 145000.0f * MassScale);
                    }
                }
            }

            if (!TotalForce.ContainsNaN() && !TotalForce.IsNearlyZero(1.0f))
            {
                Handle->AddForce(TotalForce.GetClampedToMaxSize(1.0e9), true);
            }
            if (!TotalTorque.ContainsNaN() && !TotalTorque.IsNearlyZero(1.0f))
            {
                Handle->AddTorque(TotalTorque.GetClampedToMaxSize(1.0e10), true);
            }
        }
    }

private:
    TArray<AVehiclePawn::FVehicleAsyncStepSnapshot> ActiveSnapshots;
};

namespace
{
    /** Vehicle registration and every UObject/physics read or write are game-thread-owned. */
    bool EnsureVehicleSubsystemGameThread(const TCHAR* Context)
    {
        return ensureMsgf(IsInGameThread(), TEXT("%s must run on the game thread"), Context);
    }
}

UVehicleSubSystem::UVehicleSubSystem()
{
}

UVehicleSubSystem* UVehicleSubSystem::Get(const UObject* WorldContextObject)
{
    if (!EnsureVehicleSubsystemGameThread(TEXT("UVehicleSubSystem::Get")))
    {
        return nullptr;
    }

    if (!IsValid(WorldContextObject))
    {
        return nullptr;
    }

    UWorld* World = WorldContextObject->GetWorld();
    if (!World)
    {
        return nullptr;
    }

    return World->GetSubsystem<UVehicleSubSystem>();
}

void UVehicleSubSystem::Initialize(FSubsystemCollectionBase& Collection)
{
    check(IsInGameThread());
    Super::Initialize(Collection);
    // Register lazily when the first vehicle appears. Empty worlds should not pay a callback cost.
}

void UVehicleSubSystem::Deinitialize()
{
    check(IsInGameThread());
    UnregisterChaosSimCallback();
    UnregisterGameUpdate();
    Vehicles.Empty();
    ScratchVehiclePtrs.Empty();
    ScratchControlInputs.Empty();
    ScratchControlOutputs.Empty();
    ScratchAsyncSnapshots.Empty();

    Super::Deinitialize();
}

void UVehicleSubSystem::RegisterVehicle(AVehiclePawn* VehiclePawn)
{
    if (!EnsureVehicleSubsystemGameThread(TEXT("UVehicleSubSystem::RegisterVehicle")))
    {
        return;
    }

    if (!IsValid(VehiclePawn))
    {
        return;
    }

    RegisterGameUpdate();
    CompactVehicles();
    for (const TWeakObjectPtr<AVehiclePawn>& ExistingVehicle : Vehicles)
    {
        if (ExistingVehicle.Get() == VehiclePawn)
        {
            return;
        }
    }

    Vehicles.Add(VehiclePawn);
}

void UVehicleSubSystem::UnregisterVehicle(AVehiclePawn* VehiclePawn)
{
    if (!EnsureVehicleSubsystemGameThread(TEXT("UVehicleSubSystem::UnregisterVehicle")))
    {
        return;
    }

    if (!VehiclePawn)
    {
        return;
    }

    Vehicles.RemoveAllSwap([VehiclePawn](const TWeakObjectPtr<AVehiclePawn>& ExistingVehicle)
    {
        return !ExistingVehicle.IsValid() || ExistingVehicle.Get() == VehiclePawn;
    }, EAllowShrinking::No);

    if (Vehicles.Num() == 0)
    {
        Vehicles.Empty();
        UnregisterChaosSimCallback();
        UnregisterGameUpdate();
    }
}

void UVehicleSubSystem::UpdateVehiclesFromGameUpdate(float DeltaSeconds)
{
    if (!EnsureVehicleSubsystemGameThread(TEXT("UVehicleSubSystem::UpdateVehiclesFromGameUpdate")))
    {
        return;
    }

    const float SafeDeltaSeconds = FMath::IsFinite(DeltaSeconds) ? FMath::Clamp(DeltaSeconds, 0.0f, 1.0f) : 0.0f;
    if (SafeDeltaSeconds <= 0.0f)
    {
        CompactVehicles();
        return;
    }

    CompactVehicles();
    const int32 VehicleCount = Vehicles.Num();
    if (VehicleCount == 0)
    {
        Vehicles.Empty();
        UnregisterChaosSimCallback();
        UnregisterGameUpdate();
        return;
    }

    ScratchVehiclePtrs.Reset();
    ScratchControlInputs.Reset();
    ScratchVehiclePtrs.Reserve(VehicleCount);
    ScratchControlInputs.Reserve(VehicleCount);

    for (const TWeakObjectPtr<AVehiclePawn>& Vehicle : Vehicles)
    {
        if (AVehiclePawn* VehiclePawn = Vehicle.Get())
        {
            if (!VehiclePawn->ShouldUpdateVehicleSimulation())
            {
                if (VehiclePawn->IsAutonomousDriving())
                {
                    VehiclePawn->UpdateEngineAudioAndCameraLag(SafeDeltaSeconds);
                }
                continue;
            }
            ScratchVehiclePtrs.Add(VehiclePawn);
            ScratchControlInputs.Add(VehiclePawn->BuildParallelControlInput(SafeDeltaSeconds));
        }
    }

    const int32 ValidVehicleCount = ScratchVehiclePtrs.Num();
    if (ValidVehicleCount == 0)
    {
        if (ChaosSimCallback)
        {
            if (FVehicleChaosSimInput* AsyncInput = ChaosSimCallback->GetProducerInputData_External())
            {
                AsyncInput->Vehicles.Reset();
                AsyncInput->bHasSnapshotUpdate = true;
            }
        }
        return;
    }

    ScratchControlOutputs.SetNum(ValidVehicleCount, EAllowShrinking::No);

    // Task-graph setup costs more than this small scalar calculation for ordinary vehicle counts.
    constexpr int32 ParallelVehicleThreshold = 32;
    const auto* Inputs = ScratchControlInputs.GetData();
    auto* Outputs = ScratchControlOutputs.GetData();
    // ParallelFor joins before either array is resized. Each job owns exactly one output slot.
    const auto CalculateControl = [Inputs, Outputs](const int32 Index)
    {
        Outputs[Index] = AVehiclePawn::CalculateParallelControlOutput(Inputs[Index]);
    };
    if (ValidVehicleCount >= ParallelVehicleThreshold)
    {
        ParallelFor(ValidVehicleCount, CalculateControl);
    }
    else
    {
        for (int32 Index = 0; Index < ValidVehicleCount; ++Index) CalculateControl(Index);
    }

    const UPhysicsSettings* PhysSettings = UPhysicsSettings::Get();
    const bool bAsyncPhysics = PhysSettings && PhysSettings->bTickPhysicsAsync;
    if (bAsyncPhysics)
    {
        EnsureChaosSimCallbackRegistered();
    }
    else if (ChaosSimCallback)
    {
        UnregisterChaosSimCallback();
    }

    if (bAsyncPhysics && ChaosSimCallback)
    {
        ScratchAsyncSnapshots.Reset();
        ScratchAsyncSnapshots.Reserve(ValidVehicleCount);
        for (int32 Index = 0; Index < ValidVehicleCount; ++Index)
        {
            AVehiclePawn* VehiclePawn = ScratchVehiclePtrs[Index].Get();
            if (!IsValid(VehiclePawn) || VehiclePawn->IsActorBeingDestroyed())
            {
                continue;
            }

            VehiclePawn->ApplyParallelControlOutput(ScratchControlOutputs[Index]);
            AVehiclePawn::FVehicleAsyncStepSnapshot Snapshot;
            if (VehiclePawn->BuildAsyncStepSnapshot(SafeDeltaSeconds, Snapshot))
            {
                ScratchAsyncSnapshots.Add(MoveTemp(Snapshot));
            }
        }

        // Snapshot construction can invoke gameplay callbacks and unregister the last vehicle.
        FVehicleChaosSimInput* AsyncInput = ChaosSimCallback ? ChaosSimCallback->GetProducerInputData_External() : nullptr;
        if (AsyncInput)
        {
            // Transfer the complete array, including wheel storage, and recycle the previous buffer.
            Swap(AsyncInput->Vehicles, ScratchAsyncSnapshots);
            AsyncInput->bHasSnapshotUpdate = true;
        }
        ScratchAsyncSnapshots.Reset();
    }
    else
    {
        for (int32 Index = 0; Index < ValidVehicleCount; ++Index)
        {
            AVehiclePawn* VehiclePawn = ScratchVehiclePtrs[Index].Get();
            if (!IsValid(VehiclePawn) || VehiclePawn->IsActorBeingDestroyed())
            {
                continue;
            }

            VehiclePawn->ApplyParallelControlOutput(ScratchControlOutputs[Index]);
            if (IsValid(VehiclePawn) && !VehiclePawn->IsActorBeingDestroyed())
            {
                VehiclePawn->UpdateVehicleFromSubSystem(SafeDeltaSeconds);
            }
        }
    }
    // Never retain raw AVehiclePawn* pointers across frames / GC cycles.
    ScratchVehiclePtrs.Reset();
}

void UVehicleSubSystem::EnsureChaosSimCallbackRegistered()
{
    check(IsInGameThread());
    if (ChaosSimCallback)
    {
        return;
    }

    UWorld* World = GetWorld();
    if (!World || !World->IsGameWorld())
    {
        return;
    }

    FPhysScene* PhysScene = World->GetPhysicsScene();
    if (!PhysScene)
    {
        return;
    }

    if (Chaos::FPhysicsSolver* Solver = PhysScene->GetSolver())
    {
        ChaosSimCallback = Solver->CreateAndRegisterSimCallbackObject_External<FVehicleChaosSimCallback>();
    }
}

void UVehicleSubSystem::UnregisterChaosSimCallback()
{
    check(IsInGameThread());
    if (!ChaosSimCallback)
    {
        return;
    }

    if (UWorld* World = GetWorld())
    {
        if (FPhysScene* PhysScene = World->GetPhysicsScene())
        {
            if (Chaos::FPhysicsSolver* Solver = PhysScene->GetSolver())
            {
                Solver->UnregisterAndFreeSimCallbackObject_External(ChaosSimCallback);
            }
        }
    }
    ChaosSimCallback = nullptr;
}

void UVehicleSubSystem::RegisterGameUpdate()
{
    check(IsInGameThread());
    if (GameUpdateHandle != INDEX_NONE)
    {
        return;
    }

    if (UGameUpdateSubSystem* GameUpdate = UGameUpdateSubSystem::Get(this))
    {
        TWeakObjectPtr<UVehicleSubSystem> WeakThis(this);
        GameUpdateHandle = GameUpdate->RegisterUpdate(
            this,
            [WeakThis](const float DeltaSeconds)
            {
                if (UVehicleSubSystem* StrongThis = WeakThis.Get())
                {
                    StrongThis->UpdateVehiclesFromGameUpdate(DeltaSeconds);
                }
            },
            20);
    }
}

void UVehicleSubSystem::UnregisterGameUpdate()
{
    check(IsInGameThread());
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

void UVehicleSubSystem::CompactVehicles()
{
    check(IsInGameThread());
    const int32 RemovedCount = Vehicles.RemoveAllSwap([](const TWeakObjectPtr<AVehiclePawn>& Vehicle)
    {
        return !Vehicle.IsValid();
    }, EAllowShrinking::No);

    if (Vehicles.Num() == 0)
    {
        Vehicles.Empty();
    }
    else if (RemovedCount > 0 && Vehicles.Max() > FMath::Max(32, Vehicles.Num() * 2))
    {
        Vehicles.Shrink();
    }
}
