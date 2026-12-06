// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#include "System/ProjectEditorDocument.h"
#include "System/ProjectWorkspace.h"
#include "System/ProjectRepository.h"
#include "System/ProjectConfig.h"
#include "System/ProjectScripts.h"
#include "Format/v3d.h"
#include "Script/V3DLuaVM.h"
#include "System/SafeFileIO.h"
#include "System/SourceModelImport.h"
#include "System/JsonMetadata.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/V3DSimulatorGameInstance.h"
#include "Engine/Engine.h"
#include "Simulator/ModelDefinitionJson.h"
#include "Simulator/SoundDefinitionJson.h"
#include "Character/CharacterBoneSchema.h"
#include "World/WorldData.h"
#include "World/WorldEnvironmentConfig.h"
#include "World/WorldFogConfig.h"
#include "Misc/FileHelper.h"
#include "HAL/FileManager.h"
#include "Async/ParallelFor.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "ProjectEditorSchemaData.inl"

namespace
{
    FString BuildEditorSchemaJson()
    {
        FString Combined;
        for (const TCHAR* Part : EditorSchemaJsonParts)
        {
            Combined += Part;
        }
        return Combined;
    }

    const TSharedPtr<FJsonObject>& EditorTemplates()
    {
        static thread_local const FSafeJsonLoadResult Templates =
            FSafeFileIO::ParseJsonText(BuildEditorSchemaJson(), TEXT("Editor schema"));
        return Templates.JsonObject;
    }

    TSharedPtr<FJsonValue> CloneValue(const TSharedPtr<FJsonValue>& Value)
    {
        return Value.IsValid() ? FJsonValue::Duplicate(Value) : MakeShared<FJsonValueNull>();
    }
}

TSharedPtr<FJsonObject> V3DProjectEditor::CloneObject(const TSharedPtr<FJsonObject>& Object)
{
    if (!Object) return nullptr;
    auto Result = MakeShared<FJsonObject>();
    for (const auto& Pair : Object->Values) Result->SetField(FString(*Pair.Key), CloneValue(Pair.Value));
    return Result;
}

FString V3DProjectEditor::Serialize(const TSharedPtr<FJsonObject>& Json)
{
    FString Text;
    if (Json.IsValid()) FJsonSerializer::Serialize(Json.ToSharedRef(), TJsonWriterFactory<>::Create(&Text));
    return Text;
}

FString V3DProjectEditor::DefaultLuaTemplate(const FString& ScriptName)
{
    (void)ScriptName;
    return FString();
}

bool V3DProjectEditor::IsInsideScriptsDirectory(const FString& Project, const FString& FilePath)
{
    const FString ScriptsDir = FSafeFileIO::NormalizeFilePath(
        FPaths::Combine(V3DSimulatorProjectWorkspace::ProjectRoot(Project), TEXT("scripts")));
    const FString NormPath = FSafeFileIO::NormalizeFilePath(FilePath);
    return !ScriptsDir.IsEmpty() && NormPath.StartsWith(ScriptsDir + TEXT("/"), ESearchCase::IgnoreCase);
}

bool V3DProjectEditor::DeleteLua(const FV3DEditorDocument& Doc, const FString& Project, FString& Error)
{
    Error.Reset();
    if (!Doc.bIsLuaScript)
    {
        Error = TEXT("Only Lua script files inside scripts/ can be deleted here.");
        return false;
    }
    const FString NormPath = FSafeFileIO::NormalizeFilePath(Doc.Path);
    if (!IsInsideScriptsDirectory(Project, NormPath) || !NormPath.EndsWith(TEXT(".lua"), ESearchCase::IgnoreCase))
    {
        Error = TEXT("Lua scripts can only be managed inside the project's scripts/ folder.");
        return false;
    }
    if (!Doc.bNewFile && IFileManager::Get().FileExists(*NormPath))
    {
        if (!IFileManager::Get().Delete(*NormPath, false, true, true))
        {
            Error = TEXT("Could not delete Lua file: ") + Doc.Label;
            return false;
        }
    }
    return true;
}

