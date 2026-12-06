// Copyright © 2026 BxKangKi. Licensed under the MIT License.
using UnrealBuildTool;

public class V3DSimulatorEditor : ModuleRules
{
    public V3DSimulatorEditor(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        bUseUnity = true;
        OverridePackageType = PackageOverrideType.GameUncookedOnly;

        PublicDependencyModuleNames.AddRange(new[]
        {
            "Core", "CoreUObject", "Engine", "UMG", "AnimGraph"
        });
        PrivateDependencyModuleNames.AddRange(new[]
        {
            "V3DSimulator", "V3DRuntime", "Slate", "SlateCore",
            "BlueprintGraph", "AnimGraphRuntime"
        });

        if (Target.bBuildEditor)
        {
            PublicDependencyModuleNames.AddRange(new[]
            {
                "UnrealEd", "UMGEditor"
            });
            PrivateDependencyModuleNames.AddRange(new[]
            {
                "ToolMenus", "KismetCompiler"
            });
        }
    }
}
