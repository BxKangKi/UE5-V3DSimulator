// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Format/v3d.h"
#include "System/ProjectTypes.h"
#include "System/WorldArchive.h"
#include "ProjectConfig.generated.h"

UENUM(BlueprintType)
enum class EV3DWorldPermissionMode : uint8
{
    /** Both reading/playing and modifying/importing are open (unencrypted). */
    Open = 0,
    /** Reading/playing is open; modifying/importing requires authentication. */
    ReadOnly = 1,
    /** Both reading/playing and modifying/importing require authentication (ChaCha20-Poly1305 encrypted). */
    Protected = 2
};

UENUM(BlueprintType)
enum class EV3DWorldAuthMethod : uint8
{
    None = 0,
    /** Password authentication (PBKDF2-HMAC-SHA256). */
    Password = 1,
    /** Automatic sibling .v3k keyfile placed beside the .v3d archive. */
    KeyFile = 2,
    /** Online ID + password authentication over HTTPS returning the decryption key. */
    Online = 3
};

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FV3DSimulatorProjectSummary
{
    GENERATED_BODY()

    UPROPERTY(BlueprintReadOnly, Category="Project") FString FolderName;
    UPROPERTY(BlueprintReadOnly, Category="Project") FString DisplayName;
    UPROPERTY(BlueprintReadOnly, Category="Project") FGuid UUID;
    UPROPERTY(BlueprintReadOnly, Category="Project") EV3DSimulatorProjectType ProjectType = EV3DSimulatorProjectType::World;
    /** World-only: mounts built V3D module packs from V3Ds/Modules/<Project>.v3dx (V3D_TYPE_MODULE) files. */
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
    /** World-only: mounts built V3D module packs from V3Ds/Modules/<Project>.v3dx (V3D_TYPE_MODULE) files. */
    UPROPERTY(BlueprintReadOnly, Category="Project") bool bAllowProjectAssets = false;
    /** Required V3D module dependency UUIDs (.v3dx, V3D_TYPE_MODULE) for this world or module. */
    UPROPERTY(BlueprintReadOnly, Category="Project") TArray<FString> RequiredModules;
    /** World-only (when bAllowProjectAssets is true): allowed external .v3dx module UUIDs (empty = allow any). */
    UPROPERTY(BlueprintReadOnly, Category="Project") TArray<FString> AllowedModules;
    /** World-only: enables cycling between playable characters via player-switch input. */
    UPROPERTY(BlueprintReadOnly, Category="Project") bool bAllowPlayerSwitching = true;
    /** World-only: default playable character selector (UUID, Name, or DisplayName). Empty selects the first playable character. */
    UPROPERTY(BlueprintReadOnly, Category="Project") FString DefaultPlayerCharacter;
    /** World-only: world icon image asset UUID (resolved from project image assets). Empty uses default icon. */
    UPROPERTY(BlueprintReadOnly, Category="Project") FString WorldIcon;
    /** Automatically classifies nodes sharing a linked mesh (e.g. Blender Alt+D) as instances even without ;INST suffix. */
    UPROPERTY(BlueprintReadOnly, Category="Project") bool bAutoDetectLinkedInstances = false;
    /** Generates Lumen surface cache cards (v3d.lumencard) during archive build. */
    UPROPERTY(BlueprintReadOnly, Category="Project") bool bBuildLumenCards = true;
    /** Generates navigation mesh metadata (v3d.navmesh) during archive build. */
    UPROPERTY(BlueprintReadOnly, Category="Project") bool bBuildNavMesh = true;
    /** Built .v3d permission mode: Open (both), ReadOnly (modify requires auth), Protected (read & modify require auth). */
    UPROPERTY(BlueprintReadOnly, Category="Project") EV3DWorldPermissionMode WorldPermissionMode = EV3DWorldPermissionMode::Open;
    /** Authentication method for ReadOnly / Protected .v3d archives: Password, KeyFile (.v3k), or Online (HTTPS). */
    UPROPERTY(BlueprintReadOnly, Category="Project") EV3DWorldAuthMethod WorldAuthMethod = EV3DWorldAuthMethod::None;
    /** Salted PBKDF2-HMAC-SHA256 hex digest of the world password. */
    UPROPERTY(BlueprintReadOnly, Category="Project") FString WorldPasswordHash;
    /** Optional authoring plaintext password in project.json (used when building Password-protected .v3d). */
    UPROPERTY(BlueprintReadOnly, Category="Project") FString WorldPassword;
    /** HTTPS server endpoint used when WorldAuthMethod == Online. */
    UPROPERTY(BlueprintReadOnly, Category="Project") FString WorldAuthServerUrl;
    /** Optional key identifier sent to the online auth server. */
    UPROPERTY(BlueprintReadOnly, Category="Project") FString WorldAuthKeyId;

    FString GetDisplayName(const FString& FolderFallback = FString()) const;
    FGWorldArchiveCryptoOptions BuildArchiveCryptoOptions() const;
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

    /** Parses/formats WorldPermissionMode and WorldAuthMethod strings. */
    V3DSIMULATOR_API EV3DWorldPermissionMode ParsePermissionMode(const FString& Text);
    V3DSIMULATOR_API FString PermissionModeToString(EV3DWorldPermissionMode Mode);
    V3DSIMULATOR_API EV3DWorldAuthMethod ParseAuthMethod(const FString& Text, EV3DWorldPermissionMode Mode);
    V3DSIMULATOR_API FString AuthMethodToString(EV3DWorldAuthMethod Method);
    /** Formats a compact summary badge (e.g. "Read-Only (Password)", "Protected (v3k)") or empty for Open. */
    V3DSIMULATOR_API FString FormatAccessSummary(EV3DWorldPermissionMode Mode, EV3DWorldAuthMethod Method);

    /** Computes a PBKDF2-HMAC-SHA256 hash string for world password verification. */
    V3DSIMULATOR_API FString ComputePasswordHash(const FString& PlainPassword);

    /** Verifies CandidatePassword against WorldPasswordHash or WorldPassword in Config. */
    V3DSIMULATOR_API bool VerifyWorldPassword(const FV3DSimulatorProjectConfig& Config, const FString& CandidatePassword);

}