bool V3DProjectEditor::Discover(const FString& Project, TArray<TSharedPtr<FV3DEditorDocument>>& Documents, FString& Error)
{
    FString Safe;
    if (!V3DSimulatorProjectWorkspace::NormalizeProjectName(Project, Safe) || Project != Safe)
    { Error = TEXT("Invalid project name."); return false; }
    FV3DSimulatorProjectConfig Config;
    if (!V3DSimulatorProjectRepository::LoadProject(Project, Config, nullptr, Error)) return false;
    const FString Root = V3DSimulatorProjectWorkspace::ProjectRoot(Project);
    const FString Resources = V3DSimulatorProjectWorkspace::ProjectResourcesRoot(Project);
    TArray<FString> AllResourceFiles;
    IFileManager::Get().FindFilesRecursive(AllResourceFiles, *Resources, TEXT("*.*"), true, false);
    TMap<FString, FString> Sources;
    Sources.Reserve(AllResourceFiles.Num());
    TArray<FString> JsonFiles;
    JsonFiles.Reserve(AllResourceFiles.Num() + 8);
    TSet<FString> ExistingJsonKeys;
    ExistingJsonKeys.Reserve(AllResourceFiles.Num());
    TArray<FString> ModelSources;
    TArray<FString> SoundSources;
    TArray<FString> ImageSources;

    for (const FString& Path : AllResourceFiles)
    {
        const FString Ext = FPaths::GetExtension(Path).ToLower();
        if (Ext == TEXT("json"))
        {
            const FString NormJson = FSafeFileIO::NormalizeFilePath(Path);
            ExistingJsonKeys.Add(NormJson.ToLower());
            JsonFiles.Add(NormJson);
        }
        else if (V3DSourceModelImport::IsModelSource(Path) || Ext == TEXT("wav") || V3DSimulatorAssetTypes::IsImageExtension(Ext))
        {
            const FString SiblingJson = FSafeFileIO::NormalizeFilePath(FPaths::ChangeExtension(Path, TEXT("json")));
            const FString Key = SiblingJson.ToLower();
            if (Sources.Contains(Key)) { Error = TEXT("Two resources share a JSON basename: ") + Path; return false; }
            Sources.Add(Key, Path);
            if (V3DSourceModelImport::IsModelSource(Path)) ModelSources.Add(Path);
            else if (Ext == TEXT("wav")) SoundSources.Add(Path);
            else ImageSources.Add(Path);
        }
    }
    if (Sources.Num() > 4096) { Error = TEXT("Editor limit: 4096 resource definitions per project."); return false; }

    // Only create missing sibling JSON files (avoids rescanning resources/ and re-reading existing JSONs).
    const EModelDefinitionType DefaultModelType = (Config.ProjectType == EV3DSimulatorProjectType::World)
        ? EModelDefinitionType::Static : EModelDefinitionType::Dynamic;
    auto EnsureMissingSibling = [&](const TArray<FString>& AssetPaths, EAssetDefinitionType AssetType)
    {
        for (const FString& AssetPath : AssetPaths)
        {
            const FString SiblingJson = FSafeFileIO::NormalizeFilePath(FPaths::ChangeExtension(AssetPath, TEXT("json")));
            const FString Key = SiblingJson.ToLower();
            if (!ExistingJsonKeys.Contains(Key))
            {
                bool bCreated = false;
                FString EnsureErr;
                if (V3DSimulatorJsonMetadataNormalizer::EnsureAssetJson(
                    SiblingJson, FPaths::GetBaseFilename(AssetPath),
                    AssetType, DefaultModelType, bCreated, EnsureErr))
                {
                    ExistingJsonKeys.Add(Key);
                    JsonFiles.Add(SiblingJson);
                }
            }
        }
    };
    EnsureMissingSibling(ModelSources, EAssetDefinitionType::Model);
    EnsureMissingSibling(SoundSources, EAssetDefinitionType::Sound);
    EnsureMissingSibling(ImageSources, EAssetDefinitionType::Image);

    JsonFiles.Sort();
    JsonFiles.Insert(FSafeFileIO::NormalizeFilePath(V3DSimulatorProjectWorkspace::ConfigPath(Project)), 0);
    const FString EnvPath = FSafeFileIO::NormalizeFilePath(FPaths::Combine(Root, FV3DWorldFogConfig::MemberName()));
    if (Config.ProjectType == EV3DSimulatorProjectType::World) JsonFiles.Add(EnvPath);
    for (int32 I = 0; I < FV3DProjectScripts::ConfigCount; ++I)
    {
        JsonFiles.Add(FSafeFileIO::NormalizeFilePath(FPaths::Combine(Root, FV3DProjectScripts::MemberName(I))));
    }
    if (JsonFiles.Num() > 4101) { Error = TEXT("Too many editor documents."); return false; }

    // Pre-check file sizes and allocate slots for lock-free parallel disk read + JSON parse (single read per file).
    int64 TotalBytes = 0;
    for (const FString& Path : JsonFiles)
    {
        const int64 Bytes = IFileManager::Get().FileSize(*Path);
        if (Bytes > 16ll * 1024 * 1024 || (Bytes > 0 && (TotalBytes += Bytes) > 64ll * 1024 * 1024))
        { Error = TEXT("Editor JSON memory limit exceeded (16 MiB per file, 64 MiB total)."); return false; }
    }

    const FString RootPrefix = Root / TEXT("");
    TArray<TSharedPtr<FV3DEditorDocument>> LoadedJsonDocs;
    LoadedJsonDocs.SetNum(JsonFiles.Num());
    ParallelFor(JsonFiles.Num(), [&](int32 Idx)
    {
        const FString& Path = JsonFiles[Idx];
        const bool bEnvironment = Path.Equals(EnvPath, ESearchCase::IgnoreCase);
        auto Doc = MakeShared<FV3DEditorDocument>();
        Doc->Path = Path;
        Doc->Label = Path;
        FPaths::MakePathRelativeTo(Doc->Label, *RootPrefix);
        if (const FString* Source = Sources.Find(Doc->Path.ToLower())) Doc->SourcePath = *Source;

        if (!FFileHelper::LoadFileToString(Doc->DiskText, *Path))
        {
            if (bEnvironment)
            {
                Doc->Json = FV3DWorldFogConfig().ToJson();
                Doc->bNewFile = Doc->bDirty = true;
                LoadedJsonDocs[Idx] = MoveTemp(Doc);
                return;
            }
            int32 ConfigIndex = INDEX_NONE;
            for (int32 I = 0; I < FV3DProjectScripts::ConfigCount; ++I)
            {
                if (Doc->Path.EndsWith(FV3DProjectScripts::MemberName(I))) ConfigIndex = I;
            }
            if (ConfigIndex == INDEX_NONE) return;
            Doc->Json = FSafeFileIO::ParseJsonText(FV3DProjectScripts().Text(ConfigIndex), Doc->Path).JsonObject;
            Doc->bNewFile = Doc->bDirty = true;
            LoadedJsonDocs[Idx] = MoveTemp(Doc);
            return;
        }
        FSafeJsonLimits Limits;
        Limits.MaxFileBytes = 16ll * 1024 * 1024;
        Doc->Json = FSafeFileIO::ParseJsonText(Doc->DiskText, Doc->Path, Limits).JsonObject;
        LoadedJsonDocs[Idx] = MoveTemp(Doc);
    });

    Documents.Reserve(JsonFiles.Num() + 32);
    for (TSharedPtr<FV3DEditorDocument>& Doc : LoadedJsonDocs)
    {
        if (Doc.IsValid()) Documents.Add(MoveTemp(Doc));
    }

    // Discover Lua 5.5 scripts STRICTLY under scripts/ (never in resources/ or root), loaded in parallel.
    TArray<FString> LuaFiles;
    const FString ScriptsDir = FPaths::Combine(Root, TEXT("scripts"));
    if (IFileManager::Get().DirectoryExists(*ScriptsDir))
    {
        IFileManager::Get().FindFilesRecursive(LuaFiles, *ScriptsDir, TEXT("*.lua"), true, false);
    }
    LuaFiles.Sort();
    TArray<TSharedPtr<FV3DEditorDocument>> LoadedLuaDocs;
    LoadedLuaDocs.SetNum(LuaFiles.Num());
    ParallelFor(LuaFiles.Num(), [&](int32 Idx)
    {
        const FString& LuaPath = LuaFiles[Idx];
        const int64 Bytes = IFileManager::Get().FileSize(*LuaPath);
        if (Bytes < 0 || Bytes > v3d::limits::max_script_bytes) return;
        FString SourceText;
        if (!FFileHelper::LoadFileToString(SourceText, *LuaPath)) return;
        auto Doc = MakeShared<FV3DEditorDocument>();
        Doc->Path = FSafeFileIO::NormalizeFilePath(LuaPath);
        Doc->Label = LuaPath;
        FPaths::MakePathRelativeTo(Doc->Label, *RootPrefix);
        Doc->bIsLuaScript = true;
        Doc->DiskText = SourceText;
        Doc->TextContent = MoveTemp(SourceText);
        LoadedLuaDocs[Idx] = MoveTemp(Doc);
    });
    for (TSharedPtr<FV3DEditorDocument>& Doc : LoadedLuaDocs)
    {
        if (Doc.IsValid()) Documents.Add(MoveTemp(Doc));
    }
    return !Documents.IsEmpty();
}

