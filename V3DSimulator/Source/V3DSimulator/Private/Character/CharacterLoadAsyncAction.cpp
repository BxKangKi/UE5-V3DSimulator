// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file CharacterLoadAsyncAction.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Character/CharacterLoadAsyncAction.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "System/V3DRuntimePolicy.h"
#include "Model/V3DModelAnimation.h"
#include "Animation/AnimSequence.h"
#include "Model/V3DMaterialOverrideUtils.h"
#include "System/GameManagerSubSystem.h"
#include "Model/MaterialDefaultAsset.h"

#include "Animation/Skeleton.h"
#include "Character/CharacterController.h"
#include "Character/CharacterBoneSchema.h"
#include "Character/CharacterFunctionLibrary.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Materials/MaterialInterface.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "Setting/GameSettings.h"
#include "System/SimulatorFileServices.h"
#include "System/SafeFileIO.h"
#include "System/V3DRuntimeSafety.h"
#include "System/MacroLibrary.h"
#include "Simulator/RuntimeModelResolver.h"
#include "Simulator/ModelDatabaseSubsystem.h"
#include "System/WorldArchive.h"
#include "System/WorldBakedModelAsset.h"
#include "TimerManager.h"
#include "UObject/UObjectGlobals.h"

namespace
{
    constexpr int32 MaxModelDatabaseResolveRetries = 120;
    constexpr float ModelDatabaseResolveRetrySeconds = 0.05f;

    // Unity builds concatenate multiple .cpp files into one translation unit. The file-specific
    // prefix prevents this helper from colliding with similarly named model-loading validators.
    bool IsFiniteCharacterLoadVector(const FVector& Vector)
    {
        return FMath::IsFinite(Vector.X) &&
            FMath::IsFinite(Vector.Y) &&
            FMath::IsFinite(Vector.Z);
    }

    bool IsFiniteCharacterLoadQuat(const FQuat& Rotation)
    {
        return FMath::IsFinite(Rotation.X) &&
            FMath::IsFinite(Rotation.Y) &&
            FMath::IsFinite(Rotation.Z) &&
            FMath::IsFinite(Rotation.W);
    }

    bool IsFiniteCharacterLoadTransform(const FTransform& Transform)
    {
        const FQuat Rotation = Transform.GetRotation();
        return !Transform.ContainsNaN() &&
            IsFiniteCharacterLoadVector(Transform.GetLocation()) &&
            IsFiniteCharacterLoadVector(Transform.GetScale3D()) &&
            IsFiniteCharacterLoadQuat(Rotation) &&
            Rotation.SizeSquared() > SMALL_NUMBER;
    }

    void ReleaseTransientRuntimeObject(UObject* Object)
    {
        if (IsValid(Object) && !Object->IsAsset())
        {
            Object->ClearFlags(RF_Public | RF_Standalone);
            Object->SetFlags(RF_Transient);
        }
    }

}

UCharacterLoadAsyncAction* UCharacterLoadAsyncAction::LoadCharacterAsync(
    UObject* WorldContextObject,
    ACharacterController* InOwner,
    FString InPath)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("LoadCharacterAsync must create its UObject on the game thread")))
    {
        return nullptr;
    }

    UCharacterLoadAsyncAction* Action = NewObject<UCharacterLoadAsyncAction>();
    Action->OwnerCharacter = InOwner;
    Action->ReleaseObserver = InOwner;
    Action->FilePath = MoveTemp(InPath);
    Action->RegisterWithGameInstance(WorldContextObject);
    return Action;
}

void UCharacterLoadAsyncAction::Activate()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("UCharacterLoadAsyncAction::Activate must run on the game thread")))
    {
        TWeakObjectPtr<UCharacterLoadAsyncAction> WeakThis(this);
        if (!FSafeFileIO::DispatchTrackedGameThread([WeakThis]()
        {
            if (UCharacterLoadAsyncAction* StrongThis = WeakThis.Get())
            {
                StrongThis->Activate();
            }
        }))
        {
            // Module shutdown suppresses late UObject callbacks; no off-thread cleanup is safe here.
            return;
        }
        return;
    }

    if (bActivated || HasAsyncWorkInFlight() || bFinished) return;
    // Latch before OnProgress: external Blueprint handlers are reentrant, including at 0%.
    bActivated = true;
    bCancelled = false;
    bFinished = false;
    bMeshLoadInFlight = false;
    DetectedMeshIndices.Reset();
    DetectedSkinIndex = INDEX_NONE;
    PendingModelAnimations.Reset();
    ModelAnimationIds.Reset();
    PendingModelAnimation = {};
    NextModelAnimation = 0;
    ClearGameThreadStageTimer();
    CurrentLoadedAsset = nullptr;
    CurrentRuntimeSkeleton = nullptr;
    PendingSkeletalMesh = nullptr;
    PendingRuntimePhysicsAsset = nullptr;
    ModelDatabaseRetryCount = 0;
    OnProgress.Broadcast(0.0f);

    if (!OwnerCharacter.IsValid())
    {
        FailLoad(TEXT("Character built-model preflight failed because the owner pawn is invalid"));
        return;
    }

    ResolveAndLoadModel();
}

