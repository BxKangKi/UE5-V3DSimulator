#include "ShaderLibraryModule.h"
#if WITH_EDITOR
#include "HAL/IConsoleManager.h"
#endif

#include "Interfaces/IPluginManager.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "ShaderCore.h"

#if WITH_EDITOR
#include "Engine/Engine.h"
#include "Materials/MaterialParameterCollection.h"
#include "Misc/CoreDelegates.h"
#include "Misc/PackageName.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/UnrealType.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogShaderLibraryModule, Log, All);

void FShaderLibraryModule::StartupModule()
{
    const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("ShaderLibrary"));
    if (!Plugin.IsValid())
    {
        UE_LOG(LogShaderLibraryModule, Error, TEXT("Unable to locate ShaderLibrary plugin while registering shader source directory."));
        return;
    }

    const FString ShaderDirectory = FPaths::Combine(Plugin->GetBaseDir(), TEXT("Shaders"));
    if (!FPaths::DirectoryExists(ShaderDirectory))
    {
        UE_LOG(LogShaderLibraryModule, Error, TEXT("Shader source directory does not exist: %s"), *ShaderDirectory);
        return;
    }

#if WITH_EDITOR
    {
        TArray<FString> HlslFiles;
        IFileManager::Get().FindFiles(HlslFiles, *FPaths::Combine(ShaderDirectory, TEXT("*.hlsl")), true, false);
        for (const FString& FileName : HlslFiles)
        {
            const FString HlslPath = FPaths::Combine(ShaderDirectory, FileName);
            const FString UshPath = FPaths::ChangeExtension(HlslPath, TEXT("ush"));
            TArray<uint8> SrcBytes, DstBytes;
            if (FFileHelper::LoadFileToArray(SrcBytes, *HlslPath))
            {
                if (!FFileHelper::LoadFileToArray(DstBytes, *UshPath) || SrcBytes != DstBytes)
                {
                    FFileHelper::SaveArrayToFile(SrcBytes, *UshPath);
                }
            }
        }
    }
#endif
    AddShaderSourceDirectoryMapping(TEXT("/Plugin/ShaderLibrary"), ShaderDirectory);
#if WITH_EDITOR
    // Asset mutation is strictly on-demand via console command V3D.UpgradeShaderLibraryMPC
    // instead of running automatically on every editor startup.
    UpgradeMpcCommand = IConsoleManager::Get().RegisterConsoleCommand(
        TEXT("V3D.UpgradeShaderLibraryMPC"),
        TEXT("Upgrades and saves /ShaderLibrary/MPC_ShaderLibrary with required weather/water parameters."),
        FConsoleCommandDelegate::CreateRaw(this, &FShaderLibraryModule::EnsureShaderLibraryParameters),
        ECVF_Default);
#endif
    UE_LOG(LogShaderLibraryModule, Log, TEXT("Registered shader source mapping /Plugin/ShaderLibrary -> %s"), *ShaderDirectory);
}

void FShaderLibraryModule::ShutdownModule()
{
#if WITH_EDITOR
    FCoreDelegates::GetOnPostEngineInit().Remove(PostEngineInitHandle);
    if (UpgradeMpcCommand)
    {
        IConsoleManager::Get().UnregisterConsoleObject(UpgradeMpcCommand);
        UpgradeMpcCommand = nullptr;
    }
#endif
}