bool V3DProjectEditor::Validate(const FV3DEditorDocument& Doc, const FString& Project, FString& Error, const TArray<FV3DEditorDocument>* Batch)
{
    Error.Reset();
    if (Doc.bIsLuaScript)
    {
        if (!IsInsideScriptsDirectory(Project, Doc.Path) || !Doc.Path.EndsWith(TEXT(".lua"), ESearchCase::IgnoreCase))
        {
            Error = TEXT("Lua scripts must reside inside the project's scripts/ folder.");
            return false;
        }
        TArray<uint8> Compiled;
        FString CompileErr;
        if (!FV3DLuaCompiler::CompileSourceToV3DBinary(Doc.TextContent, Doc.Label, Compiled, CompileErr, false))
        {
            Error = FString::Printf(TEXT("Lua compile error (%s): %s"), *Doc.Label, *CompileErr);
            return false;
        }
        return true;
    }
    if (!Doc.Json.IsValid()) { Error = TEXT("Invalid JSON object."); return false; }
    const FString ConfigPath = V3DSimulatorProjectWorkspace::ConfigPath(Project);
    if (Doc.Path == FSafeFileIO::NormalizeFilePath(V3DSimulatorProjectWorkspace::ProjectRoot(Project) / FV3DWorldFogConfig::MemberName()))
    {
        FV3DWorldFogConfig Fog;
        return FV3DWorldFogConfig::Parse(Doc.Json, Fog, Error);
    }
    if (Doc.Path == FSafeFileIO::NormalizeFilePath(ConfigPath))
    {
        FV3DSimulatorProjectConfig C; FV3DEnvironmentConfig E;
        return V3DSimulatorProjectConfig::Parse(Doc.Json, Project, C, Error)
            && FV3DEnvironmentConfig::Parse(Doc.Json, E, Error);
    }
    if (!Doc.SourcePath.IsEmpty())
    {
        if (V3DSourceModelImport::IsModelSource(Doc.SourcePath))
        {
            FModelDefinition Model;
            return ModelDefinitionJson::ValidateDefinition(Doc.Json, Doc.Path, Doc.SourcePath, Model, Error);
        }
        if (V3DSimulatorAssetTypes::IsImageExtension(Doc.SourcePath))
        {
            if (Doc.Json->HasField(TEXT("ModelType"))) { Error = TEXT("Image cannot contain ModelType."); return false; }
            if (Doc.Json->HasField(V3DSimulatorJsonMetadata::ProjectType)) { Error = TEXT("Image cannot contain ProjectType."); return false; }
            FString Value;
            FGuid ParsedId;
            if (!Doc.Json->TryGetStringField(V3DSimulatorJsonMetadata::UUID, Value) || !FGuid::Parse(Value, ParsedId) || !ParsedId.IsValid())
            { Error = TEXT("Image JSON requires a valid UUID."); return false; }
            if (!Doc.Json->TryGetStringField(V3DSimulatorJsonMetadata::Name, Value) || Value.TrimStartAndEnd().IsEmpty())
            { Error = TEXT("Image JSON requires a non-empty Name."); return false; }
            if (!Doc.Json->TryGetStringField(V3DSimulatorJsonMetadata::DisplayName, Value) || Value.TrimStartAndEnd().IsEmpty())
            { Error = TEXT("Image JSON requires a non-empty DisplayName."); return false; }
            if (!V3DSimulatorJsonMetadata::IsSupportedVersion(Doc.Json))
            { Error = TEXT("Image JSON requires integer Version 1."); return false; }
            if (!Doc.Json->TryGetStringField(V3DSimulatorJsonMetadata::AssetType, Value) || !Value.Equals(TEXT("Image"), ESearchCase::IgnoreCase))
            { Error = TEXT("Image JSON AssetType must remain Image."); return false; }
            return true;
        }
        if (Doc.Json->HasField(TEXT("ModelType"))) { Error = TEXT("Sound cannot contain ModelType."); return false; }
        FSoundDefinition Sound;
        return SoundDefinitionJson::ValidateDefinition(Doc.Json, Doc.Path, Doc.SourcePath, Sound, Error);
    }
    for (int32 I = 0; I < FV3DProjectScripts::ConfigCount; ++I)
        if (Doc.Path.EndsWith(FV3DProjectScripts::MemberName(I)))
        {
            FV3DProjectScripts Scripts; FV3DWorldSurfaceConfig Surfaces;
            for (int32 J = 0; J < FV3DProjectScripts::ConfigCount; ++J)
            {
                const FString Path = FSafeFileIO::NormalizeFilePath(FPaths::Combine(V3DSimulatorProjectWorkspace::ProjectRoot(Project), FV3DProjectScripts::MemberName(J)));
                const FV3DEditorDocument* Override = Batch ? Batch->FindByPredicate([&Path](const auto& D) { return D.Path == Path; }) : nullptr;
                if (J == I) Scripts.Text(J) = Serialize(Doc.Json);
                else if (Override) Scripts.Text(J) = Serialize(Override->Json);
                else
                {
                    const auto Loaded = FSafeFileIO::LoadJsonBlocking(Path);
                    if (Loaded.Status == ESafeFileIOStatus::Missing) continue;
                    if (!Loaded.IsSuccess()) { Error = Loaded.Error; return false; }
                    Scripts.Text(J) = Serialize(Loaded.JsonObject);
                }
            }
            TSet<FName> BuiltinPhysNames;
            if (IsInGameThread() && GEngine)
            {
                for (const FWorldContext& Context : GEngine->GetWorldContexts())
                {
                    if (const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(Context.World()))
                    {
                        for (const auto& Pair : Registry->BuiltinPhysicalMaterials)
                        {
                            const FString Trimmed = Pair.Key.TrimStartAndEnd();
                            if (!Trimmed.IsEmpty()) BuiltinPhysNames.Add(FName(*Trimmed));
                        }
                        break;
                    }
                }
            }
            return Scripts.Parse(Surfaces, Error, &BuiltinPhysNames);
        }
    return true;
}