void UCharacterLoadAsyncAction::ResolveAndLoadModel()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("ResolveAndLoadModel must run on the game thread")))
    {
        return;
    }

    GameThreadStageTimer.Invalidate();
    if (bCancelled || bFinished)
    {
        TryFinishCancelledRequest();
        return;
    }
    if (!OwnerCharacter.IsValid())
    {
        FailLoad(TEXT("Character owner became invalid while waiting for the built-model database"));
        return;
    }

    FResolvedRuntimeModel Model;
    FString ResolveError;
    // Resolve through the owning gameplay character, not this transient async action.
    // UBlueprintAsyncActionBase registration keeps the action alive but does not make the
    // action itself a reliable runtime-world context. WorldSceneStreaming starts character
    // loading only after the verified model database is open, so the owner pawn is the
    // authoritative UWorld/UGameInstance source for the v3d:// lookup.
    const ACharacterController* ResolveContext = OwnerCharacter.Get();
    if (!FRuntimeModelResolver::ResolveDirectory(ResolveContext, FilePath, Model, ResolveError))
    {
        const bool bDatabaseNotReady = ResolveError.Equals(
            TEXT("a verified .v3d model database is not open"), ESearchCase::IgnoreCase);
        if (bDatabaseNotReady && ModelDatabaseRetryCount < MaxModelDatabaseResolveRetries)
        {
            ++ModelDatabaseRetryCount;
            OnProgress.Broadcast(0.01f);
            ScheduleModelDatabaseRetry();
            return;
        }

        FailLoad(FString::Printf(
            TEXT("Character built-model lookup failed. Reference=%s Reason=%s"),
            *FilePath, *ResolveError));
        return;
    }

    if (!Model.Definition.IsHumanoid())
    {
        FailLoad(FString::Printf(
            TEXT("Character built-model lookup resolved a non-character model. Reference=%s"),
            *FilePath));
        return;
    }

    FilePath = Model.Reference;
    const auto Cancellation = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
    TableReadCancellation = Cancellation;
    bTableReadInFlight = true;
    TWeakObjectPtr<UCharacterLoadAsyncAction> WeakThis(this);
    const TWeakObjectPtr<UWorld> ExpectedWorld(ResolveContext->GetWorld());
    // The immutable reader and value-only directory row outlive cancellation/world teardown.
    // Read sequentially to avoid holding three maximum-size decompression buffers together.
    const bool bQueued = FSafeFileIO::RunTrackedWorker(
        [WeakThis, ExpectedWorld, Model = MoveTemp(Model), Cancellation]() mutable
        {
            const FScopedSimulatorLoadCheckpoint Checkpoint(TEXT("Character.PrepareArchiveTables: ") + Model.Reference);
            FGWorldModelMetadata Metadata;
            FGWorldModelManifest Manifest;
            FString Error;
            const auto ShouldCancel = [&Cancellation]()
            { return Cancellation->Load() || FSafeFileIO::IsShuttingDown(); };
            bool bSuccess = !ShouldCancel()
                && Model.ArchiveReader->ReadModelDefinition(
                    Model.UUID, Model.Definition.Bones, Model.DefinitionJson, Error);
            if (bSuccess && !Model.IsValid())
            {
                bSuccess = false;
                Error = TEXT("The character archive definition is incomplete");
            }
            if (bSuccess && !ShouldCancel())
                bSuccess = CharacterBoneSchema::ValidateSourceToCanonicalMap(Model.Definition.Bones, Error);
            if (bSuccess && !ShouldCancel())
                bSuccess = Model.ArchiveReader->ReadModelMetadata(Model.UUID, Metadata, Error);
            if (bSuccess && !ShouldCancel())
                bSuccess = Model.ArchiveReader->ReadModelManifest(Model.UUID, Manifest, Error);
            bSuccess = bSuccess && !ShouldCancel();
            // Extract authored BlendShapes & BlendShapeEvents from model JSON before releasing it.
            TMap<FString, float> ParsedBlendDefaults;
            TMap<FString, TMap<FString, float>> ParsedBlendEvents;
            if (bSuccess && !Model.DefinitionJson.IsEmpty())
            {
                TSharedPtr<FJsonObject> DefObj;
                const TSharedRef<TJsonReader<>> DefReader = TJsonReaderFactory<>::Create(Model.DefinitionJson);
                if (FJsonSerializer::Deserialize(DefReader, DefObj) && DefObj.IsValid())
                {
                    if (const TSharedPtr<FJsonObject>* BPObj = nullptr;
                        DefObj->TryGetObjectField(TEXT("BlendShapes"), BPObj) && BPObj && BPObj->IsValid())
                    {
                        for (const TPair<FString, TSharedPtr<FJsonValue>>& P : (*BPObj)->Values)
                        {
                            double W = 0.0;
                            if (P.Value.IsValid() && P.Value->TryGetNumber(W) && FMath::IsFinite(W))
                            {
                                ParsedBlendDefaults.Add(P.Key, FMath::Clamp(static_cast<float>(W), 0.0f, 1.0f));
                            }
                        }
                    }
                    if (const TSharedPtr<FJsonObject>* EvObj = nullptr;
                        DefObj->TryGetObjectField(TEXT("BlendShapeEvents"), EvObj) && EvObj && EvObj->IsValid())
                    {
                        for (const TPair<FString, TSharedPtr<FJsonValue>>& EP : (*EvObj)->Values)
                        {
                            const TSharedPtr<FJsonObject>* MObj = nullptr;
                            if (!EP.Value.IsValid() || !EP.Value->TryGetObject(MObj) || !MObj || !MObj->IsValid()) continue;
                            TMap<FString, float> MapW;
                            for (const TPair<FString, TSharedPtr<FJsonValue>>& MP : (*MObj)->Values)
                            {
                                double W = 0.0;
                                if (MP.Value.IsValid() && MP.Value->TryGetNumber(W) && FMath::IsFinite(W))
                                {
                                    MapW.Add(MP.Key, FMath::Clamp(static_cast<float>(W), 0.0f, 1.0f));
                                }
                            }
                            if (!MapW.IsEmpty()) ParsedBlendEvents.Add(EP.Key, MoveTemp(MapW));
                        }
                    }
                }
            }
            // The baked skeleton already contains the validated bone mapping. Release the source
            // definition before posting the native tables to the game thread.
            Model.DefinitionJson.Empty();
            Model.Definition.Bones.Empty();
            if (!bSuccess)
            {
                Metadata = FGWorldModelMetadata();
                Manifest = FGWorldModelManifest();
            }
            // Cleanup must drain even during shutdown, so the action's in-flight guard cannot
            // retain its registration forever after its native worker has finished.
            FSafeFileIO::DispatchTrackedGameThread(
                [WeakThis, ExpectedWorld, Model = MoveTemp(Model), Cancellation, bSuccess,
                    Metadata = MoveTemp(Metadata), Manifest = MoveTemp(Manifest), Error = MoveTemp(Error),
                    ParsedBlendDefaults = MoveTemp(ParsedBlendDefaults),
                    ParsedBlendEvents = MoveTemp(ParsedBlendEvents)]() mutable
                {
                    UCharacterLoadAsyncAction* Self = WeakThis.Get();
                    if (!Self || Self->TableReadCancellation.Get() != &Cancellation.Get()) return;
                    Self->bTableReadInFlight = false;
                    Self->TableReadCancellation.Reset();
                    ACharacterController* Owner = Self->OwnerCharacter.Get();
                    UWorld* World = IsValid(Owner) ? Owner->GetWorld() : nullptr;
                    const UModelDatabaseSubsystem* Database = World && World->GetGameInstance()
                        ? World->GetGameInstance()->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
                    if (Self->bCancelled || Self->bFinished || Cancellation->Load()
                        || FSafeFileIO::IsShuttingDown() || !ExpectedWorld.IsValid()
                        || World != ExpectedWorld.Get() || World->bIsTearingDown
                        || !Database || Database->GetArchiveReaderForModel(Model.UUID) != Model.ArchiveReader)
                    {
                        Self->CancelAndRelease();
                        return;
                    }
                    if (!bSuccess)
                    {
                        Self->FailLoad(FString::Printf(
                            TEXT("Character archive table preparation failed. Reference=%s Reason=%s"),
                            *Self->FilePath, *Error));
                        return;
                    }
                    Self->PendingBlendShapeDefaults = MoveTemp(ParsedBlendDefaults);
                    Self->PendingBlendShapeEvents = MoveTemp(ParsedBlendEvents);
                    const FScopedSimulatorLoadCheckpoint Checkpoint(TEXT("Character.InstallPreparedFacade: ") + Model.Reference);
                    UWorldBakedModelAsset* Asset = FRuntimeModelResolver::LoadAssetFromPreparedTables(
                        Model.UUID, Model.Reference, Model.ArchiveReader,
                        MoveTemp(Metadata), MoveTemp(Manifest), Error);
                    if (!IsValid(Asset))
                    {
                        Self->FailLoad(FString::Printf(
                            TEXT("Character baked-data initialization failed. Reference=%s Reason=%s"),
                            *Self->FilePath, *Error));
                        return;
                    }
                    Self->OnBakedAssetLoaded(Asset);
                }, true);
        }, true);
    if (!bQueued)
    {
        bTableReadInFlight = false;
        TableReadCancellation.Reset();
        FailLoad(TEXT("Character archive table worker queue is shutting down"));
    }
}

