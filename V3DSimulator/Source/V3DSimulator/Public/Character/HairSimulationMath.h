// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once
#include <algorithm>
#include <cmath>

/** Pure numeric hair integration; no engine objects, heap allocation or physics handles. */
namespace V3DHairSimulation
{
    constexpr double MaximumDelta = 1.0 / 15.0;
    constexpr double MaximumSubstep = 1.0 / 120.0;
    constexpr int MaximumSubsteps = 8;

    inline double BoundedDelta(const double Delta)
    {
        return std::isfinite(Delta) ? std::clamp(Delta, 0.0, MaximumDelta) : 0.0;
    }

    inline int SubstepCount(const double Delta)
    {
        const double SafeDelta = BoundedDelta(Delta);
        return SafeDelta > 0.0 ? std::clamp(static_cast<int>(std::ceil(SafeDelta / MaximumSubstep)),
            1, MaximumSubsteps) : 0;
    }

    // The coefficients are shared by equal-depth strands for an entire evaluation.
    // Computing exp once per depth instead of per bone/substep keeps long hair cheap.
    struct FCriticalStep
    {
        double Delta = 0.0;
        double Omega = 1.0;
        double Decay = 1.0;
    };

    inline FCriticalStep MakeCriticalStep(const double Frequency, const double Delta)
    {
        if (!std::isfinite(Delta) || !std::isfinite(Frequency) || Delta <= 0.0 || Frequency <= 0.0) return {};
        const double SafeDelta = BoundedDelta(Delta);
        const double Omega = std::clamp(Frequency, 1.0, 100.0);
        return {SafeDelta, Omega, std::exp(-Omega * SafeDelta)};
    }

    // Closed-form critically damped spring with constant target and acceleration over a
    // substep. Frequency is angular frequency in rad/s, not a per-frame lerp factor.
    // Unlike the old Verlet + position-lerp combination, frame splitting gives the same
    // unconstrained motion and does not turn projection distance into extra velocity.
    // Scalar and FVector arithmetic share the exact implementation for portable tests.
    template<class Value>
    inline void IntegrateCriticallyDamped(Value& Position, Value& Velocity,
        const Value& Target, const Value& Acceleration, const FCriticalStep& Step)
    {
        if (Step.Delta <= 0.0) return;
        const Value Equilibrium = Target + Acceleration / (Step.Omega * Step.Omega);
        const Value Offset = Position - Equilibrium;
        const Value Transient = Velocity + Offset * Step.Omega;
        Position = Equilibrium + (Offset + Transient * Step.Delta) * Step.Decay;
        Velocity = (Velocity - Transient * (Step.Omega * Step.Delta)) * Step.Decay;
    }

    template<class Value>
    inline void IntegrateCriticallyDamped(Value& Position, Value& Velocity,
        const Value& Target, const Value& Acceleration, const double Frequency, const double Delta)
    {
        IntegrateCriticallyDamped(Position, Velocity, Target, Acceleration, MakeCriticalStep(Frequency, Delta));
    }
}
