// Copyright © 2026 BxKangKi. Licensed under the MIT License.
using UnrealBuildTool;

public class V3DSimulatorEditor : ModuleRules
{
    public V3DSimulatorEditor(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        bUseUnity = true;
        PublicDependencyModuleNames.AddRange(new[]
        {
            "Core", "CoreUObject", "Engine", "UMG", "UnrealEd", "UMGEditor"
        });
        PrivateDependencyModuleNames.AddRange(new[]
        {
            "V3DSimulator", "V3DRuntime", "Slate", "SlateCore", "ToolMenus", "BlueprintGraph", "AnimGraph", "KismetCompiler", "MaterialEditor", "Niagara", "NiagaraEditor", "AssetRegistry", "DeveloperToolSettings"
        });
    }
}