bool V3DProjectEditor::Save(FV3DEditorDocument& Doc, const FString& Project, FString& Error, const TArray<FV3DEditorDocument>* Batch)
{
    if (!Validate(Doc, Project, Error, Batch)) return false;
    const FString Root = FSafeFileIO::NormalizeFilePath(V3DSimulatorProjectWorkspace::ProjectRoot(Project));
    if (Doc.bIsLuaScript)
    {
        if (!IsInsideScriptsDirectory(Project, Doc.Path) || !Doc.Path.EndsWith(TEXT(".lua"), ESearchCase::IgnoreCase))
        {
            Error = TEXT("Lua scripts can only be saved inside scripts/.");
            return false;
        }
    }
    else if (!Doc.Path.StartsWith(Root + TEXT("/")) || !Doc.Path.EndsWith(TEXT(".json"), ESearchCase::IgnoreCase))
    {
        Error = TEXT("Save path is outside the selected project.");
        return false;
    }
    FString Current;
    const bool bExists = IFileManager::Get().FileExists(*Doc.Path);
    if ((Doc.bNewFile && bExists) || (!Doc.bNewFile && (!FFileHelper::LoadFileToString(Current, *Doc.Path) || Current != Doc.DiskText)))
    { Error = TEXT("File changed outside Editor. Reload before saving: ") + Doc.Label; return false; }
    if (Doc.bNewFile && !IFileManager::Get().MakeDirectory(*FPaths::GetPath(Doc.Path), true))
    { Error = TEXT("Could not create document directory."); return false; }
    if (Doc.bIsLuaScript)
    {
        if (!FFileHelper::SaveStringToFile(Doc.TextContent, *Doc.Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
        {
            Error = TEXT("Could not save Lua script file: ") + Doc.Label;
            return false;
        }
    }
    else
    {
        const auto Written = FSafeFileIO::SaveJsonBlocking(Doc.Json.ToSharedRef(), Doc.Path);
        if (!Written.IsSuccess()) { Error = Written.Error; return false; }
    }
    FFileHelper::LoadFileToString(Doc.DiskText, *Doc.Path);
    if (Doc.bIsLuaScript) Doc.TextContent = Doc.DiskText;
    Doc.bDirty = Doc.bNewFile = false;
    return true;
}

TSharedPtr<FJsonObject> V3DProjectEditor::Suggestions(const FV3DEditorDocument& Doc)
{
    if (Doc.Label == FV3DWorldFogConfig::MemberName()) return FV3DWorldFogConfig().ToJson();
    auto Result = MakeShared<FJsonObject>();
    const auto& Templates = EditorTemplates();
    if (!Templates.IsValid() || !Doc.Json.IsValid()) return Result;
    auto Merge = [&Result, &Templates](const TCHAR* Key)
    {
        const TSharedPtr<FJsonObject>* Part = nullptr;
        if (Templates->TryGetObjectField(Key, Part))
            for (const auto& Pair : (*Part)->Values) Result->SetField(FString(Pair.Key), CloneValue(Pair.Value));
    };
    if (Doc.Path.EndsWith(TEXT("configs/physmats.json"))) Merge(TEXT("MaterialsScript"));
    if (Doc.Path.EndsWith(TEXT("configs/sounds.json"))) Merge(TEXT("SoundsScript"));
    FString Type, Subtype, Project;
    Doc.Json->TryGetStringField(TEXT("AssetType"), Type);
    Doc.Json->TryGetStringField(TEXT("ProjectType"), Project);
    const bool bIsProjectConfig = Doc.Path.EndsWith(TEXT("project.json"), ESearchCase::IgnoreCase) || !Project.IsEmpty();
    if (bIsProjectConfig)
    {
        const FString EffectiveProjectType = Project.IsEmpty() ? TEXT("World") : Project;
        Result->SetStringField(TEXT("UUID"), FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower));
        Result->SetNumberField(TEXT("Version"), V3DSimulatorJsonMetadata::SchemaVersion);
        Result->SetStringField(TEXT("ProjectType"), EffectiveProjectType);
        Result->SetStringField(TEXT("Name"), TEXT("Project"));
        Result->SetStringField(TEXT("Notes"), TEXT(""));
        Result->SetBoolField(TEXT("bAutoDetectLinkedInstances"), false);
        Result->SetBoolField(TEXT("bBuildLumenCards"), true);
        Result->SetBoolField(TEXT("bBuildNavMesh"), true);
        Result->SetArrayField(TEXT("RequiredModules"), TArray<TSharedPtr<FJsonValue>>());
        if (EffectiveProjectType == TEXT("World"))
        {
            Merge(TEXT("World"));
            Result->SetStringField(TEXT("WorldName"), TEXT("World"));
            Result->SetObjectField(TEXT("Cloud"), FLevelCloudSettings().ToJson());
            Result->SetObjectField(TEXT("Weather"), FLevelWeatherSettings().ToJson());
            Result->SetObjectField(TEXT("Gameplay"), FLevelGameplaySettings().ToJson());
        }
    }
    else if (!Type.IsEmpty() || !Doc.SourcePath.IsEmpty())
    {
        Result->SetStringField(TEXT("UUID"), FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower));
        Result->SetStringField(TEXT("Name"), FPaths::GetBaseFilename(Doc.Path));
        Result->SetStringField(TEXT("DisplayName"), FPaths::GetBaseFilename(Doc.Path));
        Result->SetNumberField(TEXT("Version"), V3DSimulatorJsonMetadata::SchemaVersion);
        const FString DefaultAssetType = (!Doc.SourcePath.IsEmpty() && V3DSimulatorAssetTypes::IsImageExtension(Doc.SourcePath))
            ? TEXT("Image")
            : ((!Doc.SourcePath.IsEmpty() && FPaths::GetExtension(Doc.SourcePath).Equals(TEXT("wav"), ESearchCase::IgnoreCase))
                ? TEXT("Sound") : TEXT("Model"));
        const FString EffectiveAssetType = Type.IsEmpty() ? DefaultAssetType : Type;
        Result->SetStringField(TEXT("AssetType"), EffectiveAssetType);
        if (EffectiveAssetType == TEXT("Model"))
        {
            Merge(TEXT("Model"));
            Doc.Json->TryGetStringField(TEXT("ModelType"), Subtype);
            Result->SetStringField(TEXT("ModelType"), Subtype.IsEmpty() ? TEXT("Static") : Subtype);
            if (Subtype.IsEmpty() || Subtype == TEXT("Static"))
            {
                Merge(TEXT("Static"));
                Merge(TEXT("Gravity"));
            }
            else if (Subtype == TEXT("Dynamic"))
            {
                FString DynamicType, ItemType, VehicleType;
                Doc.Json->TryGetStringField(TEXT("DynamicType"), DynamicType);
                Doc.Json->TryGetStringField(TEXT("ItemType"), ItemType);
                Doc.Json->TryGetStringField(TEXT("VehicleType"), VehicleType);
                const FString EffectiveDynamicType = DynamicType.IsEmpty() ? TEXT("Prop") : DynamicType;
                Result->SetStringField(TEXT("DynamicType"), EffectiveDynamicType);

                if (EffectiveDynamicType == TEXT("Humanoid"))
                {
                    Result->SetBoolField(TEXT("IsPlayer"), true);
                    auto Bones = MakeShared<FJsonObject>();
                    for (const auto& Key : CharacterBoneSchema::GetRequiredKeys()) Bones->SetStringField(Key.ToString(), Key.ToString());
                    for (const auto& Key : CharacterBoneSchema::GetOptionalKeys()) Bones->SetStringField(Key.ToString(), TEXT(""));
                    Result->SetObjectField(TEXT("Bones"), Bones);
                    Merge(TEXT("CharacterInteraction"));
                }
                else
                {
                    Merge(TEXT("Dynamic"));
                    Merge(TEXT("Gravity"));
                    if (EffectiveDynamicType == TEXT("Prop")
                        || EffectiveDynamicType == TEXT("Vehicle")
                        || EffectiveDynamicType == TEXT("Train")
                        || EffectiveDynamicType == TEXT("Item"))
                    {
                        Merge(TEXT("Itemizable"));
                    }
                    if (EffectiveDynamicType == TEXT("Train"))
                    {
                        Merge(TEXT("Train"));
                    }
                    else if (EffectiveDynamicType == TEXT("Vehicle"))
                    {
                        Result->SetStringField(TEXT("VehicleType"), VehicleType.IsEmpty() ? TEXT("Car") : VehicleType);
                        if (VehicleType == TEXT("Train"))
                        {
                            Merge(TEXT("Train"));
                        }
                        else
                        {
                            Merge(TEXT("Vehicle"));
                        }
                    }
                    else if (EffectiveDynamicType == TEXT("Item"))
                    {
                        Result->SetStringField(TEXT("ItemType"), ItemType.IsEmpty() ? TEXT("Misc") : ItemType);
                        Merge(TEXT("Item"));
                        if (ItemType == TEXT("Weapon")) Merge(TEXT("Weapon"));
                    }
                }
            }
        }
    }
    return Result;
}

