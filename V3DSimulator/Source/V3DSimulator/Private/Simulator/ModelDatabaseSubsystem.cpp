// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file ModelDatabaseSubsystem.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Simulator/ModelDatabaseSubsystem.h"

#include "Async/ParallelFor.h"
#include "HAL/FileManager.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "System/SourceModelImport.h"
#include "System/ProjectConfig.h"
#include "System/ProjectScripts.h"
#include "System/ProjectTypes.h"
#include "System/ProjectWorkspace.h"
#include "System/SafeFileIO.h"
#include "System/SimulatorPaths.h"
#include "System/SimulatorFileServices.h"
#include "Simulator/SoundDefinitionJson.h"

namespace ModelDatabasePrivate
{
    /** Fixed-width GUID lexical order without allocating two temporary strings per comparison. */
    bool IsGuidLess(const FGuid& Left, const FGuid& Right)
    {
        if (Left.A != Right.A) return Left.A < Right.A;
        if (Left.B != Right.B) return Left.B < Right.B;
        if (Left.C != Right.C) return Left.C < Right.C;
        return Left.D < Right.D;
    }

    struct FDatabaseBuildResult
    {
        TMap<FGuid, FModelDefinition> Definitions;
        TMap<FGuid, FSoundDefinition> SoundDefinitions;
        TMap<FGuid, FString> SourceDefinitionJson;
        TMap<FGuid, FString> SourceSoundDefinitionJson;
        TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> ArchiveReader;
        TMap<FGuid, TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe>> ModelArchiveReaders;
        TMap<FGuid, TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe>> SoundArchiveReaders;
        TArray<FV3DMountedModuleInfo> MountedModules;
        TMap<FGuid, FGuid> ModelOwnerModule;
        TMap<FGuid, FGuid> SoundOwnerModule;
        bool bHasAuthoringScripts = false;
        FString Error;
    };

    struct FParsedDefinitionResult
    {
        FModelDefinition Definition;
        FString DefinitionJson;
        FString Error;
        bool bValid = false;
    };

    struct FParsedSoundDefinitionResult
    {
        FSoundDefinition Definition;
        FString DefinitionJson;
        FString Error;
        bool bValid = false;
    };

    void AppendError(FString& InOutError, const FString& Error)
    {
        if (Error.IsEmpty()) return;
        if (!InOutError.IsEmpty()) InOutError += TEXT("; ");
        InOutError += Error;
    }

    void ResolveHumanoidIsPlayerFromArchive(
        const TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe>& Reader,
        FModelDefinition& Definition)
    {
        if (!Definition.IsHumanoid())
        {
            Definition.bIsPlayer = false;
            return;
        }
        Definition.bIsPlayer = true;
        if (!Reader.IsValid())
        {
            return;
        }
        TMap<FString, FString> UnusedBones;
        FString DefinitionJson;
        FString DefError;
        if (!Reader->ReadModelDefinition(Definition.UUID, UnusedBones, DefinitionJson, DefError)
            || DefinitionJson.IsEmpty())
        {
            return;
        }
        FSafeJsonLimits Limits;
        Limits.MaxFileBytes = 8ll * 1024ll * 1024ll;
        Limits.MaxDepth = 32;
        Limits.MaxValues = 32768;
        const FSafeJsonLoadResult Parsed = FSafeFileIO::ParseJsonText(
            DefinitionJson, Definition.JsonPath, Limits);
        if (Parsed.IsSuccess() && Parsed.JsonObject.IsValid())
        {
            bool bParsedIsPlayer = true;
            if (Parsed.JsonObject->TryGetBoolField(TEXT("IsPlayer"), bParsedIsPlayer))
            {
                Definition.bIsPlayer = bParsedIsPlayer;
            }
        }
    }

    void LoadBuiltArchive(const FString& RequestedRoot, FDatabaseBuildResult& Result)
    {
        const FString ArchivePath = FGWorldArchive::ResolveWorldArchivePath(RequestedRoot);
        Result.ArchiveReader = FGWorldArchiveReader::Open(ArchivePath, Result.Error);
        if (!Result.ArchiveReader.IsValid()) return;

        TArray<FGWorldModelRecord> Records;
        TArray<FGWorldSoundRecord> SoundRecords;
        Result.ArchiveReader->GetRecords(Records);
        Result.ArchiveReader->GetSoundRecords(SoundRecords);
        if (Records.IsEmpty() && SoundRecords.IsEmpty())
        {
            Result.ArchiveReader.Reset();
            Result.Error = TEXT("the .v3d archive contains no assets");
            return;
        }
        for (FGWorldModelRecord& Record : Records)
        {
            ResolveHumanoidIsPlayerFromArchive(Result.ArchiveReader, Record.Definition);
            const FGuid UUID = Record.Definition.UUID;
            Result.Definitions.Add(UUID, MoveTemp(Record.Definition));
            Result.ModelArchiveReaders.Add(UUID, Result.ArchiveReader);
        }
        for (FGWorldSoundRecord& Record : SoundRecords)
        {
            const FGuid UUID = Record.Definition.UUID;
            if (Result.Definitions.Contains(UUID) || Result.SoundDefinitions.Contains(UUID))
            {
                Result.Error = FString::Printf(TEXT("duplicate asset UUID in .v3d archive: %s"), *UUID.ToString());
                Result.ArchiveReader.Reset();
                return;
            }
            Result.SoundDefinitions.Add(UUID, MoveTemp(Record.Definition));
            Result.SoundArchiveReaders.Add(UUID, Result.ArchiveReader);
        }
    }

    bool ParseArchiveProjectConfig(
        const TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe>& Reader,
        const FString& FallbackName,
        FV3DSimulatorProjectConfig& OutConfig,
        FString& OutError)
    {
        OutConfig = FV3DSimulatorProjectConfig();
        OutError.Reset();
        if (!Reader.IsValid())
        {
            OutError = TEXT("Archive reader is invalid.");
            return false;
        }
        FString ConfigText;
        if (!Reader->ReadWorldConfig(ConfigText, OutError)) return false;
        FSafeJsonLimits Limits;
        Limits.MaxFileBytes = 64ll * 1024ll * 1024ll;
        Limits.MaxDepth = 32;
        Limits.MaxValues = 131072;
        Limits.MaxContainerEntries = 65536;
        Limits.MaxStringCharacters = 32768;
        Limits.bAllowBackupRecovery = false;
        const FSafeJsonLoadResult Parsed = FSafeFileIO::ParseJsonText(
            ConfigText, Reader->GetArchivePath() + TEXT("#project.json"), Limits);
        if (!Parsed.IsSuccess() || !Parsed.JsonObject.IsValid())
        {
            OutError = Parsed.Error.IsEmpty() ? TEXT("Archive project.json is invalid.") : Parsed.Error;
            return false;
        }
        return V3DSimulatorProjectConfig::Parse(
            Parsed.JsonObject, FallbackName, OutConfig, OutError);
    }

