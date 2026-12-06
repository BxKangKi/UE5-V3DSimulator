// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file RuntimeModelResolver.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Simulator/RuntimeModelResolver.h"

#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Simulator/ModelDatabaseSubsystem.h"
#include "System/WorldArchive.h"
#include "System/WorldBakedModelAsset.h"

namespace RuntimeModelResolverPrivate
{
    /**
     * Reuse one baked-model facade for every placement of the same immutable model build.
     * This avoids re-reading metadata/manifest rows and, more importantly, shares the runtime
     * material/texture caches across Static/Dynamic/Vehicle/Weapon/Character users. The resolver
     * is game-thread only, so the weak cache does not need an additional lock.
     */
    TMap<FString, TWeakObjectPtr<UWorldBakedModelAsset>>& GetFacadeCache()
    {
        static TMap<FString, TWeakObjectPtr<UWorldBakedModelAsset>> Cache;
        return Cache;
    }

    FString MakeFacadeCacheKey(
        const FGuid& UUID,
        const TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe>& ArchiveReader)
    {
        return FString::Printf(
            TEXT("%s|%s|%s"),
            *ArchiveReader->GetArchivePath(),
            *ArchiveReader->GetBuildId().ToString(EGuidFormats::Digits),
            *UUID.ToString(EGuidFormats::Digits));
    }

    UWorldBakedModelAsset* FindCachedFacade(const FString& Key)
    {
        const auto* Entry = GetFacadeCache().Find(Key);
        return Entry ? Entry->Get() : nullptr;
    }

    void CacheFacade(const FString& Key, UWorldBakedModelAsset* Asset)
    {
        auto& Cache = GetFacadeCache();
        static uint32 Insertions = 0;
        // Amortize the weak-key sweep across new facades. Repeated placement of a cached
        // model stays a single lookup even when hundreds of other models are still alive.
        if (++Insertions % 256 == 0)
        {
            for (auto It = Cache.CreateIterator(); It; ++It)
                if (!It.Value().IsValid()) It.RemoveCurrent();
        }
        Cache.Add(Key, Asset);
    }

}

bool FResolvedRuntimeModel::IsValid() const
{
    FGuid ParsedUUID;
    return UUID.IsValid() && Definition.UUID == UUID && Definition.IsLoadable()
        && FGWorldArchive::ParseModelReference(Reference, ParsedUUID) && ParsedUUID == UUID
        && !DefinitionJson.IsEmpty() && ArchiveReader.IsValid();
}

bool FRuntimeModelResolver::ResolveDirectory(
    const UObject* WorldContextObject,
    const FString& Reference,
    FResolvedRuntimeModel& OutModel,
    FString& OutError)
{
    check(IsInGameThread());
    OutModel = FResolvedRuntimeModel();
    OutError.Reset();
    const UWorld* World = IsValid(WorldContextObject) ? WorldContextObject->GetWorld() : nullptr;
    if (!World)
    {
        OutError = TEXT("runtime model resolver has no valid UWorld context");
        return false;
    }

    const UGameInstance* GameInstance = World->GetGameInstance();
    if (!GameInstance)
    {
        OutError = TEXT("runtime model resolver has no valid UGameInstance context");
        return false;
    }

    const UModelDatabaseSubsystem* Database = GameInstance->GetSubsystem<UModelDatabaseSubsystem>();
    if (!Database)
    {
        OutError = TEXT("the model database subsystem is unavailable");
        return false;
    }
    if (!Database->IsBuiltWorld())
    {
        OutError = TEXT("a verified .v3d model database is not open");
        return false;
    }

    if (!Database->FindUUIDForReference(Reference, OutModel.UUID)
        || !Database->ResolveLoadable(
            OutModel.UUID, OutModel.Definition, OutModel.Reference))
    {
        if (OutError.IsEmpty())
        {
            OutError = FString::Printf(TEXT("built model reference is unresolved: %s"), *Reference);
        }
        OutModel = FResolvedRuntimeModel();
        return false;
    }
    OutModel.ArchiveReader = Database->GetArchiveReaderForModel(OutModel.UUID);
    if (!OutModel.ArchiveReader.IsValid())
    {
        OutError = FString::Printf(TEXT("built model record is incomplete: %s"), *Reference);
        OutModel = FResolvedRuntimeModel();
        return false;
    }
    return true;
}

