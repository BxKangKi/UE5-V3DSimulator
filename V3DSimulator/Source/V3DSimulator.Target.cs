// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file V3DSimulator.Target.cs
 * UE 5.8.4 / 5.9.0 target configuration for V3DSimulator.
 */

using UnrealBuildTool;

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

        if (Target.Configuration == UnrealTargetConfiguration.Shipping)
        {
            bUseLoggingInShipping = false;
            bUseChecksInShipping = false;
        }

        if (Target.Platform == UnrealTargetPlatform.Mac)
        {
            // UE 5.8 compiles Assets.xcassets via Xcode actool into Contents/Resources/Assets.car
            // and AppIcon.icns. Generate the project-local Assets.xcassets from Build/Mac/Application.icns
            // before Xcode runs so both Development and Shipping/Distribution builds embed the real icon.
            PreBuildSteps.Add(
                "if [ -f \"$(ProjectDir)/Config/Mac/SyncMacAppIcon.command\" ]; then " +
                "/bin/bash \"$(ProjectDir)/Config/Mac/SyncMacAppIcon.command\" || true; fi"
            );
        }
    }
}