void UCharacterLoadAsyncAction::ScheduleModelDatabaseRetry()
{
    ClearGameThreadStageTimer();
    ACharacterController* Owner = OwnerCharacter.Get();
    UWorld* World = IsValid(Owner) ? Owner->GetWorld() : nullptr;
    if (!IsValid(World))
    {
        FailLoad(TEXT("Character owner world became invalid while waiting for the built-model database"));
        return;
    }

    TWeakObjectPtr<UCharacterLoadAsyncAction> WeakThis(this);
    FTimerDelegate Delegate = FTimerDelegate::CreateLambda([WeakThis]()
    {
        if (UCharacterLoadAsyncAction* StrongThis = WeakThis.Get())
        {
            StrongThis->ResolveAndLoadModel();
        }
    });
    World->GetTimerManager().SetTimer(
        GameThreadStageTimer, Delegate, ModelDatabaseResolveRetrySeconds, false);
}

void UCharacterLoadAsyncAction::OnBakedAssetLoaded(UWorldBakedModelAsset* Asset)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("OnBakedAssetLoaded must run on the game thread")))
    {
        return;
    }

    if (bCancelled)
    {
        FinishAndRelease();
        return;
    }

    if (!IsValid(Asset) || !OwnerCharacter.IsValid())
    {
        CurrentLoadedAsset = Asset;
        FailLoad(FString::Printf(
            TEXT("Character baked-data facade failed or owner became invalid. Path=%s"),
            *FilePath));
        return;
    }

    CurrentLoadedAsset = Asset;
    if (!ResolveCharacterSkin(Asset))
    {
        FailLoad(FString::Printf(
            TEXT("Character baked model has no valid skinned mesh node: %s"),
            *FilePath));
        return;
    }

    OnProgress.Broadcast(0.25f);
    ContinueWithEmbeddedBoneMap();
}

void UCharacterLoadAsyncAction::ContinueWithEmbeddedBoneMap()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("ContinueWithEmbeddedBoneMap must run on the game thread")))
    {
        return;
    }

    if (bCancelled || bFinished)
    {
        TryFinishCancelledRequest();
        return;
    }

    if (!IsValid(CurrentLoadedAsset) || !OwnerCharacter.IsValid())
    {
        FailLoad(TEXT("Character asset or owner became invalid before mesh creation"));
        return;
    }
    // Bone remapping was range-read and validated with this model's definition member. No source
    // JSON file is touched here, and no redundant worker hop is needed.
    OnProgress.Broadcast(0.40f);
    ScheduleGameThreadStage(&UCharacterLoadAsyncAction::BeginSkeletalMeshLoad_GameThread);
}