bool FRuntimeModelResolver::Resolve(
    const UObject* WorldContextObject,
    const FString& Reference,
    FResolvedRuntimeModel& OutModel,
    FString& OutError)
{
    if (!ResolveDirectory(WorldContextObject, Reference, OutModel, OutError)) return false;
    UWorld* World = IsValid(WorldContextObject) ? WorldContextObject->GetWorld() : nullptr;
    UGameInstance* GameInstance = World ? World->GetGameInstance() : nullptr;
    const UModelDatabaseSubsystem* Database = GameInstance ? GameInstance->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    if (!IsValid(Database) || !Database->LoadDefinitionDetails(
            OutModel.UUID, OutModel.Definition, OutModel.DefinitionJson, OutError)
        || !OutModel.IsValid())
    {
        if (OutError.IsEmpty())
            OutError = FString::Printf(TEXT("built model record is incomplete: %s"), *Reference);
        OutModel = FResolvedRuntimeModel();
        return false;
    }
    return true;
}

UWorldBakedModelAsset* FRuntimeModelResolver::LoadAssetSynchronously(
    const FResolvedRuntimeModel& Model,
    FString& OutError)
{
    check(IsInGameThread());
    OutError.Reset();
    if (!Model.IsValid())
    {
        OutError = TEXT("cannot load an invalid built model record");
        return nullptr;
    }

    using namespace RuntimeModelResolverPrivate;
    const FString CacheKey = MakeFacadeCacheKey(Model.UUID, Model.ArchiveReader);
    if (UWorldBakedModelAsset* Existing = FindCachedFacade(CacheKey)) return Existing;

    UWorldBakedModelAsset* Asset = NewObject<UWorldBakedModelAsset>(
        GetTransientPackage(), NAME_None, RF_Transient);
    if (!IsValid(Asset) || !Asset->Initialize(Model.UUID, Model.Reference, Model.ArchiveReader, OutError))
    {
        if (OutError.IsEmpty()) OutError = TEXT("could not initialize the baked model facade");
        return nullptr;
    }
    CacheFacade(CacheKey, Asset);
    return Asset;
}

UWorldBakedModelAsset* FRuntimeModelResolver::LoadAssetFromPreparedTables(
    const FGuid& UUID,
    const FString& Reference,
    const TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe>& ArchiveReader,
    FGWorldModelMetadata&& Metadata,
    FGWorldModelManifest&& Manifest,
    FString& OutError)
{
    check(IsInGameThread());
    OutError.Reset();

    FGuid ParsedUUID;
    if (!UUID.IsValid()
        || !ArchiveReader.IsValid()
        || !FGWorldArchive::ParseModelReference(Reference, ParsedUUID)
        || ParsedUUID != UUID)
    {
        OutError = TEXT("cannot publish invalid prepared built-model tables");
        return nullptr;
    }

    using namespace RuntimeModelResolverPrivate;
    const FString CacheKey = MakeFacadeCacheKey(UUID, ArchiveReader);
    if (UWorldBakedModelAsset* Existing = FindCachedFacade(CacheKey)) return Existing;

    UWorldBakedModelAsset* Asset = NewObject<UWorldBakedModelAsset>(
        GetTransientPackage(), NAME_None, RF_Transient);
    if (!IsValid(Asset)
        || !Asset->InitializePrepared(
            UUID,
            Reference,
            ArchiveReader,
            MoveTemp(Metadata),
            MoveTemp(Manifest),
            OutError))
    {
        if (OutError.IsEmpty())
        {
            OutError = TEXT("could not initialize the prepared baked model facade");
        }
        return nullptr;
    }

    CacheFacade(CacheKey, Asset);
    return Asset;
}