    TArray<FGuid> ParseGuidList(const TArray<FString>& Strings)
    {
        TArray<FGuid> Out;
        Out.Reserve(Strings.Num());
        for (const FString& Text : Strings)
        {
            FGuid Parsed;
            if (FGuid::Parse(Text.TrimStartAndEnd(), Parsed) && Parsed.IsValid())
            {
                Out.AddUnique(Parsed);
            }
        }
        return Out;
    }

    void LoadAllowedProjectArchives(FDatabaseBuildResult& Result,
        const TSharedRef<TAtomic<bool>, ESPMode::ThreadSafe>& Cancellation)
    {
        if (!Result.ArchiveReader.IsValid()) return;

        FV3DSimulatorProjectConfig WorldConfig;
        FString ConfigError;
        if (!ParseArchiveProjectConfig(
                Result.ArchiveReader,
                FPaths::GetBaseFilename(Result.ArchiveReader->GetArchivePath()),
                WorldConfig,
                ConfigError))
        {
            UE_LOG(LogTemp, Warning,
                TEXT("Module archive discovery skipped because the world archive config is invalid: %s"),
                *ConfigError);
            return;
        }

        // Index 0 always describes the loaded world archive itself so Lua modules.* can inspect world + module assets uniformly.
        {
            FV3DMountedModuleInfo WorldInfo;
            WorldInfo.UUID = WorldConfig.UUID;
            WorldInfo.Name = WorldConfig.Name;
            WorldInfo.DisplayName = WorldConfig.GetDisplayName(FPaths::GetBaseFilename(Result.ArchiveReader->GetArchivePath()));
            WorldInfo.ArchivePath = Result.ArchiveReader->GetArchivePath();
            WorldInfo.bIsWorld = true;
            WorldInfo.bIsRequired = true;
            WorldInfo.RequiredModules = ParseGuidList(WorldConfig.RequiredModules);
            WorldInfo.ArchiveReader = Result.ArchiveReader;
            WorldInfo.ModelUUIDs.Reserve(Result.Definitions.Num());
            for (const auto& Pair : Result.Definitions)
            {
                WorldInfo.ModelUUIDs.Add(Pair.Key);
                Result.ModelOwnerModule.Add(Pair.Key, WorldInfo.UUID);
            }
            WorldInfo.SoundUUIDs.Reserve(Result.SoundDefinitions.Num());
            for (const auto& Pair : Result.SoundDefinitions)
            {
                WorldInfo.SoundUUIDs.Add(Pair.Key);
                Result.SoundOwnerModule.Add(Pair.Key, WorldInfo.UUID);
            }
            Result.MountedModules.Add(MoveTemp(WorldInfo));
        }

        const TArray<FGuid> WorldRequiredUuids = ParseGuidList(WorldConfig.RequiredModules);
        const TArray<FGuid> WorldAllowedUuids = ParseGuidList(WorldConfig.AllowedModules);
        if (WorldConfig.ProjectType != EV3DSimulatorProjectType::World
            || (!WorldConfig.bAllowProjectAssets && WorldRequiredUuids.IsEmpty()))
        {
            return;
        }

        const FString ModulesRoot = V3DSimulatorPaths::ModulesRoot();
        if (ModulesRoot.IsEmpty() || !IFileManager::Get().DirectoryExists(*ModulesRoot))
        {
            if (!WorldRequiredUuids.IsEmpty())
            {
                UE_LOG(LogTemp, Warning,
                    TEXT("World declares %d RequiredModules, but V3Ds/Modules directory does not exist: %s"),
                    WorldRequiredUuids.Num(), *ModulesRoot);
            }
            return;
        }

        TArray<FString> ArchiveFiles;
        FGWorldArchive::FindPublishedArchives(ModulesRoot, TEXT(".v3dx"), ArchiveFiles);
        ArchiveFiles.Sort();
        if (ArchiveFiles.Num() > 512)
        {
            UE_LOG(LogTemp, Warning,
                TEXT("V3D module (.v3dx) discovery found %d modules; only the first 512 sorted modules are considered."),
                ArchiveFiles.Num());
            ArchiveFiles.SetNum(512, EAllowShrinking::No);
        }

        struct FCandidateModule
        {
            FGuid UUID;
            FString Path;
            FV3DSimulatorProjectConfig Config;
            TArray<FGuid> RequiredModules;
            TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> Reader;
        };

        TMap<FGuid, FCandidateModule> CandidatesByUuid;
        TArray<FGuid> CandidateOrder;
        CandidatesByUuid.Reserve(ArchiveFiles.Num());
        CandidateOrder.Reserve(ArchiveFiles.Num());

        for (const FString& ArchiveFile : ArchiveFiles)
        {
            if (Cancellation->Load()) return;
            const FString CandidatePath = FSafeFileIO::NormalizeFilePath(FPaths::Combine(ModulesRoot, ArchiveFile));
            if (CandidatePath.IsEmpty()) continue;

            V3dType ProbedType = V3D_TYPE_WORLD;
            FString ProbeError;
            if (!FGWorldArchive::ProbeArchiveType(CandidatePath, ProbedType, ProbeError)
                || ProbedType != V3D_TYPE_MODULE)
            {
                continue;
            }

            FString OpenError;
            TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> Reader =
                FGWorldArchiveReader::Open(CandidatePath, OpenError);
            if (!Reader.IsValid() || !Reader->IsModuleArchive())
            {
                UE_LOG(LogTemp, Warning, TEXT("V3D module (.v3dx) ignored. Path=%s Reason=%s"), *CandidatePath, *OpenError);
                continue;
            }

            FV3DSimulatorProjectConfig PackConfig;
            FString PackConfigError;
            if (!ParseArchiveProjectConfig(Reader, FPaths::GetBaseFilename(ArchiveFile), PackConfig, PackConfigError)
                || !V3DSimulatorProjectBuildPolicy::IsAssetProject(PackConfig.ProjectType)
                || !PackConfig.UUID.IsValid())
            {
                UE_LOG(LogTemp, Warning,
                    TEXT("V3D module (.v3dx) ignored because embedded config is not a valid Module project. Path=%s Reason=%s"),
                    *CandidatePath, *PackConfigError);
                continue;
            }
            if (CandidatesByUuid.Contains(PackConfig.UUID) || PackConfig.UUID == WorldConfig.UUID)
            {
                UE_LOG(LogTemp, Warning,
                    TEXT("Duplicate V3D module UUID %s ignored. Path=%s"),
                    *PackConfig.UUID.ToString(EGuidFormats::DigitsWithHyphensLower), *CandidatePath);
                continue;
            }

            FCandidateModule Candidate;
            Candidate.UUID = PackConfig.UUID;
            Candidate.Path = CandidatePath;
            Candidate.RequiredModules = ParseGuidList(PackConfig.RequiredModules);
            Candidate.Config = MoveTemp(PackConfig);
            Candidate.Reader = MoveTemp(Reader);
            CandidateOrder.Add(Candidate.UUID);
            CandidatesByUuid.Add(Candidate.UUID, MoveTemp(Candidate));
        }

        // Resolve required dependency closure (world RequiredModules + transitive module RequiredModules).
        TSet<FGuid> RequiredSet;
        TSet<FGuid> SelectedSet;
        TArray<FGuid> Queue;
        for (const FGuid& ReqId : WorldRequiredUuids)
        {
            if (!RequiredSet.Contains(ReqId))
            {
                RequiredSet.Add(ReqId);
                SelectedSet.Add(ReqId);
                Queue.Add(ReqId);
            }
        }

        // Add allowed external modules when bAllowProjectAssets is true.
        if (WorldConfig.bAllowProjectAssets)
        {
            if (!WorldAllowedUuids.IsEmpty())
            {
                for (const FGuid& AllowedId : WorldAllowedUuids)
                {
                    if (CandidatesByUuid.Contains(AllowedId) && !SelectedSet.Contains(AllowedId))
                    {
                        SelectedSet.Add(AllowedId);
                        Queue.Add(AllowedId);
                    }
                }
            }
            else
            {
                for (const FGuid& CandId : CandidateOrder)
                {
                    if (!SelectedSet.Contains(CandId))
                    {
                        SelectedSet.Add(CandId);
                        Queue.Add(CandId);
                    }
                }
            }
        }

        for (int32 QueueIdx = 0; QueueIdx < Queue.Num(); ++QueueIdx)
        {
            const FGuid CurrentId = Queue[QueueIdx];
            const FCandidateModule* Cand = CandidatesByUuid.Find(CurrentId);
            if (!Cand)
            {
                if (RequiredSet.Contains(CurrentId))
                {
                    UE_LOG(LogTemp, Warning,
                        TEXT("Required V3D module dependency UUID %s was not found in %s."),
                        *CurrentId.ToString(EGuidFormats::DigitsWithHyphensLower), *ModulesRoot);
                }
                continue;
            }
            for (const FGuid& DepId : Cand->RequiredModules)
            {
                if (RequiredSet.Contains(CurrentId))
                {
                    RequiredSet.Add(DepId);
                }
                if (!SelectedSet.Contains(DepId))
                {
                    SelectedSet.Add(DepId);
                    Queue.Add(DepId);
                }
            }
        }

        // Order selected modules topologically (dependencies before dependents), breaking cycles deterministically.
        TArray<FGuid> MountOrder;
        MountOrder.Reserve(SelectedSet.Num());
        TSet<FGuid> Visited;
        TSet<FGuid> Visiting;
        TFunction<void(const FGuid&)> VisitModule = [&](const FGuid& ModId)
        {
            if (Visited.Contains(ModId) || Visiting.Contains(ModId)) return;
            const FCandidateModule* Cand = CandidatesByUuid.Find(ModId);
            if (!Cand) return;
            Visiting.Add(ModId);
            for (const FGuid& DepId : Cand->RequiredModules)
            {
                if (SelectedSet.Contains(DepId))
                {
                    VisitModule(DepId);
                }
            }
            Visiting.Remove(ModId);
            Visited.Add(ModId);
            MountOrder.Add(ModId);
        };
        for (const FGuid& ReqId : WorldRequiredUuids) VisitModule(ReqId);
        for (const FGuid& CandId : CandidateOrder)
        {
            if (SelectedSet.Contains(CandId)) VisitModule(CandId);
        }

        for (const FGuid& ModId : MountOrder)
        {
            if (Cancellation->Load()) return;
            const FCandidateModule* Cand = CandidatesByUuid.Find(ModId);
            if (!Cand || !Cand->Reader.IsValid()) continue;

            TArray<FGWorldModelRecord> Records;
            TArray<FGWorldSoundRecord> SoundRecords;
            Cand->Reader->GetRecords(Records);
            Cand->Reader->GetSoundRecords(SoundRecords);

            bool bPackValid = true;
            FString RejectReason;
            for (const FGWorldModelRecord& Record : Records)
            {
                if (!Record.Definition.UUID.IsValid()
                    || !V3DSimulatorProjectBuildPolicy::AllowsModelType(Cand->Config.ProjectType, Record.Definition.ModelType))
                {
                    bPackValid = false;
                    RejectReason = TEXT("model type does not match ProjectType");
                    break;
                }
                if (Result.Definitions.Contains(Record.Definition.UUID) || Result.SoundDefinitions.Contains(Record.Definition.UUID))
                {
                    bPackValid = false;
                    RejectReason = FString::Printf(TEXT("model UUID %s collides with an already mounted asset"),
                        *Record.Definition.UUID.ToString(EGuidFormats::DigitsWithHyphensLower));
                    break;
                }
            }
            if (bPackValid)
            {
                for (const FGWorldSoundRecord& Record : SoundRecords)
                {
                    if (!Record.Definition.UUID.IsValid() || Result.Definitions.Contains(Record.Definition.UUID)
                        || Result.SoundDefinitions.Contains(Record.Definition.UUID))
                    {
                        bPackValid = false;
                        RejectReason = TEXT("invalid or duplicate Sound UUID");
                        break;
                    }
                }
            }
            if (!bPackValid)
            {
                UE_LOG(LogTemp, Warning, TEXT("V3D module archive ignored. Path=%s Reason=%s"),
                    *Cand->Path, *RejectReason);
                continue;
            }

            FV3DMountedModuleInfo Info;
            Info.UUID = Cand->UUID;
            Info.Name = Cand->Config.Name;
            Info.DisplayName = Cand->Config.GetDisplayName(FPaths::GetBaseFilename(Cand->Path));
            Info.ArchivePath = Cand->Path;
            Info.bIsWorld = false;
            Info.bIsRequired = RequiredSet.Contains(Cand->UUID);
            Info.RequiredModules = Cand->RequiredModules;
            Info.ArchiveReader = Cand->Reader;
            Info.ModelUUIDs.Reserve(Records.Num());
            Info.SoundUUIDs.Reserve(SoundRecords.Num());

            for (FGWorldModelRecord& Record : Records)
            {
                ResolveHumanoidIsPlayerFromArchive(Cand->Reader, Record.Definition);
                const FGuid UUID = Record.Definition.UUID;
                Result.Definitions.Add(UUID, MoveTemp(Record.Definition));
                Result.ModelArchiveReaders.Add(UUID, Cand->Reader);
                Result.ModelOwnerModule.Add(UUID, Info.UUID);
                Info.ModelUUIDs.Add(UUID);
            }
            for (FGWorldSoundRecord& Record : SoundRecords)
            {
                const FGuid UUID = Record.Definition.UUID;
                Result.SoundDefinitions.Add(UUID, MoveTemp(Record.Definition));
                Result.SoundArchiveReaders.Add(UUID, Cand->Reader);
                Result.SoundOwnerModule.Add(UUID, Info.UUID);
                Info.SoundUUIDs.Add(UUID);
            }

            UE_LOG(LogTemp, Display,
                TEXT("Mounted V3D module archive: %s [UUID=%s] (%d model(s), %d sound(s), required=%s)"),
                *Cand->Path, *Info.UUID.ToString(EGuidFormats::DigitsWithHyphensLower),
                Info.ModelUUIDs.Num(), Info.SoundUUIDs.Num(), Info.bIsRequired ? TEXT("true") : TEXT("false"));
            Result.MountedModules.Add(MoveTemp(Info));
        }
    }

