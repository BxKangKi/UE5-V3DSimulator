// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "Character/SwimmingSurfaceMath.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSwimmingHeadSurfaceTest,
    "V3DSimulator.Character.Swimming.StableSurfaceControl",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FSwimmingHeadSurfaceTest::RunTest(const FString&)
{
    // 1. Surface lock engages ONLY at the surface (not deep below it) and holds height without sinking.
    for (int32 FPS : {30, 60, 120})
    for (double Level : {0.0, 1000000.0, -1000000.0})
    for (double InitialHeadOffset : {70.0, 30.0, -10.0})
    for (float Clearance : {4.0f, 10.0f})
    {
        const float Dt = 1.0f / FPS;
        const float SurfaceTargetDepth = -Clearance;
        double HeadOffset = InitialHeadOffset;
        double CapsuleZ = Level + Clearance - HeadOffset; // Start at the water surface.
        bool bLocked = false;
        SwimmingSurfaceMath::FHeadReference Reference;
        for (int32 Frame = 0; Frame < FPS * 4; ++Frame)
        {
            const float Depth = static_cast<float>(Level - (CapsuleZ + HeadOffset));
            TestTrue(TEXT("Surface hold stays locked at the water surface"),
                SwimmingSurfaceMath::UpdateLock(Depth, SurfaceTargetDepth, false, bLocked));
            Reference.Update(static_cast<float>(HeadOffset), Dt);
            const float TargetZ = static_cast<float>(Level + Clearance - Reference.Offset);
            const float Step = SwimmingSurfaceMath::CorrectionDeltaZ(static_cast<float>(CapsuleZ), TargetZ, bLocked, Dt);
            TestTrue(TEXT("Surface correction has a bounded speed"), FMath::Abs(Step) <= 140.0f * Dt + 0.0001f);
            CapsuleZ += Step;
        }
        const double HeadAboveWater = CapsuleZ + HeadOffset - Level;
        TestTrue(TEXT("Settled head stays cleanly at surface clearance"),
            FMath::Abs(HeadAboveWater - Clearance) <= 1.0);
    }

    // 2. Underwater swimmers below the surface receive ZERO artificial upward buoyancy pull
    //    and do NOT enter surface freestyle until strictly reaching the water surface.
    {
        bool bLocked = false;
        TestFalse(TEXT("Swimmer 20cm below surface is not locked to surface freestyle"),
            SwimmingSurfaceMath::UpdateLock(20.0f, -4.0f, false, bLocked));
        TestFalse(TEXT("Swimmer 3cm below surface is not locked to surface freestyle"),
            SwimmingSurfaceMath::UpdateLock(-1.0f, -4.0f, false, bLocked));
        TestEqual(TEXT("Underwater swimmer receives zero upward buoyancy lift"),
            SwimmingSurfaceMath::CorrectionDeltaZ(-20.0f, 0.0f, false, 1.0f / 60.0f), 0.0f);
    }

    // 3. Swimmers rising above the water surface are always clamped back down (even when unlocked).
    {
        const float ClampStep = SwimmingSurfaceMath::CorrectionDeltaZ(12.0f, 0.0f, false, 1.0f / 60.0f);
        TestTrue(TEXT("Above-surface swimmer is clamped downward"), ClampStep < 0.0f);
        TestEqual(TEXT("Invalid timestep produces zero movement"),
            SwimmingSurfaceMath::CorrectionDeltaZ(12.0f, 0.0f, true, -1.0f), 0.0f);
        TestEqual(TEXT("No movement when already at target surface"),
            SwimmingSurfaceMath::CorrectionDeltaZ(0.0f, 0.0f, true, 1.0f / 60.0f), 0.0f);
    }

    // 4. Vertical input filtering & dive release.
    {
        bool bLocked = false;
        TestTrue(TEXT("Exact surface contact locks surface freestyle"),
            SwimmingSurfaceMath::UpdateLock(-4.0f, -4.0f, false, bLocked));
        TestEqual(TEXT("Up input is ignored while locked on surface"),
            SwimmingSurfaceMath::FilterVerticalInput(1.0f, bLocked), 0.0f);
        TestEqual(TEXT("Dive input is never filtered out"),
            SwimmingSurfaceMath::FilterVerticalInput(-1.0f, true), -1.0f);
        TestFalse(TEXT("Dive releases surface lock immediately"),
            SwimmingSurfaceMath::UpdateLock(-4.0f, -4.0f, true, bLocked));
        TestEqual(TEXT("Underwater ascent input works when unlocked"),
            SwimmingSurfaceMath::FilterVerticalInput(1.0f, bLocked), 1.0f);
    }

    return true;
}
#endif
