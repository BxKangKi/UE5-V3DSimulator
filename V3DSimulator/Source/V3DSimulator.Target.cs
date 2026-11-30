// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file V3DSimulator.Target.cs
 * UE 5.8 target configuration for V3DSimulator.
 */

using UnrealBuildTool;
using System.Collections.Generic;

public class V3DSimulatorTarget : TargetRules
{
    public V3DSimulatorTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Game;
        DefaultBuildSettings = BuildSettingsVersion.Latest;
        IncludeOrderVersion = EngineIncludeOrderVersion.Latest;
        bUseUnityBuild = true;
        bUseAdaptiveUnityBuild = true;
        ExtraModuleNames.AddRange(new string[] { "V3DSimulator" });

        if (Target.Platform == UnrealTargetPlatform.Mac)
        {
            // Fault-tolerant icon application: copies Build/Mac/Application.icns into built .app
            // bundles and updates CFBundleIconFile without ever breaking UBT/UAT Distribution builds.
            PostBuildSteps.Add(
                "ICON_SRC=\"$(ProjectDir)/Build/Mac/Application.icns\"; " +
                "if [ -f \"$ICON_SRC\" ]; then " +
                "for APP in \"$(ProjectDir)/Binaries/Mac/$(TargetName)\"*.app \"$(ProjectDir)/Saved/StagedBuilds/Mac/$(TargetName)\"*.app; do " +
                "if [ -d \"$APP/Contents\" ]; then " +
                "mkdir -p \"$APP/Contents/Resources\" || true; " +
                "cp -f \"$ICON_SRC\" \"$APP/Contents/Resources/Application.icns\" || true; " +
                "cp -f \"$ICON_SRC\" \"$APP/Contents/Resources/AppIcon.icns\" || true; " +
                "if [ -f \"$APP/Contents/Info.plist\" ]; then " +
                "/usr/libexec/PlistBuddy -c \"Delete :CFBundleIconName\" \"$APP/Contents/Info.plist\" 2>/dev/null || true; " +
                "/usr/libexec/PlistBuddy -c \"Set :CFBundleIconFile Application.icns\" \"$APP/Contents/Info.plist\" 2>/dev/null || " +
                "/usr/libexec/PlistBuddy -c \"Add :CFBundleIconFile string Application.icns\" \"$APP/Contents/Info.plist\" 2>/dev/null || true; " +
                "fi; " +
                "touch \"$APP\" || true; " +
                "fi; done; fi; true"
            );
        }
    }
}