    void ScanAuthoringSources(const FString& RequestedRoot, FDatabaseBuildResult& Result,
        const TSharedRef<TAtomic<bool>, ESPMode::ThreadSafe>& Cancellation)
    {
        // Projects/<Project>/resources is the only authoring asset root. project.json stays one level
        // above it and is never mixed into the recursive asset scan.
        if (Cancellation->Load()) return;
        const FString ProjectRoot = RequestedRoot;
        if (!IFileManager::Get().DirectoryExists(*ProjectRoot))
        {
            Result.Error = FString::Printf(TEXT("Project directory does not exist: %s"), *ProjectRoot);
            return;
        }

        const FString FolderName = FPaths::GetCleanFilename(ProjectRoot);
        const FString ModelRoot = V3DSimulatorProjectWorkspace::ProjectResourcesRoot(FolderName);
        const FString ScriptsDir = FPaths::Combine(ProjectRoot, TEXT("scripts"));
        if (IFileManager::Get().DirectoryExists(*ScriptsDir))
        {
            TArray<FString> LuaFiles;
            IFileManager::Get().FindFilesRecursive(LuaFiles, *ScriptsDir, TEXT("*.lua"), true, false);
            Result.bHasAuthoringScripts = !LuaFiles.IsEmpty();
        }
        if (!IFileManager::Get().DirectoryExists(*ModelRoot))
        {
            if (Result.bHasAuthoringScripts)
            {
                IFileManager::Get().MakeDirectory(*ModelRoot, true);
            }
            else
            {
                Result.Error = FString::Printf(TEXT("Project resources directory does not exist: %s"), *ModelRoot);
                return;
            }
        }

        FV3DSimulatorProjectConfig ProjectConfig;
        FString ProjectConfigError;
        if (!V3DSimulatorProjectConfig::Load(
                FPaths::Combine(ProjectRoot, TEXT("project.json")), FolderName,
                ProjectConfig, nullptr, ProjectConfigError))
        {
            Result.Error = FString::Printf(TEXT("Project config is invalid: %s"), *ProjectConfigError);
            return;
        }

        // Reject cross-category sibling-JSON collisions before generating any file. One basename
        // has exactly one JSON owner, and the rule is case-insensitive so the same project behaves
        // identically on Windows, macOS and Linux.
        TArray<FString> PreflightFiles;
        IFileManager::Get().FindFilesRecursive(PreflightFiles, *ModelRoot, TEXT("*.*"), true, false, false);
        TSet<FString> ModelJsonKeys;
        TSet<FString> SoundJsonKeys;
        for (const FString& Candidate : PreflightFiles)
        {
            if (Cancellation->Load()) return;
            const FString Extension = FPaths::GetExtension(Candidate).ToLower();
            const bool bModel = V3DSourceModelImport::IsModelSource(Candidate);
            if (!bModel && Extension != TEXT("wav")) continue;
            const FString JsonKey = FPaths::ChangeExtension(
                FSafeFileIO::NormalizeFilePath(Candidate), TEXT("json")).ToLower();
            if (JsonKey.IsEmpty()) continue;
            if (bModel)
            {
                if (ModelJsonKeys.Contains(JsonKey))
                {
                    Result.Error = FString::Printf(TEXT("Two model sources cannot share one sibling JSON: %s"), *JsonKey);
                    return;
                }
                ModelJsonKeys.Add(JsonKey);
            }
            else
            {
                if (SoundJsonKeys.Contains(JsonKey))
                {
                    Result.Error = FString::Printf(TEXT("Two sound sources cannot share one sibling JSON: %s"), *JsonKey);
                    return;
                }
                SoundJsonKeys.Add(JsonKey);
            }
        }
        for (const FString& JsonKey : SoundJsonKeys)
        {
            if (ModelJsonKeys.Contains(JsonKey))
            {
                Result.Error = FString::Printf(
                    TEXT("Asset basename collision: a Model and Sound WAV cannot share one sibling JSON: %s"),
                    *JsonKey);
                return;
            }
        }
        PreflightFiles.Empty();
        ModelJsonKeys.Empty();
        SoundJsonKeys.Empty();

        // Discovery and canonical JSON normalization use recursive scans within the project resources
        // tree only. Runtime mode never enters this function and never touches authoring resources.
        TArray<FString> SourceFiles;
        TArray<FString> UpdatedDefinitions;
        if (!ModelDefinitionJson::EnsureDefinitions(
                ModelRoot, ProjectConfig.ProjectType, &UpdatedDefinitions, &SourceFiles))
        {
            Result.Error = FString::Printf(
                TEXT("One or more source model definition files could not be generated under: %s"),
                *ModelRoot);
            return;
        }
        TArray<FString> WavFiles;
        TArray<FString> UpdatedSoundDefinitions;
        if (!SoundDefinitionJson::EnsureDefinitions(ModelRoot, &UpdatedSoundDefinitions, &WavFiles))
        {
            Result.Error = FString::Printf(TEXT("One or more Sound definition files could not be generated under: %s"), *ModelRoot);
            return;
        }

        if (SourceFiles.IsEmpty() && WavFiles.IsEmpty())
        {
            if (ProjectConfig.ProjectType == EV3DSimulatorProjectType::Module && Result.bHasAuthoringScripts)
            {
                UE_LOG(LogTemp, Display,
                    TEXT("Module project '%s' contains Lua script(s) only (0 models, 0 sounds); skipping model/sound asset scan."),
                    *FolderName);
                return;
            }
            Result.Error = FString::Printf(TEXT("No supported Model (GLB/glTF) or Sound WAV assets were found while recursively scanning: %s"), *ModelRoot);
            return;
        }
        if (SourceFiles.Num() > FGWorldArchive::MaxModels || WavFiles.Num() > FGWorldArchive::MaxSounds)
        {
            Result.Error = TEXT("Authoring asset count exceeds the .v3d safety limit");
            return;
        }
        if (Cancellation->Load()) return;
        SourceFiles.Sort();

        UE_LOG(LogTemp, Display,
            TEXT("Project discovery found %d source model file(s) and %d WAV file(s) recursively under '%s' (%d asset JSON file(s) normalized)."),
            SourceFiles.Num(), WavFiles.Num(), *ModelRoot, UpdatedDefinitions.Num() + UpdatedSoundDefinitions.Num());
        for (const FString& SourcePath : SourceFiles)
        {
            UE_LOG(LogTemp, Verbose, TEXT("Project source model: %s"), *SourcePath);
        }

        TArray<FParsedDefinitionResult> Parsed;
        Parsed.SetNum(SourceFiles.Num());
        // At most four simultaneous JSON/model readers, even on many-core workstations. Each lane
        // owns disjoint output slots; the deterministic merge runs after ParallelFor joins.
        const int32 LaneCount = FMath::Min(4, SourceFiles.Num());
        ParallelFor(LaneCount, [&SourceFiles, &Parsed, Cancellation, LaneCount](const int32 Lane)
        {
            for (int32 Index = Lane; Index < SourceFiles.Num(); Index += LaneCount)
            {
                if (Cancellation->Load()) return;
                const FString& SourcePath = SourceFiles[Index];
                FParsedDefinitionResult& Item = Parsed[Index];
                // Discovery/preflight never loads a plugin or touches UObject state on a worker.
                // Optional module availability is checked on GT by the build worker before decode.
                if (!V3DSourceModelImport::ValidateSourceFile(SourcePath, Item.Error)) continue;
                const FString JsonPath = FPaths::ChangeExtension(SourcePath, TEXT("json"));
                Item.bValid = ModelDefinitionJson::LoadDefinition(
                    JsonPath, SourcePath, Item.Definition, Item.Error, &Item.DefinitionJson);
            }
        });
        if (Cancellation->Load()) return;

        for (int32 Index = 0; Index < SourceFiles.Num(); ++Index)
        {
            FParsedDefinitionResult& Item = Parsed[Index];
            const FString JsonPath = FPaths::ChangeExtension(SourceFiles[Index], TEXT("json"));
            if (!Item.bValid)
            {
                const FString Message = FString::Printf(
                    TEXT("Model definition rejected. JSON=%s Reason=%s"),
                    *JsonPath, *Item.Error);
                UE_LOG(LogTemp, Error, TEXT("%s"), *Message);
                AppendError(Result.Error, Message);
                continue;
            }
            if (!V3DSimulatorProjectBuildPolicy::AllowsModelType(ProjectConfig.ProjectType, Item.Definition.ModelType))
            {
                const FString Message = FString::Printf(
                    TEXT("Model definition rejected by ProjectType policy. ProjectType=%s ModelType=%s JSON=%s"),
                    *V3DSimulatorProjectTypes::ToString(ProjectConfig.ProjectType),
                    *V3DSimulatorModelTypes::ToString(Item.Definition.ModelType), *JsonPath);
                UE_LOG(LogTemp, Error, TEXT("%s"), *Message);
                AppendError(Result.Error, Message);
                continue;
            }
            if (Result.Definitions.Contains(Item.Definition.UUID))
            {
                const FString Message = FString::Printf(
                    TEXT("Duplicate model UUID rejected. UUID=%s JSON=%s"),
                    *Item.Definition.UUID.ToString(), *JsonPath);
                UE_LOG(LogTemp, Error, TEXT("%s"), *Message);
                AppendError(Result.Error, Message);
                continue;
            }

            const FGuid UUID = Item.Definition.UUID;
            Result.SourceDefinitionJson.Add(UUID, MoveTemp(Item.DefinitionJson));
            Result.Definitions.Add(UUID, MoveTemp(Item.Definition));
        }

        Parsed.Empty();
        TArray<FParsedSoundDefinitionResult> ParsedSounds;
        ParsedSounds.SetNum(WavFiles.Num());
        const int32 SoundLaneCount = FMath::Min(4, WavFiles.Num());
        ParallelFor(SoundLaneCount, [&WavFiles, &ParsedSounds, Cancellation, SoundLaneCount](const int32 Lane)
        {
            for (int32 Index = Lane; Index < WavFiles.Num(); Index += SoundLaneCount)
            {
                if (Cancellation->Load()) return;
                const FString& WavPath = WavFiles[Index];
                FParsedSoundDefinitionResult& Item = ParsedSounds[Index];
                const FString JsonPath = FPaths::ChangeExtension(WavPath, TEXT("json"));
                Item.bValid = SoundDefinitionJson::LoadDefinition(
                    JsonPath, WavPath, Item.Definition, Item.Error, &Item.DefinitionJson);
            }
        });
        if (Cancellation->Load()) return;
        for (int32 Index = 0; Index < WavFiles.Num(); ++Index)
        {
            FParsedSoundDefinitionResult& Item = ParsedSounds[Index];
            const FString JsonPath = FPaths::ChangeExtension(WavFiles[Index], TEXT("json"));
            if (!Item.bValid)
            {
                AppendError(Result.Error, FString::Printf(TEXT("Sound definition rejected. JSON=%s Reason=%s"), *JsonPath, *Item.Error));
                continue;
            }
            const FGuid UUID = Item.Definition.UUID;
            if (Result.Definitions.Contains(UUID) || Result.SoundDefinitions.Contains(UUID))
            {
                AppendError(Result.Error, FString::Printf(TEXT("Duplicate asset UUID rejected. UUID=%s JSON=%s"), *UUID.ToString(), *JsonPath));
                continue;
            }
            Result.SourceSoundDefinitionJson.Add(UUID, MoveTemp(Item.DefinitionJson));
            Result.SoundDefinitions.Add(UUID, MoveTemp(Item.Definition));
        }
    }
}