void UCharacterLoadAsyncAction::BeginSkeletalMeshLoad_GameThread()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("BeginSkeletalMeshLoad_GameThread must run on the game thread")))
    {
        return;
    }

    GameThreadStageTimer.Invalidate();
    if (bCancelled || bFinished)
    {
        FinishAndRelease();
        return;
    }

    ACharacterController* Owner = OwnerCharacter.Get();
    if (!IsValid(Owner) || !IsValid(CurrentLoadedAsset) ||
        DetectedMeshIndices.IsEmpty() || DetectedSkinIndex == INDEX_NONE)
    {
        FailLoad(TEXT("Character asset, owner, or skin became invalid before asynchronous mesh creation"));
        return;
    }

    USkeleton* DefaultSkeleton = Owner->DefaultSkeleton.Get();
    if (!IsValid(DefaultSkeleton))
    {
        FailLoad(TEXT("Character default skeleton is not assigned"));
        return;
    }
    FString SkeletonError;
    if (!CharacterBoneSchema::ValidateCanonicalSkeleton(DefaultSkeleton, SkeletonError))
    {
        FailLoad(FString::Printf(
            TEXT("Default character skeleton does not match the canonical bone schema: %s"),
            *SkeletonError));
        return;
    }

    // FglTFRuntimeSkeletalMeshConfig stores raw UObject pointers. The owner is deliberately weak and
    // may be destroyed during travel, so keep the source skeleton/material GC-safe on this action
    // until the native terminal callback has acknowledged completion or cancellation.
    SourceSkeletonReferenceGuard = DefaultSkeleton;
    if (auto* Manager = UGameManagerSubSystem::GetSubSystem(Owner))
        SourceMaterialReferenceGuard = Manager->AcquireMaterialDefaultReferenceGuard();

    // Creating/duplicating UObjects must remain on the game thread. Archive range I/O, decode and
    // RuntimeLOD conversion run on workers; glTFRuntime also builds the native mesh asynchronously.
    // Only UObject-bound attachment and the plugin's final Unreal resource commit return to GT.
    CurrentRuntimeSkeleton = UCharacterFunctionLibrary::DuplicateSkeleton(DefaultSkeleton);
    if (!IsValid(CurrentRuntimeSkeleton))
    {
        FailLoad(TEXT("Failed to create the transient runtime skeleton"));
        return;
    }

    FglTFRuntimeSkeletalMeshConfig Config;
    // These cache flags remain part of the finalizer configuration. The baked facade
    // does not use a source parser cache and keeps only weak, reclaimable texture reuse entries.
    Config.CacheMode = EglTFRuntimeCacheMode::ReadWrite;
    Config.Skeleton = CurrentRuntimeSkeleton;
    Config.bOverwriteRefSkeleton = false;
    Config.bMergeAllBonesToBoneTree = true;
    Config.bIgnoreSkin = false;
    Config.OverrideSkinIndex = DetectedSkinIndex;
    Config.SkeletonConfig.CacheMode = EglTFRuntimeCacheMode::ReadWrite;
    // The baked skin was already canonicalized while the archive was built. Applying the original
    // source-to-canonical map a second time is unnecessary and can accidentally remap an already
    // canonical bone when a source rig happens to reuse one of the canonical key names.
    Config.SkeletonConfig.bAddRootBone = false;
    Config.SkeletonConfig.RootBoneName = TEXT("Root");
    Config.SkeletonConfig.BonesNameMap.Empty();
    Config.SkeletonConfig.RootNodeIndex = -1;
    // Character archives store the exact canonical reference pose produced with
    // bClearRotations + CopyRotationsFrom during build. Repeating that operation here rotates the
    // parent frame twice and subtly twists hands/limbs. Reconstruct the archived pose verbatim.
    Config.SkeletonConfig.bClearRotations = false;
    Config.SkeletonConfig.CopyRotationsFrom = nullptr;
    Config.SkeletonConfig.MaxNodesTreeDepth = -1;
    Config.SkeletonConfig.bAddRootNodeIfMissing = false;
    Config.MaterialsConfig.CacheMode = EglTFRuntimeCacheMode::ReadWrite;

    if (SourceMaterialReferenceGuard)
        V3DMaterialOverrideUtils::ApplyOverrides(SourceMaterialReferenceGuard->References, Config.MaterialsConfig, 1);
    Config.MaterialsConfig.ScalarParamsOverrides.Add(
        TEXT("FadeDistance"), v3d_runtime::material_fade_distance(true));
    Config.MaterialsConfig.bGeneratesMipMaps = false;
    Config.MaterialsConfig.SpecularFactor = 0.0f;

    const int32 TextureDimensionLimit = UGameSettings::ResolveMaxTextureResolution(Owner);
    Config.MaterialsConfig.ImagesConfig.MaxWidth = TextureDimensionLimit;
    Config.MaterialsConfig.ImagesConfig.MaxHeight = TextureDimensionLimit;
    Config.MaterialsConfig.ImagesConfig.bCompressMips = false;
    Config.MaterialsConfig.ImagesConfig.bStreaming = false;
    Config.MaterialsConfig.bLoadMipMaps = false;
    // Allow stray unmapped accessory/helper weights without aborting the entire character load
    // while bMergeAllBonesToBoneTree=true still preserves all valid canonical and dynamic bones.
    Config.bIgnoreMissingBones = true;
    Config.Outer = GetTransientPackage();
    Config.bIgnoreEmptyMorphTargets = false;

    // Physics bodies are built in a separate game-thread stage from the directly assigned
    // physics template. Avoid asking the glTF worker/finalizer to generate a second asset.
    Config.bAutoGeneratePhysicsAssetBodies = false;
    Config.bAllowCPUAccess = false;

    OnProgress.Broadcast(0.55f);
    if (bCancelled || bFinished || !OwnerCharacter.IsValid())
    {
        FinishAndRelease();
        return;
    }
    MeshLoadCancellation = MakeShared<FThreadSafeCounter, ESPMode::ThreadSafe>();
    bMeshLoadInFlight = true;

    FglTFRuntimeSkeletalMeshAsync MeshDelegate;
    MeshDelegate.BindDynamic(this, &UCharacterLoadAsyncAction::OnMeshLoaded);
    // The facade range-reads only this mesh, its selected skin, and directly referenced
    // material/texture .dat members on a worker, prepares RuntimeLODs there, then uses
    // glTFRuntime's asynchronous RuntimeLOD finalizer.
    CurrentLoadedAsset->LoadSkeletalMeshAsyncNative(
        DetectedMeshIndices,
        DetectedSkinIndex,
        [MeshDelegate](USkeletalMesh* Mesh) { MeshDelegate.ExecuteIfBound(Mesh); },
        Config,
        MeshLoadCancellation);
}