TSharedPtr<FJsonObject> V3DProjectEditor::EntryTemplate(const FString& Container)
{
    if (Container == TEXT("WeatherProfiles"))
        return FV3DWorldFogConfig::ProfileTemplate();
    static const TMap<FString, FString> Keys = {
        {TEXT("SoundLists"), TEXT("SoundListEntry")}, {TEXT("Events"), TEXT("SoundEventEntry")},
        {TEXT("MeshData"), TEXT("MeshEntry")}, {TEXT("Materials"), TEXT("MaterialEntry")}, {TEXT("Waters"), TEXT("WaterEntry")},
        {TEXT("PhysicalMaterials"), TEXT("PhysicalMaterialEntry")}, {TEXT("FootstepMappings"), TEXT("FootstepEntry")}, {TEXT("WeatherOverrides"), TEXT("FootstepEntry")},
        {TEXT("MaterialPhysicalMappings"), TEXT("MappingEntry")},
        {TEXT("Colliders"), TEXT("ColliderEntry")}, {TEXT("Lights"), TEXT("LightEntry")}};
    const auto* Key = Keys.Find(Container);
    if (!Key) return MakeShared<FJsonObject>();
    const auto& Templates = EditorTemplates();
    const TSharedPtr<FJsonObject>* Entry = nullptr;
    if (Templates.IsValid() && Templates->TryGetObjectField(*Key, Entry)) return CloneObject(*Entry);
    return MakeShared<FJsonObject>();
}