void UModelDatabaseSubsystem::Deinitialize()
{
    Stop();
    Super::Deinitialize();
}

void UModelDatabaseSubsystem::InitializeForWorld(
    const FString& InWorldRoot,
    FModelDatabaseReady Completion)
{
    check(IsInGameThread());
    Stop();

    WorldRoot = FSafeFileIO::NormalizeFilePath(InWorldRoot);
    if (WorldRoot.IsEmpty())
    {
        Completion.ExecuteIfBound(false, TEXT("explicit world root is empty or invalid"));
        return;
    }

    const auto Cancellation = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
    ScanCancellation = Cancellation;
    const FString RequestedRoot = WorldRoot;
    const uint64 RequestedGeneration = ++Generation;
    TWeakObjectPtr<UModelDatabaseSubsystem> WeakThis(this);
    const bool bQueued = FSafeFileIO::RunTrackedWorker(
        [WeakThis, RequestedRoot, RequestedGeneration, Completion, Cancellation]() mutable
    {
        if (Cancellation->Load()) return;
        using namespace ModelDatabasePrivate;
        FDatabaseBuildResult Result;
        {
            const FScopedSimulatorLoadCheckpoint Checkpoint(TEXT("Database.OpenWorldArchive: ") + RequestedRoot);
            LoadBuiltArchive(RequestedRoot, Result);
        }
        if (Result.ArchiveReader.IsValid() && Result.Error.IsEmpty())
        {
            const FScopedSimulatorLoadCheckpoint Checkpoint(TEXT("Database.OpenResourceArchives: ") + RequestedRoot);
            LoadAllowedProjectArchives(Result, Cancellation);
        }
        if (Cancellation->Load()) return;

        FSafeFileIO::DispatchTrackedGameThread(
            [WeakThis, RequestedRoot, RequestedGeneration, Completion, Result = MoveTemp(Result)]() mutable
        {
            UModelDatabaseSubsystem* StrongThis = WeakThis.Get();
            if (!IsValid(StrongThis) || StrongThis->Generation != RequestedGeneration
                || StrongThis->WorldRoot != RequestedRoot)
            {
                return;
            }
            const FScopedSimulatorLoadCheckpoint Checkpoint(TEXT("Database.InstallWorldIndex: ") + RequestedRoot);
            StrongThis->Definitions = MoveTemp(Result.Definitions);
            StrongThis->SoundDefinitions = MoveTemp(Result.SoundDefinitions);
            StrongThis->SourceDefinitionJson.Reset();
            StrongThis->SourceSoundDefinitionJson.Reset();
            StrongThis->ArchiveReader = MoveTemp(Result.ArchiveReader);
            StrongThis->ModelArchiveReaders = MoveTemp(Result.ModelArchiveReaders);
            StrongThis->SoundArchiveReaders = MoveTemp(Result.SoundArchiveReaders);
            StrongThis->MountedModules = MoveTemp(Result.MountedModules);
            StrongThis->ModelOwnerModule = MoveTemp(Result.ModelOwnerModule);
            StrongThis->SoundOwnerModule = MoveTemp(Result.SoundOwnerModule);
            StrongThis->bReady = StrongThis->ArchiveReader.IsValid() && Result.Error.IsEmpty();
            Completion.ExecuteIfBound(StrongThis->bReady, Result.Error);
        });
    });
    if (!bQueued)
    {
        bReady = false;
        Completion.ExecuteIfBound(false, TEXT("model database worker queue is shutting down"));
    }
}