void UCharacterLoadAsyncAction::OnMeshLoaded(USkeletalMesh* SkeletalMesh)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("glTFRuntime skeletal-mesh callback must run on the game thread")))
    {
        return;
    }

    bMeshLoadInFlight = false;
    MeshLoadCancellation.Reset();

    if (bCancelled || bFinished)
    {
        ReleaseTransientRuntimeObject(SkeletalMesh);
        FinishAndRelease();
        return;
    }

    if (!IsValid(SkeletalMesh) || !OwnerCharacter.IsValid() ||
        SkeletalMesh->GetRefSkeleton().GetNum() <= 0)
    {
        ReleaseTransientRuntimeObject(SkeletalMesh);
        FV3DRuntimeSafety::ReportRecoverableFailure(
            FilePath,
            TEXT("glTFRuntime returned a null or structurally invalid skeletal mesh"));
        FailLoad(FString::Printf(
            TEXT("glTFRuntime returned an invalid character mesh. Path=%s"),
            *FilePath));
        return;
    }

    const USkeleton* TargetSkeleton = SourceSkeletonReferenceGuard.Get();
    FString HierarchyError;
    if (!IsValid(TargetSkeleton)
        || !CharacterBoneSchema::ValidateCanonicalHierarchyMatches(
            SkeletalMesh->GetRefSkeleton(),
            TargetSkeleton->GetReferenceSkeleton(),
            HierarchyError))
    {
        ReleaseTransientRuntimeObject(SkeletalMesh);
        FV3DRuntimeSafety::ReportRecoverableFailure(
            FilePath,
            FString::Printf(TEXT("canonical character skeleton hierarchy mismatch: %s"), *HierarchyError));
        FailLoad(FString::Printf(
            TEXT("Character mesh skeleton does not match the canonical target hierarchy: %s"),
            *HierarchyError));
        return;
    }

    FString ReferencePoseError;
    if (!CharacterBoneSchema::ValidateCanonicalReferenceRotationsMatch(
            SkeletalMesh->GetRefSkeleton(),
            TargetSkeleton->GetReferenceSkeleton(),
            1.0f,
            ReferencePoseError))
    {
        // Log reference-pose drift as a diagnostic warning rather than aborting load;
        // valid characters with Armature parent transforms or optional-bone rest offsets still retarget cleanly.
        UE_LOG(LogTemp, Warning, TEXT("Character reference-pose drift (%s): %s"), *FilePath, *ReferencePoseError);
        FSimulatorFileServices::WriteLogAsync(TEXT("CharacterLoadAsyncAction"),
            FString::Printf(TEXT("Reference-pose drift tolerated. Path=%s Detail=%s"), *FilePath, *ReferencePoseError));
    }

    PendingSkeletalMesh = SkeletalMesh;
    ReleaseTransientRuntimeObject(PendingSkeletalMesh);

    OnProgress.Broadcast(0.80f);

    // Split finalization across frames so the mesh finalizer, physics setup, and component swap
    // never stack in one game-thread frame.
    ScheduleGameThreadStage(&UCharacterLoadAsyncAction::BuildRuntimePhysics_GameThread);
}

void UCharacterLoadAsyncAction::BuildRuntimePhysics_GameThread()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("BuildRuntimePhysics_GameThread must run on the game thread")))
    {
        return;
    }

    GameThreadStageTimer.Invalidate();
    if (bCancelled || bFinished)
    {
        FinishAndRelease();
        return;
    }

    if (!IsValid(PendingSkeletalMesh) || !OwnerCharacter.IsValid())
    {
        FailLoad(TEXT("Character mesh or owner became invalid before physics finalization"));
        return;
    }

    ACharacterController* Owner = OwnerCharacter.Get();
    UPhysicsAsset* PhysicsSource = IsValid(Owner) ? Owner->DefaultPhysicsAsset.Get() : nullptr;
    if (IsValid(PhysicsSource))
    {
        PendingRuntimePhysicsAsset = DuplicateObject<UPhysicsAsset>(
            PhysicsSource,
            Owner,
            MakeUniqueObjectName(
                Owner,
                UPhysicsAsset::StaticClass(),
                FName(TEXT("RuntimeCharacterPhysicsAsset"))));
    }
    else if (IsValid(Owner))
    {
        // Secondary motion must not depend on a separately assigned default ragdoll asset. A private
        // empty PhysicsAsset is enough for the staged hairRoot/dynRoot body+constraint builders.
        PendingRuntimePhysicsAsset = NewObject<UPhysicsAsset>(
            Owner,
            MakeUniqueObjectName(
                Owner,
                UPhysicsAsset::StaticClass(),
                FName(TEXT("RuntimeCharacterSecondaryPhysicsAsset"))),
            RF_Transient);
    }

    if (IsValid(PendingRuntimePhysicsAsset))
    {
        ReleaseTransientRuntimeObject(PendingRuntimePhysicsAsset);
        if (IsValid(PhysicsSource)
            && !UCharacterFunctionLibrary::SanitizeRuntimePhysicsAsset(
                PendingRuntimePhysicsAsset, PendingSkeletalMesh))
        {
            ReleaseTransientRuntimeObject(PendingRuntimePhysicsAsset);
            PendingRuntimePhysicsAsset = nullptr;
        }
    }

    OnProgress.Broadcast(0.84f);
    ScheduleGameThreadStage(&UCharacterLoadAsyncAction::BuildHairPhysics_GameThread);
}

