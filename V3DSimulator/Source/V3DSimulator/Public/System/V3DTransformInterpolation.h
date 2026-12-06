// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file V3DTransformInterpolation.h
 * Role: Shared analytical critically-damped spring interpolation utilities for delta-time
 *       physics-to-render transform smoothing (position, SO(3) quaternion rotation, scale).
 * Key responsibilities: Provides frame-rate-independent, C1-continuous, zero-overshoot
 *       transform tracking with optional velocity feedforward for Chaos async physics.
 */

#pragma once

#include "CoreMinimal.h"

struct FV3DTransformSpringResult
{
    FTransform Transform = FTransform::Identity;
    FVector LinearVelocity = FVector::ZeroVector;
    FVector AngularVelocity = FVector::ZeroVector;
    bool bTeleported = false;
    bool bAtTarget = false;
};

/**
 * Analytical critically-damped tracking spring (damping ratio zeta = 1.0) in R^3 and SO(3).
 *
 * Compared to fixed-delay snapshot buffers (which suffer from 0/2-step phase aliasing and
 * clamp stalls when variable game-thread frames beat against fixed async physics steps),
 * exact closed-form critically-damped integration from the current rendered state + velocity
 * guarantees:
 *   - C1 continuity in position and orientation across arbitrary variable DeltaTime
 *   - Unconditional stability (zero ringing/overshoot even across frame spikes)
 *   - Zero steady-state tracking lag when target linear/angular velocity is supplied
 */
namespace FV3DTransformSpring
{
    /** Converts an exponential InterpSpeed (1/s) to a critically-damped angular frequency omega
     *  with matching half-life (1 + omega*t)*exp(-omega*t) = 0.5 at t = ln(2)/InterpSpeed. */
    static FORCEINLINE double InterpSpeedToOmega(const float InterpSpeed)
    {
        return static_cast<double>(FMath::Max(0.0f, InterpSpeed)) * 2.421265;
    }

    /** Shortest-arc, NaN-safe interpolation between two consecutive async physics snapshots. */
    static FORCEINLINE FTransform InterpolatePhysicsSnapshots(
        const FTransform& PrevTransform,
        const FTransform& CurrTransform,
        const double Alpha,
        const bool bApplyScale = true)
    {
        if (CurrTransform.ContainsNaN())
        {
            return PrevTransform.ContainsNaN() ? FTransform::Identity : PrevTransform;
        }
        if (PrevTransform.ContainsNaN())
        {
            return CurrTransform;
        }
        const double ClampedAlpha = FMath::Clamp(Alpha, 0.0, 1.0);
        if (ClampedAlpha <= UE_DOUBLE_SMALL_NUMBER)
        {
            return PrevTransform;
        }
        if (ClampedAlpha >= (1.0 - UE_DOUBLE_SMALL_NUMBER))
        {
            return CurrTransform;
        }
        const FVector Loc = FMath::Lerp(PrevTransform.GetLocation(), CurrTransform.GetLocation(), ClampedAlpha);
        const FQuat PrevQ = PrevTransform.GetRotation().GetNormalized();
        const FQuat CurrQ = CurrTransform.GetRotation().GetNormalized();
        const FQuat Rot = FQuat::Slerp(PrevQ, CurrQ, static_cast<float>(ClampedAlpha)).GetNormalized();
        const FVector Scale = bApplyScale
            ? FMath::Lerp(PrevTransform.GetScale3D(), CurrTransform.GetScale3D(), ClampedAlpha)
            : CurrTransform.GetScale3D();
        return FTransform(Rot, Loc, Scale);
    }

    /** Exact analytical critically-damped spring step for a 3D vector with optional bounded velocity feedforward. */
    static FORCEINLINE void StepVector(
        FVector& InOutPosition,
        FVector& InOutVelocity,
        const FVector& TargetPosition,
        const FVector& TargetVelocity,
        const double Omega,
        const double DeltaTime,
        const double MaxFeedforwardDeltaTime = 1.0 / 60.0)
    {
        const double Exp = FMath::Exp(-Omega * DeltaTime);
        // Apply bounded velocity feedforward only when MaxFeedforwardDeltaTime > 0 (i.e. game tick
        // faster than physics tick). Predicting EffectiveTarget rather than offsetting ErrPos
        // guarantees C1 continuity (zero start-of-step discontinuity at DeltaTime -> 0).
        FVector EffectiveTarget = TargetPosition;
        if (MaxFeedforwardDeltaTime > 0.0)
        {
            // Use a steady phase horizon (0.5 * MaxFeedforwardDeltaTime) independent of single-frame
            // DeltaTime variance so variable frame pacing never jitters EffectiveTarget forward/backward.
            const double FeedforwardDt = MaxFeedforwardDeltaTime * 0.5;
            FVector FeedforwardOffset = TargetVelocity * FeedforwardDt;
            const double FeedforwardSq = FeedforwardOffset.SizeSquared();
            if (FeedforwardSq > UE_DOUBLE_SMALL_NUMBER)
            {
                const double FeedforwardMag = FMath::Sqrt(FeedforwardSq);
                const double MaxAllowedFeedforward = FMath::Min(FeedforwardMag, 250.0);
                if (FeedforwardMag > MaxAllowedFeedforward)
                {
                    FeedforwardOffset *= (MaxAllowedFeedforward / FeedforwardMag);
                }
                EffectiveTarget += FeedforwardOffset;
            }
        }
        const FVector ErrPos = InOutPosition - EffectiveTarget;
        const FVector ErrVel = InOutVelocity - TargetVelocity;
        const FVector C2 = ErrVel + ErrPos * Omega;
        InOutPosition = EffectiveTarget + (ErrPos + C2 * DeltaTime) * Exp;
        InOutVelocity = TargetVelocity + (ErrVel - C2 * (Omega * DeltaTime)) * Exp;
    }