TSet<FString> V3DProjectEditor::RequiredIdentityKeys(const FV3DEditorDocument& Doc)
{
    TSet<FString> Required;
    if (!Doc.Json.IsValid()) return Required;

    Required.Add(TEXT("Version"));

    FString ProjectTypeValue;
    const bool bIsProjectConfig = Doc.Json->TryGetStringField(TEXT("ProjectType"), ProjectTypeValue)
        || Doc.Path.EndsWith(TEXT("project.json"), ESearchCase::IgnoreCase);
    if (bIsProjectConfig)
    {
        Required.Add(TEXT("UUID"));
        Required.Add(TEXT("Name"));
        Required.Add(TEXT("ProjectType"));
        if (ProjectTypeValue.IsEmpty() || ProjectTypeValue == TEXT("World"))
        {
            Required.Add(TEXT("WorldName"));
            Required.Add(TEXT("bAllowProjectAssets"));
        }
        return Required;
    }

    FString AssetTypeValue;
    const bool bIsAssetDoc = Doc.Json->TryGetStringField(TEXT("AssetType"), AssetTypeValue)
        || !Doc.SourcePath.IsEmpty();
    if (bIsAssetDoc)
    {
        Required.Add(TEXT("UUID"));
        Required.Add(TEXT("Name"));
        Required.Add(TEXT("DisplayName"));
        Required.Add(TEXT("AssetType"));
        const bool bIsSound = AssetTypeValue.Equals(TEXT("Sound"), ESearchCase::IgnoreCase)
            || (!Doc.SourcePath.IsEmpty() && FPaths::GetExtension(Doc.SourcePath).Equals(TEXT("wav"), ESearchCase::IgnoreCase));
        const bool bIsImage = AssetTypeValue.Equals(TEXT("Image"), ESearchCase::IgnoreCase)
            || (!Doc.SourcePath.IsEmpty() && V3DSimulatorAssetTypes::IsImageExtension(Doc.SourcePath));
        if (!bIsSound && !bIsImage)
        {
            Required.Add(TEXT("ModelType"));
            FString ModelTypeValue;
            Doc.Json->TryGetStringField(TEXT("ModelType"), ModelTypeValue);
            if (ModelTypeValue == TEXT("Dynamic"))
            {
                Required.Add(TEXT("DynamicType"));
                FString DynamicTypeValue;
                Doc.Json->TryGetStringField(TEXT("DynamicType"), DynamicTypeValue);
                if (DynamicTypeValue == TEXT("Item")) Required.Add(TEXT("ItemType"));
                else if (DynamicTypeValue == TEXT("Vehicle")) Required.Add(TEXT("VehicleType"));
            }
        }
        return Required;
    }

    return Required;
}