void UCharacterLoadAsyncAction::BuildHairPhysics_GameThread()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("BuildHairPhysics_GameThread must run on the game thread")))
    {
        return;
    }

    GameThreadStageTimer.Invalidate();
    if (bCancelled || bFinished)
    {
        FinishAndRelease();
        return;
    }

    if (!IsValid(PendingSkeletalMesh) || !OwnerCharacter.IsValid())
    {
        FailLoad(TEXT("Character mesh or owner became invalid during staged hair physics setup"));
        return;
    }

    if (IsValid(PendingRuntimePhysicsAsset))
    {
        // Hair is driven exclusively by UCharacterAnimInstance's Animation-Physics solver.
        // Removing Chaos bodies/constraints for hair bones guarantees UE5's BlendInPhysicsInternal
        // always chains hair directly onto the ragdoll head instead of pinning disabled hair bodies
        // at the pre-ragdoll component origin.
        UCharacterFunctionLibrary::RemoveHairPhysicsBodiesAndConstraints(
            PendingRuntimePhysicsAsset, PendingSkeletalMesh);
    }

    OnProgress.Broadcast(0.92f);
    ScheduleGameThreadStage(&UCharacterLoadAsyncAction::FinalizeRuntimePhysics_GameThread);
}

void UCharacterLoadAsyncAction::FinalizeRuntimePhysics_GameThread()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("FinalizeRuntimePhysics_GameThread must run on the game thread")))
    {
        return;
    }

    GameThreadStageTimer.Invalidate();
    if (bCancelled || bFinished)
    {
        FinishAndRelease();
        return;
    }

    ACharacterController* Owner = OwnerCharacter.Get();
    if (!IsValid(Owner) || !IsValid(PendingSkeletalMesh) || !IsValid(CurrentLoadedAsset))
    {
        FailLoad(TEXT("Character mesh, asset or owner became invalid before physics finalization"));
        return;
    }

    if (IsValid(PendingRuntimePhysicsAsset))
    {
        // Both secondary subtrees have already been generated in their staged frames. Rebuild
        // derived/cooked state once instead of replacing source bodies and generating both chains
        // a second time during finalization.
        UCharacterFunctionLibrary::FinalizeRuntimePhysicsAsset(PendingRuntimePhysicsAsset);
    }

    CurrentLoadedAsset->GetAnimationIds(ModelAnimationIds);
    NextModelAnimation = 0;
    PendingModelAnimations.Reset();
    // A progress handler may synchronously cancel the load and release CurrentLoadedAsset.
    OnProgress.Broadcast(0.96f);
    ScheduleGameThreadStage(&UCharacterLoadAsyncAction::LoadModelAnimations_GameThread);
}

void UCharacterLoadAsyncAction::LoadModelAnimations_GameThread()
{
    check(IsInGameThread());
    GameThreadStageTimer.Invalidate();
    if (bCancelled || bFinished)
    {
        FinishAndRelease();
        return;
    }
    if (!IsValid(CurrentLoadedAsset) || !IsValid(PendingSkeletalMesh) || !OwnerCharacter.IsValid())
    {
        FailLoad(TEXT("Character was released before animation creation"));
        return;
    }
    if (NextModelAnimation >= ModelAnimationIds.Num())
    {
        ScheduleGameThreadStage(&UCharacterLoadAsyncAction::CommitRuntimeMesh_GameThread);
        return;
    }

    const int32 Id = ModelAnimationIds[NextModelAnimation];
    if (PendingModelAnimation.animation_id != Id)
    {
        TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> Reader;
        FGWorldArchiveRange Range;
        if (!CurrentLoadedAsset->PrepareAnimationRead(Id, Reader, Range))
        {
            FailLoad(TEXT("Animation range was released"));
            return;
        }

        const auto Cancellation = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
        TableReadCancellation = Cancellation;
        bTableReadInFlight = true;
        TWeakObjectPtr<UCharacterLoadAsyncAction> WeakThis(this);
        const bool bQueued = FSafeFileIO::RunTrackedWorker([WeakThis, Reader, Range, Id, Cancellation]()
        {
            v3d::animation Clip;
            FString Error;
            const bool bSuccess = !Cancellation->Load() && !FSafeFileIO::IsShuttingDown()
                && Reader->ReadAnimationRange(Range, Clip, Error) && Clip.animation_id == Id;
            if (!bSuccess && Error.IsEmpty()) Error = TEXT("Animation read cancelled or identity mismatch");

            // Terminal callbacks must run even during shutdown to release the action's registration.
            FSafeFileIO::DispatchTrackedGameThread(
                [WeakThis, Cancellation, bSuccess, Clip = MoveTemp(Clip), Error = MoveTemp(Error)]() mutable
                {
                    UCharacterLoadAsyncAction* Self = WeakThis.Get();
                    if (!Self || Self->TableReadCancellation.Get() != &Cancellation.Get()) return;
                    Self->bTableReadInFlight = false;
                    Self->TableReadCancellation.Reset();
                    if (Self->bCancelled || Self->bFinished || Cancellation->Load() || FSafeFileIO::IsShuttingDown())
                    {
                        Self->CancelAndRelease();
                        return;
                    }
                    if (!bSuccess)
                    {
                        Self->FailLoad(Error);
                        return;
                    }
                    Self->PendingModelAnimation = MoveTemp(Clip);
                    Self->ScheduleGameThreadStage(&UCharacterLoadAsyncAction::LoadModelAnimations_GameThread);
                }, true);
        }, true);
        if (!bQueued)
        {
            bTableReadInFlight = false;
            TableReadCancellation.Reset();
            FailLoad(TEXT("Animation read could not be queued"));
        }
        return;
    }

    if (PendingModelAnimation.skin_index == DetectedSkinIndex)
    {
        UAnimSequence* Sequence = nullptr;
        FString Error;
        if (!FV3DRuntimeSafety::ExecuteSynchronousOperation(TEXT("Create baked model animation"), [&]
            { Sequence = V3DModelAnimation::Create(PendingModelAnimation, PendingSkeletalMesh, Error); }))
        {
            ScheduleGameThreadStage(&UCharacterLoadAsyncAction::LoadModelAnimations_GameThread);
            return;
        }
        if (!IsValid(Sequence))
        {
            UE_LOG(LogTemp, Warning, TEXT("Skipping invalid embedded character animation id=%d (%s): %s"),
                Id, *FilePath, *Error);
        }
        else
        {
            FString AnimNameStr = UTF8_TO_TCHAR(PendingModelAnimation.name.c_str());
            AnimNameStr.TrimStartAndEndInline();
            if (AnimNameStr.IsEmpty())
            {
                AnimNameStr = FString::Printf(TEXT("Anim_%d"), Id);
            }
            FName Name(*AnimNameStr);
            if (PendingModelAnimations.Contains(Name))
            {
                Name = FName(*FString::Printf(TEXT("%s_%d"), *AnimNameStr, Id));
            }
            if (!PendingModelAnimations.Contains(Name))
            {
                PendingModelAnimations.Add(Name, Sequence);
            }
        }
    }
    PendingModelAnimation = {};
    ++NextModelAnimation;
    ScheduleGameThreadStage(&UCharacterLoadAsyncAction::LoadModelAnimations_GameThread);
}

