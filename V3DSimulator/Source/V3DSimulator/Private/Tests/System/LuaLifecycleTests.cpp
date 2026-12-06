// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#include "Misc/AutomationTest.h"
#include "Script/V3DLuaVM.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_V3D_LUA
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DLuaLifecycleTest, "V3DSimulator.Lua.TimerCancellationAndFrames",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FV3DLuaLifecycleTest::RunTest(const FString&)
{
    const FString Source = TEXT(R"lua(
        local cancelled = timer.every(0.001, function() error("cancelled timer ran") end)
        timer.after(0.001, function()
            assert(timer.cancel(cancelled))
            assert(not timer.cancel(cancelled))
            timer.after(0.5, function() error("new timer ran early") end)
            for i=1,128 do timer.after(1.0, function() end) end
        end)
    )lua");
    FString Error;
    TArray<uint8> Binary;
    if (!FV3DLuaCompiler::CompileSourceToV3DBinary(Source, TEXT("timers"), Binary, Error))
    {
        AddError(Error);
        return false;
    }
    FV3DLuaVM VM;
    if (!VM.LoadBinary(nullptr, nullptr, TEXT("timers"), Binary, 100000, Error))
    {
        AddError(Error);
        return false;
    }
    TestTrue(TEXT("A callback may cancel another pending callback and grow the timer array"),
        VM.InvokeTick(0.01f, 100000, Error));
    TestTrue(TEXT("New timers keep their own deadlines"), VM.InvokeTick(0.01f, 100000, Error));
    TestTrue(TEXT("In-place extraction succeeds"), FV3DLuaCompiler::DecodeV3DBinary(Binary, Binary, Error));
    TArray<uint8> Raw;
    TestFalse(TEXT("Raw bytecode does not qualify as a LUAC frame"),
        FV3DLuaCompiler::DecodeV3DBinary(Binary, Raw, Error));
    VM.Reset();
    TestFalse(TEXT("Reset clears timers"), VM.HasTickHandlers());
    return true;
}
#endif