int32 V3DProjectEditor::ResetOptionalFields(FV3DEditorDocument& Doc)
{
    if (!Doc.Json.IsValid()) return 0;

    const TSharedPtr<FJsonObject> Defaults = Suggestions(Doc);
    const TSet<FString> Required = RequiredIdentityKeys(Doc);

    TArray<FString> KeysToRemove;
    KeysToRemove.Reserve(Doc.Json->Values.Num());
    for (const auto& Pair : Doc.Json->Values)
    {
        const FString Key(*Pair.Key);
        if (!Required.Contains(Key))
        {
            KeysToRemove.Add(Key);
        }
    }

    for (const FString& Key : KeysToRemove)
    {
        Doc.Json->RemoveField(Key);
    }

    int32 AddedRequired = 0;
    if (Defaults.IsValid())
    {
        for (const FString& ReqKey : Required)
        {
            if (!Doc.Json->HasField(ReqKey))
            {
                if (const auto* DefaultVal = Defaults->Values.Find(*ReqKey); DefaultVal && DefaultVal->IsValid())
                {
                    Doc.Json->SetField(ReqKey, CloneValue(*DefaultVal));
                    ++AddedRequired;
                }
            }
        }
    }

    return KeysToRemove.Num() + AddedRequired;
}

namespace
{
    bool IsDynamicUserMapKey(const FString& Key)
    {
        static const TSet<FString> MapKeys = {
            TEXT("Materials"), TEXT("MeshData"), TEXT("BlendShapes"), TEXT("BlendShapeEvents"),
            TEXT("PhysicalMaterials"), TEXT("SoundLists"), TEXT("Events"), TEXT("FootstepMappings"),
            TEXT("WeatherOverrides"), TEXT("Bones"), TEXT("WeatherProfiles")
        };
        return MapKeys.Contains(Key);
    }