void UCharacterLoadAsyncAction::CommitRuntimeMesh_GameThread()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("CommitRuntimeMesh_GameThread must run on the game thread")))
    {
        return;
    }

    GameThreadStageTimer.Invalidate();
    if (bCancelled || bFinished)
    {
        FinishAndRelease();
        return;
    }

    ACharacterController* Owner = OwnerCharacter.Get();
    USkeletalMesh* MeshToCommit = PendingSkeletalMesh.Get();
    UPhysicsAsset* PhysicsToCommit = PendingRuntimePhysicsAsset.Get();
    USkeleton* SkeletonToCommit = CurrentRuntimeSkeleton.Get();

    const bool bSuccess =
        IsValid(Owner) && IsValid(MeshToCommit) &&
        Owner->CommitRuntimeCharacterResources(
            MeshToCommit,
            PhysicsToCommit,
            SkeletonToCommit, PendingModelAnimations);

    if (bSuccess)
    {
        Owner->ApplyAuthoredBlendShapes(PendingBlendShapeDefaults, PendingBlendShapeEvents);
        // Ownership has moved to ACharacterController. Do not clear these committed resources in
        // FinishAndRelease; resetting the action's refs is enough.
        PendingSkeletalMesh = nullptr;
        PendingRuntimePhysicsAsset = nullptr;
        CurrentRuntimeSkeleton = nullptr;
    }
    else
    {
        ReleaseTransientRuntimeObject(PendingRuntimePhysicsAsset);
        ReleaseTransientRuntimeObject(PendingSkeletalMesh);
    }

    OnProgress.Broadcast(1.0f);
    OnCompleted.Broadcast(bSuccess);
    FinishAndRelease();
}

void UCharacterLoadAsyncAction::ScheduleGameThreadStage(
    void (UCharacterLoadAsyncAction::*StageFunction)())
{
    if (!ensureMsgf(IsInGameThread(), TEXT("Character load stage scheduling must run on the game thread")))
    {
        return;
    }

    if (bCancelled || bFinished || StageFunction == nullptr)
    {
        FinishAndRelease();
        return;
    }

    ClearGameThreadStageTimer();
    ACharacterController* Owner = OwnerCharacter.Get();
    UWorld* World = IsValid(Owner) ? Owner->GetWorld() : nullptr;
    if (!World)
    {
        FailLoad(TEXT("Character owner world became invalid while scheduling a game-thread stage"));
        return;
    }

    TWeakObjectPtr<UCharacterLoadAsyncAction> WeakThis(this);
    FTimerDelegate Delegate = FTimerDelegate::CreateLambda([WeakThis, StageFunction]()
    {
        if (UCharacterLoadAsyncAction* StrongThis = WeakThis.Get())
        {
            (StrongThis->*StageFunction)();
        }
    });
    GameThreadStageTimer = World->GetTimerManager().SetTimerForNextTick(Delegate);
}

void UCharacterLoadAsyncAction::ClearGameThreadStageTimer()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("Character load timer mutation must run on the game thread")))
    {
        return;
    }

    if (!GameThreadStageTimer.IsValid())
    {
        return;
    }

    if (ACharacterController* Owner = OwnerCharacter.Get())
    {
        if (UWorld* World = Owner->GetWorld())
        {
            World->GetTimerManager().ClearTimer(GameThreadStageTimer);
        }
    }
    GameThreadStageTimer.Invalidate();
}

