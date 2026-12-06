// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once
#include "CoreMinimal.h"

namespace SwimmingSurfaceMath
{
    // A stroke moves the head even when the capsule is stationary. Average the
    // evaluated bone offset, then hold the reference across small pose changes.
    // Sustained changes (idle -> swimming/sprint, or a different rig) still settle.
    struct FHeadReference
    {
        bool bInitialized = false;
        float SmoothedOffset = 0.0f;
        float Offset = 0.0f;

        void Reset() { *this = FHeadReference(); }

        void Update(const float HeadOffset, const float DeltaSeconds)
        {
            if (!FMath::IsFinite(HeadOffset) || !FMath::IsFinite(DeltaSeconds)
                || DeltaSeconds <= 0.0f) return;
            if (!bInitialized)
            {
                SmoothedOffset = Offset = HeadOffset;
                bInitialized = true;
                return;
            }
            const float Alpha = 1.0f - FMath::Exp(-6.0f * FMath::Min(DeltaSeconds, 0.05f));
            SmoothedOffset += (HeadOffset - SmoothedOffset) * Alpha;
            if (FMath::Abs(SmoothedOffset - Offset) > 1.0f) Offset = SmoothedOffset;
        }
    };

    inline float FilterVerticalInput(const float Input, const bool bSurfaceHeld)
    {
        // Only locomotion intent is filtered. Physical velocity is never a ceiling.
        return bSurfaceHeld ? FMath::Min(Input, 0.0f) : Input;
    }

    inline bool CanCorrectHeight(const float BeforeVelocityZ, const float AfterVelocityZ,
        const double PhysicsDeltaZ)
    {
        return FMath::IsFinite(BeforeVelocityZ) && FMath::IsFinite(AfterVelocityZ) && FMath::IsFinite(PhysicsDeltaZ)
            && AfterVelocityZ <= 300.0f;
    }

    // Depth is measured from the evaluated head bone to the horizontal water plane
    // (negative = head above water, positive = head below water).
    // Capture ONLY when actually at the water surface (no near-surface buoyancy band).
    inline bool UpdateLock(const float HeadDepth, const float SurfaceTargetDepth,
        const bool bWantsDown, bool& bLocked)
    {
        if (!FMath::IsFinite(HeadDepth) || !FMath::IsFinite(SurfaceTargetDepth) || bWantsDown)
        {
            bLocked = false;
            return false;
        }
        // Strict surface contact margin (1.5 cm) to enter freestyle ONLY at the highest
        // head-above-waterline position, and tight hysteresis (3.5 cm) while locked so
        // anything meaningfully lower transitions immediately to underwater mode.
        const float Margin = bLocked ? 3.5f : 1.5f;
        bLocked = HeadDepth <= (SurfaceTargetDepth + Margin);
        return bLocked;
    }

    // Enforces two invariants without artificial near-surface buoyancy:
    // 1. Never rise above TargetZ (always clamps downward when CurrentZ > TargetZ).
    // 2. When bHoldAtSurface is true (at the surface), hold TargetZ so freestyle never sinks.
    //    When bHoldAtSurface is false (underwater), apply zero upward lift.
    inline float CorrectionDeltaZ(const float CurrentZ, const float TargetZ,
        const bool bHoldAtSurface, const float DeltaSeconds)
    {
        if (!FMath::IsFinite(CurrentZ) || !FMath::IsFinite(TargetZ)
            || !FMath::IsFinite(DeltaSeconds) || DeltaSeconds <= 0.0f) return 0.0f;
        const float Delta = TargetZ - CurrentZ;
        if (Delta < -0.15f)
        {
            // Above the water surface: clamp downward firmly so the swimmer cannot breach above water.
            const float ExcessZ = -Delta;
            if (ExcessZ <= 24.0f)
            {
                return Delta;
            }
            const float StepTime = FMath::Min(DeltaSeconds, 0.05f);
            const float DownAlpha = 1.0f - FMath::Exp(-10.0f * StepTime);
            return -FMath::Clamp(ExcessZ * DownAlpha, 0.0f, 140.0f * StepTime);
        }
        if (bHoldAtSurface && Delta > 0.15f)
        {
            // At the water surface: lock firmly to the highest head-above-waterline height.
            if (Delta <= 6.0f)
            {
                return Delta;
            }
            const float StepTime = FMath::Min(DeltaSeconds, 0.05f);
            const float HoldAlpha = 1.0f - FMath::Exp(-16.0f * StepTime);
            return FMath::Clamp(Delta * HoldAlpha, 0.0f, 120.0f * StepTime);
        }
        return 0.0f;
    }
}