void UModelDatabaseSubsystem::InitializeForAuthoringProject(
    const FString& InProjectRoot,
    FModelDatabaseReady Completion)
{
    check(IsInGameThread());
    Stop();

    WorldRoot = FSafeFileIO::NormalizeFilePath(InProjectRoot);
    if (WorldRoot.IsEmpty())
    {
        Completion.ExecuteIfBound(false, TEXT("explicit project root is empty or invalid"));
        return;
    }

    const auto Cancellation = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
    ScanCancellation = Cancellation;
    const FString RequestedRoot = WorldRoot;
    const uint64 RequestedGeneration = ++Generation;
    TWeakObjectPtr<UModelDatabaseSubsystem> WeakThis(this);
    const bool bQueued = FSafeFileIO::RunTrackedWorker(
        [WeakThis, RequestedRoot, RequestedGeneration, Completion, Cancellation]() mutable
    {
        if (Cancellation->Load()) return;
        using namespace ModelDatabasePrivate;
        FDatabaseBuildResult Result;
        ScanAuthoringSources(RequestedRoot, Result, Cancellation);
        if (Cancellation->Load()) return;
        FSafeFileIO::DispatchTrackedGameThread(
            [WeakThis, RequestedRoot, RequestedGeneration, Completion, Result = MoveTemp(Result)]() mutable
        {
            UModelDatabaseSubsystem* StrongThis = WeakThis.Get();
            if (!IsValid(StrongThis) || StrongThis->Generation != RequestedGeneration
                || StrongThis->WorldRoot != RequestedRoot)
            {
                return;
            }
            StrongThis->Definitions = MoveTemp(Result.Definitions);
            StrongThis->SoundDefinitions = MoveTemp(Result.SoundDefinitions);
            StrongThis->SourceDefinitionJson = MoveTemp(Result.SourceDefinitionJson);
            StrongThis->SourceSoundDefinitionJson = MoveTemp(Result.SourceSoundDefinitionJson);
            StrongThis->ArchiveReader.Reset();
            StrongThis->ModelArchiveReaders.Reset();
            StrongThis->SoundArchiveReaders.Reset();
            StrongThis->MountedModules.Reset();
            StrongThis->ModelOwnerModule.Reset();
            StrongThis->SoundOwnerModule.Reset();
            StrongThis->bReady = Result.Error.IsEmpty()
                && (!StrongThis->Definitions.IsEmpty() || !StrongThis->SoundDefinitions.IsEmpty() || Result.bHasAuthoringScripts);
            Completion.ExecuteIfBound(StrongThis->bReady, Result.Error);
        });
    });
    if (!bQueued)
    {
        bReady = false;
        Completion.ExecuteIfBound(false, TEXT("project database worker queue is shutting down"));
    }
}