#if WITH_EDITOR
void FShaderLibraryModule::EnsureShaderLibraryParameters()
{
    if (!GIsEditor) return;
    UMaterialParameterCollection* Collection = LoadObject<UMaterialParameterCollection>(
        nullptr, TEXT("/ShaderLibrary/MPC_ShaderLibrary.MPC_ShaderLibrary"));
    if (!Collection)
    {
        UE_LOG(LogShaderLibraryModule, Error, TEXT("MPC_ShaderLibrary could not be loaded."));
        return;
    }

    const FName ParameterName(TEXT("MaxRenderDistance"));
    const FName RemovedParameter(TEXT("CelShadowSteps"));
    const bool bRemoveCel = Collection->GetParameterId(RemovedParameter).IsValid();

    const TPair<FName, float> RequiredScalars[] = {
        { ParameterName, 819200.0f },
        { FName(TEXT("SkyboxCloudEnabled")), 1.0f },
        { FName(TEXT("SkyboxCloudDensity")), 1.0f },
        { FName(TEXT("SkyboxCloudSpeed")), 0.25f }
    };
    bool bAddScalars = false;
    for (const auto& Entry : RequiredScalars)
    {
        if (!Collection->GetParameterId(Entry.Key).IsValid())
        {
            bAddScalars = true;
            break;
        }
    }

    const TPair<FName, FLinearColor> RequiredVectors[] = {
        { FName(TEXT("FoliageInteractor0")), FLinearColor(0.0f, 0.0f, 0.0f, 0.0f) },
        { FName(TEXT("FoliageInteractor1")), FLinearColor(0.0f, 0.0f, 0.0f, 0.0f) },
        { FName(TEXT("FoliageInteractor2")), FLinearColor(0.0f, 0.0f, 0.0f, 0.0f) },
        { FName(TEXT("FoliageInteractor3")), FLinearColor(0.0f, 0.0f, 0.0f, 0.0f) },
        { FName(TEXT("SkyboxCloudStrength")), FLinearColor(0.55f, 0.35f, 0.20f, 0.15f) }
    };
    bool bAddVectors = false;
    for (const auto& Entry : RequiredVectors)
    {
        if (!Collection->GetParameterId(Entry.Key).IsValid())
        {
            bAddVectors = true;
            break;
        }
    }

    if (!bAddScalars && !bRemoveCel && !bAddVectors) return;

    Collection->Modify();
    if (bAddScalars || bRemoveCel)
    {
        FProperty* ScalarProperty = FindFProperty<FProperty>(UMaterialParameterCollection::StaticClass(),
            GET_MEMBER_NAME_CHECKED(UMaterialParameterCollection, ScalarParameters));
        Collection->PreEditChange(ScalarProperty);
        Collection->ScalarParameters.RemoveAll([RemovedParameter](const FCollectionScalarParameter& Item)
            { return Item.ParameterName == RemovedParameter; });
        for (const auto& Entry : RequiredScalars)
        {
            if (Collection->GetParameterId(Entry.Key).IsValid()) continue;
            FCollectionScalarParameter Parameter;
            Parameter.ParameterName = Entry.Key;
            Parameter.DefaultValue = Entry.Value;
            Parameter.Id = FGuid::NewGuid();
            Collection->ScalarParameters.Add(Parameter);
        }
        FPropertyChangedEvent Event(ScalarProperty, EPropertyChangeType::ValueSet);
        Collection->PostEditChangeProperty(Event);
    }

    if (bAddVectors)
    {
        FProperty* VectorProperty = FindFProperty<FProperty>(UMaterialParameterCollection::StaticClass(),
            GET_MEMBER_NAME_CHECKED(UMaterialParameterCollection, VectorParameters));
        Collection->PreEditChange(VectorProperty);
        for (const auto& Entry : RequiredVectors)
        {
            if (Collection->GetParameterId(Entry.Key).IsValid()) continue;
            FCollectionVectorParameter VecParam;
            VecParam.ParameterName = Entry.Key;
            VecParam.DefaultValue = Entry.Value;
            VecParam.Id = FGuid::NewGuid();
            Collection->VectorParameters.Add(VecParam);
        }
        FPropertyChangedEvent Event(VectorProperty, EPropertyChangeType::ValueSet);
        Collection->PostEditChangeProperty(Event);
    }

    Collection->MarkPackageDirty();

    UPackage* Package = Collection->GetOutermost();
    const FString Filename = FPackageName::LongPackageNameToFilename(
        Package->GetName(), FPackageName::GetAssetPackageExtension());
    FSavePackageArgs SaveArgs;
    SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
    SaveArgs.SaveFlags = SAVE_NoError;
    if (!UPackage::SavePackage(Package, Collection, *Filename, SaveArgs))
    {
        UE_LOG(LogShaderLibraryModule, Error,
            TEXT("MPC_ShaderLibrary was updated but %s could not be saved. Make the plugin asset writable and save it before cooking."),
            *Filename);
        return;
    }
    UE_LOG(LogShaderLibraryModule, Log, TEXT("Updated MPC_ShaderLibrary parameters in %s."), *Filename);
}
#endif

IMPLEMENT_MODULE(FShaderLibraryModule, ShaderLibrary)