    int32 PruneIncompatibleObjectRecursive(const TSharedPtr<FJsonObject>& Target, const TSharedPtr<FJsonObject>& Schema,
        const TSet<FString>* ExtraAllowedRoot, int32 Depth)
    {
        if (!Target.IsValid() || !Schema.IsValid() || Depth > 8) return 0;
        if (Schema->Values.IsEmpty()) return 0;

        TArray<FString> KeysToRemove;
        for (const auto& Pair : Target->Values)
        {
            const FString Key(*Pair.Key);
            const bool bAllowedBySchema = Schema->HasField(Key);
            const bool bAllowedByRoot = (ExtraAllowedRoot != nullptr) && ExtraAllowedRoot->Contains(Key);
            if (!bAllowedBySchema && !bAllowedByRoot)
            {
                KeysToRemove.Add(Key);
            }
        }

        for (const FString& Key : KeysToRemove)
        {
            Target->RemoveField(Key);
        }

        int32 Removed = KeysToRemove.Num();
        for (const auto& Pair : Target->Values)
        {
            const FString Key(*Pair.Key);
            if (IsDynamicUserMapKey(Key)) continue;
            if (!Pair.Value.IsValid() || Pair.Value->Type != EJson::Object) continue;
            const TSharedPtr<FJsonObject>* SchemaSub = nullptr;
            if (Schema->TryGetObjectField(Key, SchemaSub) && SchemaSub && SchemaSub->IsValid() && !(*SchemaSub)->Values.IsEmpty())
            {
                Removed += PruneIncompatibleObjectRecursive(Pair.Value->AsObject(), *SchemaSub, nullptr, Depth + 1);
            }
        }
        return Removed;
    }
}

int32 V3DProjectEditor::RemoveIncompatibleFields(FV3DEditorDocument& Doc)
{
    if (!Doc.Json.IsValid()) return 0;

    const TSharedPtr<FJsonObject> Schema = Suggestions(Doc);
    if (!Schema.IsValid() || Schema->Values.IsEmpty()) return 0;

    const TSet<FString> Required = RequiredIdentityKeys(Doc);
    int32 Removed = PruneIncompatibleObjectRecursive(Doc.Json, Schema, &Required, 0);

    // AllowedModules is only valid on project.json when bAllowProjectAssets is enabled.
    if (Doc.Json->HasField(TEXT("AllowedModules")))
    {
        bool bAllowExternal = false;
        if (!Doc.Json->TryGetBoolField(TEXT("bAllowProjectAssets"), bAllowExternal) || !bAllowExternal)
        {
            Doc.Json->RemoveField(TEXT("AllowedModules"));
            ++Removed;
        }
    }

    return Removed;
}