void UModelDatabaseSubsystem::Stop()
{
    check(IsInGameThread());
    ++Generation;
    if (ScanCancellation.IsValid()) ScanCancellation->Store(true);
    ScanCancellation.Reset();
    bReady = false;
    Definitions.Empty();
    SoundDefinitions.Empty();
    SourceDefinitionJson.Empty();
    SourceSoundDefinitionJson.Empty();
    ArchiveReader.Reset();
    ModelArchiveReaders.Empty();
    SoundArchiveReaders.Empty();
    MountedModules.Empty();
    ModelOwnerModule.Empty();
    SoundOwnerModule.Empty();
    DefinitionDetailsCache.Empty();
    CachedDefinitionBytes = 0;
    DefinitionAccessSerial = 0;
    WorldRoot.Reset();
}


TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe>
UModelDatabaseSubsystem::GetArchiveReaderForModel(const FGuid& UUID) const
{
    if (const TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe>* Found = ModelArchiveReaders.Find(UUID))
    {
        return *Found;
    }
    return nullptr;
}

TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe>
UModelDatabaseSubsystem::GetArchiveReaderForSound(const FGuid& UUID) const
{
    if (const TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe>* Found = SoundArchiveReaders.Find(UUID))
    {
        return *Found;
    }
    return nullptr;
}

