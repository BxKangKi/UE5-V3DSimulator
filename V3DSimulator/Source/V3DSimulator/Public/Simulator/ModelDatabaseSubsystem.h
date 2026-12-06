// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file ModelDatabaseSubsystem.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "Templates/Atomic.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Simulator/ModelDefinitionJson.h"
#include "Simulator/SoundDefinitionJson.h"
#include "System/WorldArchive.h"
#include "ModelDatabaseSubsystem.generated.h"

DECLARE_DELEGATE_TwoParams(FModelDatabaseReady, bool, const FString&);

/** Runtime metadata for the loaded world archive (index 0) and every mounted .v3dx module archive. */
struct V3DSIMULATOR_API FV3DMountedModuleInfo
{
    FGuid UUID;
    FString Name;
    FString DisplayName;
    FString ArchivePath;
    bool bIsWorld = false;
    bool bIsRequired = false;
    TArray<FGuid> RequiredModules;
    TArray<FGuid> ModelUUIDs;
    TArray<FGuid> SoundUUIDs;
    TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> ArchiveReader;
};

/**
 * Immutable per-world model index.
 *
 * Runtime mode opens WorldName.v3d and reads only its bounded directory. Authoring files are
 * deliberately not inspected in that mode. Project authoring is an explicit, separate operation
 * that scans Projects/<Project>/resources only when the user chooses Build.
 */
UCLASS()
class V3DSIMULATOR_API UModelDatabaseSubsystem final : public UGameInstanceSubsystem
{
    GENERATED_BODY()

public:
    virtual void Deinitialize() override;

    /** Opens only the immutable built archive. Runtime never falls back to source model files. */
    void InitializeForWorld(
        const FString& InWorldRoot,
        FModelDatabaseReady Completion = FModelDatabaseReady());

    /** Explicit project-build mode. Scans Projects/<Project>/resources and never opens a runtime .v3d. */
    void InitializeForAuthoringProject(
        const FString& InProjectRoot,
        FModelDatabaseReady Completion = FModelDatabaseReady());
    void Stop();

    /** Resolves a built UUID to its canonical v3d:// reference. Source mode always returns false. */
    bool Resolve(
        const FGuid& UUID,
        FModelDefinition& OutDefinition,
        FString& OutRuntimeReference) const;
    bool ResolveLoadable(
        const FGuid& UUID,
        FModelDefinition& OutDefinition,
        FString& OutRuntimeReference) const;

    /** Accepts only a canonical v3d://model/<UUID> reference belonging to a mounted archive. */
    bool FindUUIDForReference(const FString& ModelReference, FGuid& OutUUID) const;
    void GetDefinitions(TArray<FModelDefinition>& OutDefinitions) const;
    void GetSoundDefinitions(TArray<FSoundDefinition>& OutDefinitions) const;
    bool ResolveSound(const FGuid& UUID, FSoundDefinition& OutDefinition, FString& OutRuntimeReference) const;
    bool GetSoundDefinitionJson(const FGuid& UUID, FString& OutJson, FString* OutError = nullptr) const;

    /** Always-resident coarse index row; it never contains node or mesh maps. */
    bool GetSummary(const FGuid& UUID, FGWorldModelSummary& OutSummary) const;

    /** On-demand immutable members; repeated definition reads use a bounded runtime LRU. */
    bool GetMetadata(
        const FGuid& UUID,
        FGWorldModelMetadata& OutMetadata,
        FString* OutError = nullptr) const;
    bool GetDefinitionJson(
        const FGuid& UUID,
        FString& OutJson,
        FString* OutError = nullptr) const;
    bool LoadDefinitionDetails(
        const FGuid& UUID,
        FModelDefinition& InOutDefinition,
        FString& OutJson,
        FString& OutError) const;

    /** Thread-safe reader captured by workers that need exact decoded .dat ranges. */
    TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> GetArchiveReader() const
    {
        return ArchiveReader;
    }

    /** Returns the archive that physically owns this UUID (base .v3dx/.v3d or an allowed V3Ds/Modules .v3dx). */
    TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> GetArchiveReaderForModel(const FGuid& UUID) const;
    TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> GetArchiveReaderForSound(const FGuid& UUID) const;

    /** Returns mounted archive metadata (index 0 = loaded world, 1..N = mounted .v3dx modules in dependency order). */
    const TArray<FV3DMountedModuleInfo>& GetMountedModules() const { return MountedModules; }
    bool FindMountedModule(const FGuid& ModuleUUID, FV3DMountedModuleInfo& OutInfo) const;
    FGuid GetModelOwnerModuleUUID(const FGuid& ModelUUID) const;
    FGuid GetSoundOwnerModuleUUID(const FGuid& SoundUUID) const;
    void CollectMountedModuleLuaScripts(TArray<TPair<FString, TArray<uint8>>>& OutScripts) const;

    bool IsReady() const { return bReady; }
    bool IsBuiltWorld() const { return bReady && ArchiveReader.IsValid(); }
    const FString& GetWorldRoot() const { return WorldRoot; }

private:
    struct FCachedDefinitionDetails
    {
        TMap<FString, FString> Bones;
        FString Json;
        uint64 LastAccess = 0;
        int64 EstimatedBytes = 0;
    };

    static constexpr int32 MaxCachedDefinitionCount = 64;
    static constexpr int64 MaxCachedDefinitionBytes = 64ll * 1024ll * 1024ll;

    FString WorldRoot;
    TMap<FGuid, FModelDefinition> Definitions;
    TMap<FGuid, FSoundDefinition> SoundDefinitions;
    /** Populated only while authoring sources are being baked; built JSON remains on disk. */
    TMap<FGuid, FString> SourceDefinitionJson;
    TMap<FGuid, FString> SourceSoundDefinitionJson;
    TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> ArchiveReader;
    /** Per-model ownership keeps module packs mounted from V3Ds/Modules/<Project>.v3dx (V3D_TYPE_MODULE) independent from the base world archive. */
    TMap<FGuid, TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe>> ModelArchiveReaders;
    TMap<FGuid, TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe>> SoundArchiveReaders;
    TArray<FV3DMountedModuleInfo> MountedModules;
    TMap<FGuid, FGuid> ModelOwnerModule;
    TMap<FGuid, FGuid> SoundOwnerModule;
    /** Bounded runtime-only LRU; source mode already owns its temporary authoring snapshots. */
    mutable TMap<FGuid, FCachedDefinitionDetails> DefinitionDetailsCache;
    mutable int64 CachedDefinitionBytes = 0;
    mutable uint64 DefinitionAccessSerial = 0;
    TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> ScanCancellation;
    uint64 Generation = 0;
    bool bReady = false;

    bool TryGetCachedDefinitionDetails(
        const FGuid& UUID,
        TMap<FString, FString>& OutBones,
        FString& OutJson) const;
    void CacheDefinitionDetails(
        const FGuid& UUID,
        const TMap<FString, FString>& Bones,
        const FString& Json) const;
};
