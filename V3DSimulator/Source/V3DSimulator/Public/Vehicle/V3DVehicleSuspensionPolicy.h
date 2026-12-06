// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once
#include <algorithm>
#include <cmath>

namespace V3DVehicleSuspensionPolicy
{
    // Neutral authored geometry must not depend on the order in which wheels are assembled,
    // or include RideHeightOffset (the runtime target applies that setting once).
    inline float AuthoredRestLength(float Radius, float RestLength, float CompressionTravel,
        float DroopTravel, float VisualRestRatio)
    {
        const float Minimum = std::max(3.0f, Radius * 0.30f);
        const float Compression = std::clamp(CompressionTravel, 2.0f, 30.0f);
        const float Rest = std::max(std::max(4.0f, RestLength),
            Minimum + Compression + std::clamp(DroopTravel, 4.0f, 80.0f));
        return std::clamp(std::max(Rest * std::clamp(VisualRestRatio, 0.55f, 0.90f),
            Minimum + Compression), Minimum + 1.0f, Rest - 1.0f);
    }

    inline float BottomOutDepth(float MinimumLength, float MeasuredLength)
    {
        return std::max(0.0f, MinimumLength - MeasuredLength);
    }

    inline float StepCompressionDepth(float TargetLength, float MeasuredLength)
    {
        return std::max(0.0f, TargetLength - MeasuredLength - std::max(1.0f, TargetLength * 0.05f));
    }

    // Backward-Euler spring/damper correction around the gravity-balanced ride height.
    // Support remains m*g at zero error/velocity; only feedback is softened by the sample
    // horizon. This avoids increasing damper gain to compensate for delayed async results.
    // The caller still clamps the unilateral contact force (tires can push, not pull).
    inline float StableSupportForce(float StaticSupport, float SpringForce, float CompressionVelocity,
        float SpringRate, float Damping, float SprungMass, float SampleSeconds)
    {
        if (!std::isfinite(StaticSupport) || !std::isfinite(SpringForce)
            || !std::isfinite(CompressionVelocity) || !std::isfinite(SpringRate)
            || !std::isfinite(Damping) || !std::isfinite(SprungMass)
            || !std::isfinite(SampleSeconds) || SprungMass <= 0.0f || SampleSeconds <= 0.0f)
        {
            return 0.0f;
        }
        // Double intermediates avoid float overflow before the final finite check.
        const double H = std::clamp(static_cast<double>(SampleSeconds), 0.001, 1.0);
        const double K = std::max(0.0, static_cast<double>(SpringRate));
        const double C = std::max(0.0, static_cast<double>(Damping));
        const double Denominator = 1.0 + (C * H + K * H * H) / SprungMass;
        const double Correction = (SpringForce - static_cast<double>(StaticSupport)
            + (C + K * H) * CompressionVelocity) / Denominator;
        const float Result = static_cast<float>(StaticSupport + Correction);
        return std::isfinite(Result) ? Result : 0.0f;
    }

    // Smooth zero-crossing sign ramp for low-speed passive friction/engine braking.
    // Eliminates hard FMath::Sign step discontinuities around 0 cm/s.
    inline float SmoothLowSpeedSign(float Speed, float RampSpeed)
    {
        if (!std::isfinite(Speed) || !std::isfinite(RampSpeed) || RampSpeed <= 1.0e-4f)
        {
            return 0.0f;
        }
        return std::clamp(Speed / RampSpeed, -1.0f, 1.0f);
    }

