// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "System/ProjectTypes.h"
#include "ProjectConfig.generated.h"

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FV3DSimulatorProjectSummary
{
    GENERATED_BODY()

    UPROPERTY(BlueprintReadOnly, Category="Project") FString FolderName;
    UPROPERTY(BlueprintReadOnly, Category="Project") FString DisplayName;
    UPROPERTY(BlueprintReadOnly, Category="Project") FGuid UUID;
    UPROPERTY(BlueprintReadOnly, Category="Project") EV3DSimulatorProjectType ProjectType = EV3DSimulatorProjectType::World;
    /** World-only: mounts built V3D module packs from V3Ds/<Project>.v3dm files. */
    UPROPERTY(BlueprintReadOnly, Category="Project") bool bAllowProjectAssets = false;
};

/** Canonical typed view of Projects/<Project>/project.json. Unknown project-specific fields remain in the source DOM. */
USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FV3DSimulatorProjectConfig
{
    GENERATED_BODY()

    UPROPERTY(BlueprintReadOnly, Category="Project") FGuid UUID;
    UPROPERTY(BlueprintReadOnly, Category="Project") FString Name;
    UPROPERTY(BlueprintReadOnly, Category="Project") int32 Version = 1;
    UPROPERTY(BlueprintReadOnly, Category="Project") EV3DSimulatorProjectType ProjectType = EV3DSimulatorProjectType::World;
    UPROPERTY(BlueprintReadOnly, Category="Project") FString WorldName;
    UPROPERTY(BlueprintReadOnly, Category="Project") FString Notes;
    /** World-only: mounts built V3D module packs from V3Ds/<Project>.v3dm files. */
    UPROPERTY(BlueprintReadOnly, Category="Project") bool bAllowProjectAssets = false;
    /** Automatically classifies nodes sharing a linked mesh (e.g. Blender Alt+D) as instances even without ;INST suffix. */
    UPROPERTY(BlueprintReadOnly, Category="Project") bool bAutoDetectLinkedInstances = false;
    /** Prevents editing this world in Project Editor and World Selection when true. */
    UPROPERTY(BlueprintReadOnly, Category="Project") bool bLockWorldEdit = false;
    /** Protects world editing and GLB export with a password (playing never prompts). */
    UPROPERTY(BlueprintReadOnly, Category="Project") bool bEncryptWorld = false;
    /** Salted SHA-1 hex digest of the world password (preferred over plaintext). */
    UPROPERTY(BlueprintReadOnly, Category="Project") FString WorldPasswordHash;
    /** Optional authoring plaintext password in project.json (normalized/verified automatically). */
    UPROPERTY(BlueprintReadOnly, Category="Project") FString WorldPassword;

    FString GetDisplayName(const FString& FolderFallback = FString()) const;
};

namespace V3DSimulatorProjectConfig
{
    /** Parses a canonicalized DOM. Missing mandatory keys should be normalized before calling this. */
    V3DSIMULATOR_API bool Parse(
        const TSharedPtr<FJsonObject>& Json,
        const FString& FolderFallback,
        FV3DSimulatorProjectConfig& OutConfig,
        FString& OutError);

    /** Loads, upgrades and persists project.json while preserving unrelated project/world settings. */
    V3DSIMULATOR_API bool Load(
        const FString& ConfigPath,
        const FString& FolderFallback,
        FV3DSimulatorProjectConfig& OutConfig,
        TSharedPtr<FJsonObject>* OutJson,
        FString& OutError);

    /** Canonicalizes a mutable config DOM and reports whether it changed. */
    V3DSIMULATOR_API bool Normalize(
        const TSharedRef<FJsonObject>& Json,
        const FString& FolderFallback,
        bool& bOutChanged,
        FString& OutError);

    /** Computes a deterministic salted SHA-1 hex digest for world encryption password verification. */
    V3DSIMULATOR_API FString ComputePasswordHash(const FString& PlainPassword);

    /** Verifies CandidatePassword against WorldPasswordHash or WorldPassword in Config. */
    V3DSIMULATOR_API bool VerifyWorldPassword(const FV3DSimulatorProjectConfig& Config, const FString& CandidatePassword);

}