bool UModelDatabaseSubsystem::FindMountedModule(const FGuid& ModuleUUID, FV3DMountedModuleInfo& OutInfo) const
{
    for (const FV3DMountedModuleInfo& Info : MountedModules)
    {
        if (Info.UUID == ModuleUUID)
        {
            OutInfo = Info;
            return true;
        }
    }
    return false;
}

FGuid UModelDatabaseSubsystem::GetModelOwnerModuleUUID(const FGuid& ModelUUID) const
{
    if (const FGuid* Found = ModelOwnerModule.Find(ModelUUID))
    {
        return *Found;
    }
    return FGuid();
}

FGuid UModelDatabaseSubsystem::GetSoundOwnerModuleUUID(const FGuid& SoundUUID) const
{
    if (const FGuid* Found = SoundOwnerModule.Find(SoundUUID))
    {
        return *Found;
    }
    return FGuid();
}

void UModelDatabaseSubsystem::CollectMountedModuleLuaScripts(TArray<TPair<FString, TArray<uint8>>>& OutScripts) const
{
    OutScripts.Reset();
    for (const FV3DMountedModuleInfo& Info : MountedModules)
    {
        if (Info.bIsWorld || !Info.ArchiveReader.IsValid()) continue;
        FV3DProjectScripts ModScripts;
        FString Err;
        if (!Info.ArchiveReader->ReadProjectScripts(ModScripts, Err) || ModScripts.CompiledLuaScripts.IsEmpty())
        {
            continue;
        }
        TArray<FString> Keys;
        ModScripts.CompiledLuaScripts.GetKeys(Keys);
        Keys.Sort();
        const FString Prefix = FString::Printf(TEXT("modules/%s/"), *Info.Name);
        for (const FString& Key : Keys)
        {
            if (const TArray<uint8>* Bytes = ModScripts.CompiledLuaScripts.Find(Key); Bytes && !Bytes->IsEmpty())
            {
                OutScripts.Emplace(Prefix + Key, *Bytes);
            }
        }
    }
}

bool UModelDatabaseSubsystem::Resolve(
    const FGuid& UUID,
    FModelDefinition& OutDefinition,
    FString& OutRuntimeReference) const
{
    if (!ArchiveReader.IsValid()) return false;
    const FModelDefinition* Found = Definitions.Find(UUID);
    if (!Found) return false;
    OutDefinition = *Found;
    OutRuntimeReference = FGWorldArchive::MakeModelReference(UUID);
    return true;
}

bool UModelDatabaseSubsystem::ResolveLoadable(
    const FGuid& UUID,
    FModelDefinition& OutDefinition,
    FString& OutRuntimeReference) const
{
    return Resolve(UUID, OutDefinition, OutRuntimeReference) && OutDefinition.IsLoadable();
}

bool UModelDatabaseSubsystem::FindUUIDForReference(
    const FString& ModelReference,
    FGuid& OutUUID) const
{
    return ArchiveReader.IsValid()
        && FGWorldArchive::ParseModelReference(ModelReference, OutUUID)
        && Definitions.Contains(OutUUID);
}

void UModelDatabaseSubsystem::GetDefinitions(TArray<FModelDefinition>& OutDefinitions) const
{
    Definitions.GenerateValueArray(OutDefinitions);
    OutDefinitions.Sort([](const FModelDefinition& A, const FModelDefinition& B)
    {
        return ModelDatabasePrivate::IsGuidLess(A.UUID, B.UUID);
    });
}

void UModelDatabaseSubsystem::GetSoundDefinitions(TArray<FSoundDefinition>& OutDefinitions) const
{
    SoundDefinitions.GenerateValueArray(OutDefinitions);
    OutDefinitions.Sort([](const FSoundDefinition& A, const FSoundDefinition& B)
    {
        return ModelDatabasePrivate::IsGuidLess(A.UUID, B.UUID);
    });
}

bool UModelDatabaseSubsystem::ResolveSound(
    const FGuid& UUID,
    FSoundDefinition& OutDefinition,
    FString& OutRuntimeReference) const
{
    const FSoundDefinition* Found = SoundDefinitions.Find(UUID);
    if (!Found) return false;
    OutDefinition = *Found;
    OutRuntimeReference = ArchiveReader.IsValid() ? FGWorldArchive::MakeSoundReference(UUID) : Found->WavPath;
    return true;
}