    inline float NonReversingForceCap(float Mass, float AbsSpeed, float StepSeconds, float SafetyFactor)
    {
        if (!std::isfinite(Mass) || !std::isfinite(AbsSpeed) || !std::isfinite(StepSeconds)
            || !std::isfinite(SafetyFactor) || Mass <= 0.0f || AbsSpeed <= 0.0f || StepSeconds <= 0.0f || SafetyFactor <= 0.0f)
        {
            return 0.0f;
        }
        const double SafeDt = std::clamp(static_cast<double>(StepSeconds), 0.001, 1.0);
        const double Cap = (static_cast<double>(Mass) * static_cast<double>(AbsSpeed) / SafeDt)
            * std::clamp(static_cast<double>(SafetyFactor), 0.05, 1.0);
        return std::isfinite(Cap) ? static_cast<float>(Cap) : 0.0f;
    }

    inline float NonReversingTorqueCap(float Inertia, float AbsAngularSpeed, float StepSeconds, float SafetyFactor)
    {
        if (!std::isfinite(Inertia) || !std::isfinite(AbsAngularSpeed) || !std::isfinite(StepSeconds)
            || !std::isfinite(SafetyFactor) || Inertia <= 0.0f || AbsAngularSpeed <= 0.0f || StepSeconds <= 0.0f || SafetyFactor <= 0.0f)
        {
            return 0.0f;
        }
        const double SafeDt = std::clamp(static_cast<double>(StepSeconds), 0.001, 1.0);
        const double Cap = (static_cast<double>(Inertia) * static_cast<double>(AbsAngularSpeed) / SafeDt)
            * std::clamp(static_cast<double>(SafetyFactor), 0.05, 1.0);
        return std::isfinite(Cap) ? static_cast<float>(Cap) : 0.0f;
    }

    // Implicitly stabilized, roll-rate-damped anti-roll bar force per axle.
    // Prevents undamped left-right roll limit-cycle oscillation ("와리가리") while keeping body roll crisp.
    inline float DampedAntiRollForce(float CompressionDiff, float RollRateRadPerSec, float TrackWidth,
        float Stiffness, float MassScale, float MaxForce, float RollInertia, float StepSeconds)
    {
        if (!std::isfinite(CompressionDiff) || !std::isfinite(RollRateRadPerSec) || !std::isfinite(TrackWidth)
            || !std::isfinite(Stiffness) || !std::isfinite(MassScale) || !std::isfinite(MaxForce)
            || !std::isfinite(RollInertia) || !std::isfinite(StepSeconds)
            || TrackWidth <= 1.0f || Stiffness <= 0.0f || MassScale <= 0.0f || MaxForce <= 0.0f
            || RollInertia <= 1.0f || StepSeconds <= 0.0f)
        {
            return 0.0f;
        }
        const double H = std::clamp(static_cast<double>(StepSeconds), 0.001, 0.25);
        const double HalfTrack = 0.5 * static_cast<double>(TrackWidth);
        // Convert linear anti-roll stiffness K_lin (force per cm delta) into roll angular stiffness K_theta = 2 * HalfTrack^2 * K_lin.
        const double EffectiveStiffness = std::max(0.0, static_cast<double>(Stiffness)) * static_cast<double>(MassScale);
        const double KTheta = 2.0 * HalfTrack * HalfTrack * EffectiveStiffness;
        // Critically damped roll bar: C_theta = 2 * 0.85 * sqrt(K_theta * I_roll)
        const double CTheta = 1.70 * std::sqrt(std::max(1.0, KTheta * static_cast<double>(RollInertia)));
        const double Denominator = 1.0 + (CTheta * H + KTheta * H * H) / static_cast<double>(RollInertia);
        const double RawTorque = (2.0 * HalfTrack * static_cast<double>(CompressionDiff) * EffectiveStiffness)
            - CTheta * static_cast<double>(RollRateRadPerSec);
        const double StabilizedTorque = RawTorque / std::max(1.0, Denominator);
        const double ForcePerWheel = StabilizedTorque / std::max(1.0, 2.0 * HalfTrack);
        const double Clamped = std::clamp(ForcePerWheel, -static_cast<double>(MaxForce), static_cast<double>(MaxForce));
        return std::isfinite(Clamped) ? static_cast<float>(Clamped) : 0.0f;
    }

}