bool UCharacterLoadAsyncAction::ResolveCharacterSkin(UWorldBakedModelAsset* Asset)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("ResolveCharacterSkin must run on the game thread")))
    {
        return false;
    }

    DetectedMeshIndices.Reset();
    DetectedSkinIndex = INDEX_NONE;
    PendingModelAnimations.Reset();
    ModelAnimationIds.Reset();
    PendingModelAnimation = {};
    NextModelAnimation = 0;
    if (!IsValid(Asset))
    {
        return false;
    }

    const int32 MeshCount = Asset->GetNumMeshes();
    const TArray<FglTFRuntimeNode>& Nodes = Asset->GetNodes();
    constexpr int32 MaxSafeCharacterNodeCount = 65536;
    if (MeshCount <= 0 || Nodes.Num() > MaxSafeCharacterNodeCount)
    {
        return false;
    }

    // Group all valid skinned meshes by SkinIndex using sparse manifest keys (HasMesh / HasSkin)
    // rather than dense array bounds, because baked node/mesh indices can be non-contiguous.
    TMap<int32, TArray<int32>> MeshesBySkin;
    for (const FglTFRuntimeNode& Node : Nodes)
    {
        if (Node.MeshIndex >= 0 && Asset->HasMesh(Node.MeshIndex)
            && Node.SkinIndex >= 0 && Asset->HasSkin(Node.SkinIndex))
        {
            MeshesBySkin.FindOrAdd(Node.SkinIndex).AddUnique(Node.MeshIndex);
        }
    }

    // Fallback: if the baked archive stores valid skin(s) and mesh(es) whose nodes lacked direct
    // SkinIndex links, bind the primary skin to all available baked meshes.
    if (MeshesBySkin.IsEmpty())
    {
        TArray<int32> SkinIds;
        TArray<int32> MeshIds;
        Asset->GetSkinIndices(SkinIds);
        Asset->GetMeshIndices(MeshIds);
        if (!SkinIds.IsEmpty() && !MeshIds.IsEmpty())
        {
            MeshesBySkin.Add(SkinIds[0], MoveTemp(MeshIds));
        }
    }
    if (MeshesBySkin.IsEmpty())
    {
        return false;
    }

    int32 BestSkin = INDEX_NONE;
    int32 BestCount = -1;
    for (const TPair<int32, TArray<int32>>& Pair : MeshesBySkin)
    {
        if (Pair.Value.Num() > BestCount || (Pair.Value.Num() == BestCount && (BestSkin == INDEX_NONE || Pair.Key < BestSkin)))
        {
            BestSkin = Pair.Key;
            BestCount = Pair.Value.Num();
        }
    }
    if (BestSkin == INDEX_NONE)
    {
        return false;
    }

    DetectedSkinIndex = BestSkin;
    DetectedMeshIndices = MoveTemp(MeshesBySkin.FindChecked(BestSkin));
    return !DetectedMeshIndices.IsEmpty();
}

void UCharacterLoadAsyncAction::FailLoad(const FString& Reason)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("FailLoad must run on the game thread")))
    {
        return;
    }

    if (bFinished)
    {
        return;
    }

    UE_LOG(LogTemp, Warning, TEXT("%s"), *Reason);
    FSimulatorFileServices::WriteLogAsync(TEXT("CharacterLoadAsyncAction"), Reason);
    OnProgress.Broadcast(1.0f);
    OnCompleted.Broadcast(false);
    FinishAndRelease();
}

void UCharacterLoadAsyncAction::ReleaseCurrentAsset()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("ReleaseCurrentAsset must run on the game thread")))
    {
        return;
    }

    CurrentLoadedAsset = nullptr;
    PendingModelAnimations.Empty();
    ModelAnimationIds.Empty();
    PendingModelAnimation = {};
    NextModelAnimation = 0;

    ReleaseTransientRuntimeObject(PendingRuntimePhysicsAsset);
    ReleaseTransientRuntimeObject(PendingSkeletalMesh);
    ReleaseTransientRuntimeObject(CurrentRuntimeSkeleton);
    PendingRuntimePhysicsAsset = nullptr;
    PendingSkeletalMesh = nullptr;
    CurrentRuntimeSkeleton = nullptr;
    SourceSkeletonReferenceGuard = nullptr;
    SourceMaterialReferenceGuard = nullptr;
}

void UCharacterLoadAsyncAction::CancelAndRelease()
{
    if (!IsInGameThread())
    {
        TWeakObjectPtr<UCharacterLoadAsyncAction> WeakThis(this);
        if (!FSafeFileIO::DispatchTrackedGameThread([WeakThis]()
        {
            if (UCharacterLoadAsyncAction* StrongThis = WeakThis.Get())
            {
                StrongThis->CancelAndRelease();
            }
        }))
        {
            // Shutdown owns final UObject teardown once new game-thread continuations are rejected.
            return;
        }
        return;
    }

    bCancelled = true;
    if (TableReadCancellation.IsValid()) TableReadCancellation->Store(true);
    if (MeshLoadCancellation.IsValid()) MeshLoadCancellation->Increment();
    ClearGameThreadStageTimer();
    OnCompleted.Clear();
    OnProgress.Clear();
    OwnerCharacter.Reset();
    FilePath.Reset();

    // Keep the action alive until the outstanding range read/finalizer callback has drained.
    TryFinishCancelledRequest();
}

bool UCharacterLoadAsyncAction::HasAsyncWorkInFlight() const
{
    return bTableReadInFlight || bMeshLoadInFlight;
}

void UCharacterLoadAsyncAction::TryFinishCancelledRequest()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("Cancelled character-load finalization must run on the game thread")))
    {
        return;
    }

    if (bCancelled && !bFinished && !HasAsyncWorkInFlight())
    {
        FinishAndRelease();
    }
}

void UCharacterLoadAsyncAction::FinishAndRelease()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("FinishAndRelease must run on the game thread")))
    {
        return;
    }

    if (bFinished)
    {
        return;
    }

    if (HasAsyncWorkInFlight())
    {
        // Cancellation may arrive while parser/JSON/glTFRuntime work is still running. Keep this
        // action registered and its UObject references alive until every GT drain callback fires.
        bCancelled = true;
        if (TableReadCancellation.IsValid()) TableReadCancellation->Store(true);
        if (MeshLoadCancellation.IsValid()) MeshLoadCancellation->Increment();
        return;
    }

    bFinished = true;
    bCancelled = true;
    bMeshLoadInFlight = false;
    TableReadCancellation.Reset();
    MeshLoadCancellation.Reset();
    ClearGameThreadStageTimer();
    ReleaseCurrentAsset();
    OnCompleted.Clear();
    OnProgress.Clear();
    OwnerCharacter.Reset();
    FilePath.Reset();
    SetReadyToDestroy();

    // The owner may have queued a newer character while this request's worker/finalizer was
    // draining. Notify it only after all parser/generated-object references have been released.
    TWeakObjectPtr<ACharacterController> Observer = ReleaseObserver;
    ReleaseObserver.Reset();
    if (ACharacterController* Character = Observer.Get())
    {
        Character->HandleCharacterLoadActionReleased(this);
    }
}