bool UModelDatabaseSubsystem::GetSoundDefinitionJson(
    const FGuid& UUID,
    FString& OutJson,
    FString* OutError) const
{
    OutJson.Reset();
    if (const FString* Source = SourceSoundDefinitionJson.Find(UUID))
    {
        OutJson = *Source;
        if (OutError) OutError->Reset();
        return !OutJson.IsEmpty();
    }
    const TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> Reader = GetArchiveReaderForSound(UUID);
    FString Error;
    const bool bOk = Reader.IsValid() && Reader->ReadSoundDefinition(UUID, OutJson, Error);
    if (OutError) *OutError = Error;
    return bOk;
}

bool UModelDatabaseSubsystem::GetSummary(
    const FGuid& UUID,
    FGWorldModelSummary& OutSummary) const
{
    // The owning reader already retains this row for both the world and mounted modules.
    const auto Reader = GetArchiveReaderForModel(UUID);
    return Reader.IsValid() && Reader->GetSummary(UUID, OutSummary);
}

bool UModelDatabaseSubsystem::GetMetadata(
    const FGuid& UUID,
    FGWorldModelMetadata& OutMetadata,
    FString* OutError) const
{
    OutMetadata = FGWorldModelMetadata();
    if (OutError) OutError->Reset();
    FString Error;
    const TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> Reader = GetArchiveReaderForModel(UUID);
    const bool bSuccess = Reader.IsValid()
        && Reader->ReadModelMetadata(UUID, OutMetadata, Error);
    if (!bSuccess && OutError) *OutError = MoveTemp(Error);
    return bSuccess;
}

bool UModelDatabaseSubsystem::GetDefinitionJson(
    const FGuid& UUID,
    FString& OutJson,
    FString* OutError) const
{
    check(IsInGameThread());
    OutJson.Reset();
    if (OutError) OutError->Reset();
    if (const FString* Found = SourceDefinitionJson.Find(UUID))
    {
        OutJson = *Found;
        return true;
    }
    FModelDefinition Definition;
    FString Error;
    const bool bSuccess = LoadDefinitionDetails(UUID, Definition, OutJson, Error);
    if (!bSuccess && OutError) *OutError = MoveTemp(Error);
    return bSuccess;
}

bool UModelDatabaseSubsystem::LoadDefinitionDetails(
    const FGuid& UUID,
    FModelDefinition& InOutDefinition,
    FString& OutJson,
    FString& OutError) const
{
    check(IsInGameThread());
    OutJson.Reset();
    OutError.Reset();
    const FModelDefinition* BaseDefinition = Definitions.Find(UUID);
    if (!BaseDefinition)
    {
        OutError = TEXT("The model UUID is absent from the active model index");
        return false;
    }
    InOutDefinition = *BaseDefinition;
    if (const FString* SourceJson = SourceDefinitionJson.Find(UUID))
    {
        OutJson = *SourceJson;
        return true;
    }
    if (TryGetCachedDefinitionDetails(UUID, InOutDefinition.Bones, OutJson))
    {
        return true;
    }
    const TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> Reader = GetArchiveReaderForModel(UUID);
    if (!Reader.IsValid())
    {
        OutError = TEXT("No built archive owns this model UUID");
        return false;
    }

    TMap<FString, FString> Bones;
    FString Json;
    if (!Reader->ReadModelDefinition(UUID, Bones, Json, OutError))
    {
        return false;
    }
    CacheDefinitionDetails(UUID, Bones, Json);
    InOutDefinition.Bones = MoveTemp(Bones);
    OutJson = MoveTemp(Json);
    return true;
}

bool UModelDatabaseSubsystem::TryGetCachedDefinitionDetails(
    const FGuid& UUID,
    TMap<FString, FString>& OutBones,
    FString& OutJson) const
{
    check(IsInGameThread());
    FCachedDefinitionDetails* Cached = DefinitionDetailsCache.Find(UUID);
    if (!Cached) return false;
    Cached->LastAccess = ++DefinitionAccessSerial;
    OutBones = Cached->Bones;
    OutJson = Cached->Json;
    return true;
}

void UModelDatabaseSubsystem::CacheDefinitionDetails(
    const FGuid& UUID,
    const TMap<FString, FString>& Bones,
    const FString& Json) const
{
    check(IsInGameThread());
    int64 EstimatedBytes = static_cast<int64>(Json.GetAllocatedSize());
    for (const TPair<FString, FString>& Bone : Bones)
    {
        EstimatedBytes += static_cast<int64>(Bone.Key.GetAllocatedSize());
        EstimatedBytes += static_cast<int64>(Bone.Value.GetAllocatedSize());
        EstimatedBytes += 64; // Conservative map/string bookkeeping allowance.
    }
    if (EstimatedBytes <= 0 || EstimatedBytes > MaxCachedDefinitionBytes) return;

    if (FCachedDefinitionDetails* Existing = DefinitionDetailsCache.Find(UUID))
    {
        CachedDefinitionBytes = FMath::Max<int64>(
            0, CachedDefinitionBytes - Existing->EstimatedBytes);
        DefinitionDetailsCache.Remove(UUID);
    }

    while (!DefinitionDetailsCache.IsEmpty()
        && (DefinitionDetailsCache.Num() >= MaxCachedDefinitionCount
            || CachedDefinitionBytes > MaxCachedDefinitionBytes - EstimatedBytes))
    {
        FGuid OldestUUID;
        uint64 OldestAccess = MAX_uint64;
        for (const TPair<FGuid, FCachedDefinitionDetails>& Pair : DefinitionDetailsCache)
        {
            if (Pair.Value.LastAccess < OldestAccess)
            {
                OldestAccess = Pair.Value.LastAccess;
                OldestUUID = Pair.Key;
            }
        }
        const FCachedDefinitionDetails* Oldest = DefinitionDetailsCache.Find(OldestUUID);
        if (!Oldest) break;
        CachedDefinitionBytes = FMath::Max<int64>(
            0, CachedDefinitionBytes - Oldest->EstimatedBytes);
        DefinitionDetailsCache.Remove(OldestUUID);
    }

    FCachedDefinitionDetails& Cached = DefinitionDetailsCache.Add(UUID);
    Cached.Bones = Bones;
    Cached.Json = Json;
    Cached.LastAccess = ++DefinitionAccessSerial;
    Cached.EstimatedBytes = EstimatedBytes;
    CachedDefinitionBytes += EstimatedBytes;
}