    /** Exact analytical critically-damped quaternion spring in SO(3) tangent space (shortest arc). */
    static FORCEINLINE void StepQuat(
        FQuat& InOutRotation,
        FVector& InOutAngularVelocity,
        const FQuat& TargetRotation,
        const FVector& TargetAngularVelocity,
        const double Omega,
        const double DeltaTime,
        const double MaxFeedforwardDeltaTime = 1.0 / 60.0)
    {
        const FQuat CurQ = InOutRotation.GetNormalized();
        FQuat EffectiveTgtQ = TargetRotation.GetNormalized();
        if (MaxFeedforwardDeltaTime > 0.0)
        {
            const double FeedforwardDt = MaxFeedforwardDeltaTime * 0.5;
            FVector AngFeedforward = TargetAngularVelocity * FeedforwardDt;
            const double AngFeedforwardMag = AngFeedforward.Size();
            if (AngFeedforwardMag > UE_DOUBLE_SMALL_NUMBER)
            {
                if (AngFeedforwardMag > (UE_DOUBLE_PI * 0.25))
                {
                    AngFeedforward *= ((UE_DOUBLE_PI * 0.25) / AngFeedforwardMag);
                }
                EffectiveTgtQ = (FQuat::MakeFromRotationVector(AngFeedforward) * EffectiveTgtQ).GetNormalized();
            }
        }
        const FQuat TgtQ = (CurQ | EffectiveTgtQ) < 0.0 ? -EffectiveTgtQ : EffectiveTgtQ;

        FQuat ErrQ = (CurQ * TgtQ.Inverse()).GetNormalized();
        if (ErrQ.W < 0.0)
        {
            ErrQ = -ErrQ;
        }

        const double Exp = FMath::Exp(-Omega * DeltaTime);
        const FVector ErrRotVec = ErrQ.ToRotationVector();
        const FVector ErrAngVel = InOutAngularVelocity - TargetAngularVelocity;
        const FVector C2 = ErrAngVel + ErrRotVec * Omega;
        const FVector NewRotVec = (ErrRotVec + C2 * DeltaTime) * Exp;
        InOutAngularVelocity = TargetAngularVelocity + (ErrAngVel - C2 * (Omega * DeltaTime)) * Exp;
        InOutRotation = (FQuat::MakeFromRotationVector(NewRotVec) * TgtQ).GetNormalized();
    }

    /** Steps a full transform toward TargetTransform with optional velocity feedforward. */
    static FORCEINLINE FV3DTransformSpringResult StepTransform(
        const FTransform& CurrentTransform,
        const FVector& CurrentLinearVelocity,
        const FVector& CurrentAngularVelocity,
        const FTransform& TargetTransform,
        const FVector& TargetLinearVelocity,
        const FVector& TargetAngularVelocity,
        const float InterpSpeed,
        const float TeleportDistance,
        const float DeltaTime,
        const bool bApplyScale,
        const float MaxFeedforwardDeltaTime = 1.0f / 60.0f)
    {
        FV3DTransformSpringResult Out;
        if (TargetTransform.ContainsNaN())
        {
            Out.Transform = CurrentTransform.ContainsNaN() ? FTransform::Identity : CurrentTransform;
            Out.LinearVelocity = FVector::ZeroVector;
            Out.AngularVelocity = FVector::ZeroVector;
            Out.bAtTarget = true;
            return Out;
        }
        if (CurrentTransform.ContainsNaN())
        {
            Out.Transform = TargetTransform;
            Out.LinearVelocity = TargetLinearVelocity.ContainsNaN() ? FVector::ZeroVector : TargetLinearVelocity;
            Out.AngularVelocity = TargetAngularVelocity.ContainsNaN() ? FVector::ZeroVector : TargetAngularVelocity;
            Out.bTeleported = true;
            Out.bAtTarget = true;
            return Out;
        }

        const FVector CurPos = CurrentTransform.GetLocation();
        const FVector TgtPos = TargetTransform.GetLocation();
        const FQuat CurRot = CurrentTransform.GetRotation().GetNormalized();
        const FQuat TgtRot = TargetTransform.GetRotation().GetNormalized();
        const FVector CurScale = CurrentTransform.GetScale3D();
        const FVector TgtScale = TargetTransform.GetScale3D();

        const FVector SafeCurLinVel = CurrentLinearVelocity.ContainsNaN() ? FVector::ZeroVector : CurrentLinearVelocity;
        const FVector SafeCurAngVel = CurrentAngularVelocity.ContainsNaN() ? FVector::ZeroVector : CurrentAngularVelocity;
        const FVector SafeTgtLinVel = TargetLinearVelocity.ContainsNaN() ? FVector::ZeroVector : TargetLinearVelocity;
        const FVector SafeTgtAngVel = TargetAngularVelocity.ContainsNaN() ? FVector::ZeroVector : TargetAngularVelocity;

        const bool bTeleport = TeleportDistance > 0.0f
            && FVector::DistSquared(CurPos, TgtPos) > FMath::Square(static_cast<double>(TeleportDistance));

        if (bTeleport || InterpSpeed <= KINDA_SMALL_NUMBER || DeltaTime <= 0.0f)
        {
            Out.Transform = bApplyScale
                ? FTransform(TgtRot, TgtPos, TgtScale)
                : FTransform(TgtRot, TgtPos, CurScale);
            Out.LinearVelocity = SafeTgtLinVel;
            Out.AngularVelocity = SafeTgtAngVel;
            Out.bTeleported = bTeleport;
            Out.bAtTarget = true;
            return Out;
        }

        const double Dt = static_cast<double>(FMath::Clamp(DeltaTime, 0.0f, 0.10f));
        const double SafeMaxFfDt = (FMath::IsFinite(MaxFeedforwardDeltaTime) && MaxFeedforwardDeltaTime >= 0.0f)
            ? static_cast<double>(MaxFeedforwardDeltaTime)
            : 0.0;
        const double Omega = InterpSpeedToOmega(InterpSpeed);

        FVector NewPos = CurPos;
        FVector NewLinVel = SafeCurLinVel;
        StepVector(NewPos, NewLinVel, TgtPos, SafeTgtLinVel, Omega, Dt, SafeMaxFfDt);

        FQuat NewRot = CurRot;
        FVector NewAngVel = SafeCurAngVel;
        StepQuat(NewRot, NewAngVel, TgtRot, SafeTgtAngVel, Omega, Dt, SafeMaxFfDt);

        FVector NewScale = CurScale;
        if (bApplyScale)
        {
            const float ScaleAlpha = FMath::Clamp(1.0f - static_cast<float>(FMath::Exp(-static_cast<double>(InterpSpeed) * Dt)), 0.0f, 1.0f);
            NewScale = FMath::Lerp(CurScale, TgtScale, ScaleAlpha);
        }

        if (NewPos.ContainsNaN() || NewRot.ContainsNaN() || NewScale.ContainsNaN())
        {
            Out.Transform = bApplyScale
                ? FTransform(TgtRot, TgtPos, TgtScale)
                : FTransform(TgtRot, TgtPos, CurScale);
            Out.LinearVelocity = SafeTgtLinVel;
            Out.AngularVelocity = SafeTgtAngVel;
            Out.bAtTarget = true;
            return Out;
        }

        const bool bReachedLoc = NewPos.Equals(TgtPos, 0.01f);
        const bool bReachedRot = NewRot.Equals(TgtRot, 0.0001f);
        const bool bReachedScale = !bApplyScale || NewScale.Equals(TgtScale, 0.001f);
        const bool bTargetResting = SafeTgtLinVel.SizeSquared() <= 1.0 && SafeTgtAngVel.SizeSquared() <= 1.0e-4;
        const bool bVelSettled = (NewLinVel - SafeTgtLinVel).SizeSquared() <= 1.0
            && (NewAngVel - SafeTgtAngVel).SizeSquared() <= 1.0e-4;

        if (bReachedLoc && bReachedRot && bReachedScale && bTargetResting && bVelSettled)
        {
            Out.Transform = bApplyScale
                ? FTransform(TgtRot, TgtPos, TgtScale)
                : FTransform(TgtRot, TgtPos, CurScale);
            Out.LinearVelocity = FVector::ZeroVector;
            Out.AngularVelocity = FVector::ZeroVector;
            Out.bAtTarget = true;
            return Out;
        }

        Out.Transform = FTransform(NewRot, NewPos, NewScale);
        Out.LinearVelocity = NewLinVel;
        Out.AngularVelocity = NewAngVel;
        Out.bAtTarget = false;
        return Out;
    }
}
