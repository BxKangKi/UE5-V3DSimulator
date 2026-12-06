// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#include "System/ProjectConfig.h"

#include "Misc/Guid.h"
#include "Misc/SecureHash.h"
#include "System/JsonMetadata.h"
#include "System/SafeFileIO.h"

// File-specific scope prevents collisions when Unreal combines .cpp files for Unity builds.
namespace V3DProjectConfigPrivate
{
namespace
{
    bool SetStringIfDifferent(const TSharedRef<FJsonObject>& Json, const TCHAR* Key, const FString& Value)
    {
        FString Existing;
        if (Json->TryGetStringField(Key, Existing) && Existing == Value) return false;
        Json->SetStringField(Key, Value);
        return true;
    }

    bool SetBoolIfDifferent(const TSharedRef<FJsonObject>& Json, const TCHAR* Key, const bool Value)
    {
        bool Existing = false;
        if (Json->TryGetBoolField(Key, Existing) && Existing == Value) return false;
        Json->SetBoolField(Key, Value);
        return true;
    }

    bool SetIntIfDifferent(const TSharedRef<FJsonObject>& Json, const TCHAR* Key, const int32 Value)
    {
        double Existing = 0.0;
        if (Json->HasTypedField<EJson::Number>(Key)
            && Json->TryGetNumberField(Key, Existing)
            && FMath::IsNearlyEqual(Existing, static_cast<double>(Value), 1e-4))
        {
            return false;
        }
        Json->SetNumberField(Key, Value);
        return true;
    }

    bool RemoveIfPresent(const TSharedRef<FJsonObject>& Json, const TCHAR* Key)
    {
        if (!Json->HasField(Key)) return false;
        Json->RemoveField(Key);
        return true;
    }

    bool NormalizeModuleUuidArray(
        const TSharedRef<FJsonObject>& Json,
        const TCHAR* Key,
        bool& bOutChanged,
        FString& OutError)
    {
        if (!Json->HasField(Key))
        {
            Json->SetArrayField(Key, TArray<TSharedPtr<FJsonValue>>());
            bOutChanged = true;
            return true;
        }
        const TArray<TSharedPtr<FJsonValue>>* RawArray = nullptr;
        if (!Json->TryGetArrayField(Key, RawArray) || !RawArray)
        {
            OutError = FString::Printf(TEXT("Project config field '%s' must be a JSON array of module UUID strings."), Key);
            return false;
        }
        TArray<FString> Normalized;
        TSet<FString> Seen;
        Normalized.Reserve(RawArray->Num());
        bool bArrayChanged = false;
        for (const TSharedPtr<FJsonValue>& Entry : *RawArray)
        {
            FString RawUuid;
            if (!Entry.IsValid() || !Entry->TryGetString(RawUuid))
            {
                OutError = FString::Printf(TEXT("Project config field '%s' contains a non-string entry."), Key);
                return false;
            }
            const FString Trimmed = RawUuid.TrimStartAndEnd();
            if (Trimmed.IsEmpty())
            {
                bArrayChanged = true;
                continue;
            }
            FGuid ParsedGuid;
            if (!FGuid::Parse(Trimmed, ParsedGuid) || !ParsedGuid.IsValid())
            {
                OutError = FString::Printf(TEXT("Project config field '%s' contains invalid module UUID '%s'."), Key, *Trimmed);
                return false;
            }
            const FString Canonical = ParsedGuid.ToString(EGuidFormats::DigitsWithHyphensLower);
            if (Canonical != RawUuid) bArrayChanged = true;
            if (!Seen.Contains(Canonical))
            {
                Seen.Add(Canonical);
                Normalized.Add(Canonical);
            }
            else
            {
                bArrayChanged = true;
            }
        }
        if (bArrayChanged || Normalized.Num() != RawArray->Num())
        {
            TArray<TSharedPtr<FJsonValue>> OutArr;
            OutArr.Reserve(Normalized.Num());
            for (const FString& Id : Normalized)
            {
                OutArr.Add(MakeShared<FJsonValueString>(Id));
            }
            Json->SetArrayField(Key, MoveTemp(OutArr));
            bOutChanged = true;
        }
        return true;
    }

    bool ParseModuleUuidArray(
        const TSharedPtr<FJsonObject>& Json,
        const TCHAR* Key,
        TArray<FString>& OutUuids,
        FString& OutError)
    {
        OutUuids.Reset();
        if (!Json.IsValid() || !Json->HasField(Key)) return true;
        const TArray<TSharedPtr<FJsonValue>>* RawArray = nullptr;
        if (!Json->TryGetArrayField(Key, RawArray) || !RawArray)
        {
            OutError = FString::Printf(TEXT("Project config field '%s' must be a JSON array of module UUID strings."), Key);
            return false;
        }
        TSet<FString> Seen;
        OutUuids.Reserve(RawArray->Num());
        for (const TSharedPtr<FJsonValue>& Entry : *RawArray)
        {
            FString RawUuid;
            if (!Entry.IsValid() || !Entry->TryGetString(RawUuid))
            {
                OutError = FString::Printf(TEXT("Project config field '%s' contains a non-string entry."), Key);
                return false;
            }
            const FString Trimmed = RawUuid.TrimStartAndEnd();
            if (Trimmed.IsEmpty()) continue;
            FGuid ParsedGuid;
            if (!FGuid::Parse(Trimmed, ParsedGuid) || !ParsedGuid.IsValid())
            {
                OutError = FString::Printf(TEXT("Project config field '%s' contains invalid module UUID '%s'."), Key, *Trimmed);
                return false;
            }
            const FString Canonical = ParsedGuid.ToString(EGuidFormats::DigitsWithHyphensLower);
            if (!Seen.Contains(Canonical))
            {
                Seen.Add(Canonical);
                OutUuids.Add(Canonical);
            }
        }
        return true;
    }
}
} // namespace V3DProjectConfigPrivate

FString FV3DSimulatorProjectConfig::GetDisplayName(const FString& FolderFallback) const
{
    if (!Name.IsEmpty()) return Name;
    if (ProjectType == EV3DSimulatorProjectType::World && !WorldName.IsEmpty()) return WorldName;
    return FolderFallback;
}

FGWorldArchiveCryptoOptions FV3DSimulatorProjectConfig::BuildArchiveCryptoOptions() const
{
    FGWorldArchiveCryptoOptions Opts;
    switch (WorldPermissionMode)
    {
    case EV3DWorldPermissionMode::ReadOnly:  Opts.PermissionMode = V3D_PERM_READ_ONLY; break;
    case EV3DWorldPermissionMode::Protected: Opts.PermissionMode = V3D_PERM_PROTECTED; break;
    default:                                 Opts.PermissionMode = V3D_PERM_OPEN; break;
    }
    switch (WorldAuthMethod)
    {
    case EV3DWorldAuthMethod::Password: Opts.AuthMethod = V3D_AUTH_PASSWORD; break;
    case EV3DWorldAuthMethod::KeyFile:  Opts.AuthMethod = V3D_AUTH_KEYFILE; break;
    case EV3DWorldAuthMethod::Online:   Opts.AuthMethod = V3D_AUTH_ONLINE; break;
    default:                            Opts.AuthMethod = V3D_AUTH_NONE; break;
    }
    if (Opts.PermissionMode != V3D_PERM_OPEN && Opts.AuthMethod == V3D_AUTH_NONE)
    {
        Opts.AuthMethod = V3D_AUTH_PASSWORD;
    }
    Opts.Password = WorldPassword;
    Opts.AuthServerUrl = WorldAuthServerUrl;
    Opts.AuthKeyId = WorldAuthKeyId;
    return Opts;
}

EV3DWorldPermissionMode V3DSimulatorProjectConfig::ParsePermissionMode(const FString& Text)
{
    const FString Clean = Text.TrimStartAndEnd();
    if (Clean.Equals(TEXT("ReadOnly"), ESearchCase::IgnoreCase) || Clean.Equals(TEXT("Read-Only"), ESearchCase::IgnoreCase))
        return EV3DWorldPermissionMode::ReadOnly;
    if (Clean.Equals(TEXT("Protected"), ESearchCase::IgnoreCase))
        return EV3DWorldPermissionMode::Protected;
    return EV3DWorldPermissionMode::Open;
}

FString V3DSimulatorProjectConfig::PermissionModeToString(EV3DWorldPermissionMode Mode)
{
    switch (Mode)
    {
    case EV3DWorldPermissionMode::ReadOnly:  return TEXT("ReadOnly");
    case EV3DWorldPermissionMode::Protected: return TEXT("Protected");
    default:                                 return TEXT("Open");
    }
}

EV3DWorldAuthMethod V3DSimulatorProjectConfig::ParseAuthMethod(const FString& Text, EV3DWorldPermissionMode Mode)
{
    if (Mode == EV3DWorldPermissionMode::Open) return EV3DWorldAuthMethod::None;
    const FString Clean = Text.TrimStartAndEnd();
    if (Clean.Equals(TEXT("KeyFile"), ESearchCase::IgnoreCase) || Clean.Equals(TEXT("v3k"), ESearchCase::IgnoreCase))
        return EV3DWorldAuthMethod::KeyFile;
    if (Clean.Equals(TEXT("Online"), ESearchCase::IgnoreCase))
        return EV3DWorldAuthMethod::Online;
    if (Clean.Equals(TEXT("Password"), ESearchCase::IgnoreCase))
        return EV3DWorldAuthMethod::Password;
    return EV3DWorldAuthMethod::Password;
}

FString V3DSimulatorProjectConfig::AuthMethodToString(EV3DWorldAuthMethod Method)
{
    switch (Method)
    {
    case EV3DWorldAuthMethod::Password: return TEXT("Password");
    case EV3DWorldAuthMethod::KeyFile:  return TEXT("KeyFile");
    case EV3DWorldAuthMethod::Online:   return TEXT("Online");
    default:                            return TEXT("None");
    }
}

FString V3DSimulatorProjectConfig::FormatAccessSummary(EV3DWorldPermissionMode Mode, EV3DWorldAuthMethod Method)
{
    FString Summary;
    if (Mode == EV3DWorldPermissionMode::ReadOnly)
    {
        Summary = TEXT("Read-Only");
    }
    else if (Mode == EV3DWorldPermissionMode::Protected)
    {
        Summary = TEXT("Protected");
    }
    if (Summary.IsEmpty())
    {
        return Summary;
    }

    switch (Method)
    {
    case EV3DWorldAuthMethod::KeyFile:  Summary += TEXT(" (v3k)"); break;
    case EV3DWorldAuthMethod::Online:   Summary += TEXT(" (Online)"); break;
    case EV3DWorldAuthMethod::Password: Summary += TEXT(" (Password)"); break;
    default: break;
    }
    return Summary;
}

bool V3DSimulatorProjectConfig::Normalize(
    const TSharedRef<FJsonObject>& Json,
    const FString& FolderFallback,
    bool& bOutChanged,
    FString& OutError)
{
    bOutChanged = false;
    OutError.Reset();

    if (Json->HasField(V3DSimulatorJsonMetadata::Version) && !V3DSimulatorJsonMetadata::IsSupportedVersion(Json))
    {
        OutError = TEXT("Cannot normalize an unsupported project Version.");
        return false;
    }
    const FString SafeFallback = FolderFallback.TrimStartAndEnd();
    if (SafeFallback.IsEmpty())
    {
        OutError = TEXT("Project folder name is empty.");
        return false;
    }

    FString TypeText;
    EV3DSimulatorProjectType Type = EV3DSimulatorProjectType::World;
    if (!Json->TryGetStringField(V3DSimulatorJsonMetadata::ProjectType, TypeText) || TypeText.TrimStartAndEnd().IsEmpty())
    {
        TypeText = TEXT("World");
        bOutChanged |= V3DProjectConfigPrivate::SetStringIfDifferent(Json, V3DSimulatorJsonMetadata::ProjectType, TypeText);
    }
    if (!V3DSimulatorProjectTypes::TryParse(TypeText, Type))
    {
        OutError = FString::Printf(TEXT("Unsupported ProjectType '%s'."), *TypeText);
        return false;
    }
    bOutChanged |= V3DProjectConfigPrivate::SetStringIfDifferent(Json, V3DSimulatorJsonMetadata::ProjectType, V3DSimulatorProjectTypes::ToString(Type));

    FString UUIDText;
    FGuid UUID;
    if (!Json->TryGetStringField(V3DSimulatorJsonMetadata::UUID, UUIDText)
        || !FGuid::Parse(UUIDText, UUID) || !UUID.IsValid())
    {
        bOutChanged |= V3DProjectConfigPrivate::SetStringIfDifferent(
            Json, V3DSimulatorJsonMetadata::UUID,
            FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower));
    }

    FString Name;
    Json->TryGetStringField(V3DSimulatorJsonMetadata::Name, Name);
    Name.TrimStartAndEndInline();
    if (Name.IsEmpty()) Name = SafeFallback;
    bOutChanged |= V3DProjectConfigPrivate::SetStringIfDifferent(Json, V3DSimulatorJsonMetadata::Name, Name);
    bOutChanged |= V3DProjectConfigPrivate::SetIntIfDifferent(Json, V3DSimulatorJsonMetadata::Version, V3DSimulatorJsonMetadata::SchemaVersion);

    // project.json is a Project document, never an Asset document.
    bOutChanged |= V3DProjectConfigPrivate::RemoveIfPresent(Json, V3DSimulatorJsonMetadata::AssetType);
    bOutChanged |= V3DProjectConfigPrivate::RemoveIfPresent(Json, V3DSimulatorJsonMetadata::ModelType);

    bool bAutoInst = false;
    if (!Json->TryGetBoolField(V3DSimulatorJsonMetadata::AutoDetectLinkedInstances, bAutoInst))
    {
        bOutChanged |= V3DProjectConfigPrivate::SetBoolIfDifferent(Json, V3DSimulatorJsonMetadata::AutoDetectLinkedInstances, false);
    }
    bool bBuildLumen = true;
    if (!Json->TryGetBoolField(V3DSimulatorJsonMetadata::BuildLumenCards, bBuildLumen))
    {
        bOutChanged |= V3DProjectConfigPrivate::SetBoolIfDifferent(Json, V3DSimulatorJsonMetadata::BuildLumenCards, true);
    }
    bool bBuildNav = true;
    if (!Json->TryGetBoolField(V3DSimulatorJsonMetadata::BuildNavMesh, bBuildNav))
    {
        bOutChanged |= V3DProjectConfigPrivate::SetBoolIfDifferent(Json, V3DSimulatorJsonMetadata::BuildNavMesh, true);
    }
    if (!V3DProjectConfigPrivate::NormalizeModuleUuidArray(Json, V3DSimulatorJsonMetadata::RequiredModules, bOutChanged, OutError))
    {
        return false;
    }

    bool bAllow = false;
    if (Type == EV3DSimulatorProjectType::World)
    {
        if (!Json->TryGetBoolField(V3DSimulatorJsonMetadata::AllowProjectAssets, bAllow))
        {
            bOutChanged |= V3DProjectConfigPrivate::SetBoolIfDifferent(Json, V3DSimulatorJsonMetadata::AllowProjectAssets, false);
        }
        if (!V3DProjectConfigPrivate::NormalizeModuleUuidArray(Json, V3DSimulatorJsonMetadata::AllowedModules, bOutChanged, OutError))
        {
            return false;
        }
        bool bAllowSwitch = true;
        if (!Json->TryGetBoolField(V3DSimulatorJsonMetadata::AllowPlayerSwitching, bAllowSwitch))
        {
            bOutChanged |= V3DProjectConfigPrivate::SetBoolIfDifferent(Json, V3DSimulatorJsonMetadata::AllowPlayerSwitching, true);
        }
        FString DefaultChar;
        if (!Json->TryGetStringField(V3DSimulatorJsonMetadata::DefaultPlayerCharacter, DefaultChar))
        {
            bOutChanged |= V3DProjectConfigPrivate::SetStringIfDifferent(Json, V3DSimulatorJsonMetadata::DefaultPlayerCharacter, FString());
        }
        else
        {
            DefaultChar.TrimStartAndEndInline();
            bOutChanged |= V3DProjectConfigPrivate::SetStringIfDifferent(Json, V3DSimulatorJsonMetadata::DefaultPlayerCharacter, DefaultChar);
        }
        FString WorldIconUuid;
        if (!Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldIcon, WorldIconUuid))
        {
            bOutChanged |= V3DProjectConfigPrivate::SetStringIfDifferent(Json, V3DSimulatorJsonMetadata::WorldIcon, FString());
        }
        else
        {
            WorldIconUuid.TrimStartAndEndInline();
            FGuid ParsedIcon;
            if (!WorldIconUuid.IsEmpty() && FGuid::Parse(WorldIconUuid, ParsedIcon) && ParsedIcon.IsValid())
            {
                WorldIconUuid = ParsedIcon.ToString(EGuidFormats::DigitsWithHyphensLower);
            }
            bOutChanged |= V3DProjectConfigPrivate::SetStringIfDifferent(Json, V3DSimulatorJsonMetadata::WorldIcon, WorldIconUuid);
        }
        bOutChanged |= V3DProjectConfigPrivate::RemoveIfPresent(Json, V3DSimulatorJsonMetadata::WorldIconData);
        FString WorldName;
        Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldName, WorldName);
        WorldName.TrimStartAndEndInline();
        if (WorldName.IsEmpty()) bOutChanged |= V3DProjectConfigPrivate::SetStringIfDifferent(Json, V3DSimulatorJsonMetadata::WorldName, Name);
        FString PermText;
        Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldPermissionMode, PermText);
        const EV3DWorldPermissionMode PermMode = ParsePermissionMode(PermText);
        bOutChanged |= V3DProjectConfigPrivate::SetStringIfDifferent(
            Json, V3DSimulatorJsonMetadata::WorldPermissionMode, PermissionModeToString(PermMode));
        FString AuthText;
        Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldAuthMethod, AuthText);
        const EV3DWorldAuthMethod AuthMethod = ParseAuthMethod(AuthText, PermMode);
        bOutChanged |= V3DProjectConfigPrivate::SetStringIfDifferent(
            Json, V3DSimulatorJsonMetadata::WorldAuthMethod, AuthMethodToString(AuthMethod));
        FString PlainPassword;
        if (Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldPassword, PlainPassword) && !PlainPassword.IsEmpty())
        {
            const FString ComputedHash = V3DSimulatorProjectConfig::ComputePasswordHash(PlainPassword);
            bOutChanged |= V3DProjectConfigPrivate::SetStringIfDifferent(Json, V3DSimulatorJsonMetadata::WorldPasswordHash, ComputedHash);
        }
    }
    else
    {
        bOutChanged |= V3DProjectConfigPrivate::RemoveIfPresent(Json, V3DSimulatorJsonMetadata::AllowProjectAssets);
        bOutChanged |= V3DProjectConfigPrivate::RemoveIfPresent(Json, V3DSimulatorJsonMetadata::AllowedModules);
        bOutChanged |= V3DProjectConfigPrivate::RemoveIfPresent(Json, V3DSimulatorJsonMetadata::AllowPlayerSwitching);
        bOutChanged |= V3DProjectConfigPrivate::RemoveIfPresent(Json, V3DSimulatorJsonMetadata::DefaultPlayerCharacter);
        bOutChanged |= V3DProjectConfigPrivate::RemoveIfPresent(Json, V3DSimulatorJsonMetadata::WorldIcon);
        bOutChanged |= V3DProjectConfigPrivate::RemoveIfPresent(Json, V3DSimulatorJsonMetadata::WorldIconData);
        bOutChanged |= V3DProjectConfigPrivate::RemoveIfPresent(Json, V3DSimulatorJsonMetadata::WorldName);
    }
    return true;
}

bool V3DSimulatorProjectConfig::Parse(
    const TSharedPtr<FJsonObject>& Json,
    const FString& FolderFallback,
    FV3DSimulatorProjectConfig& OutConfig,
    FString& OutError)
{
    OutConfig = FV3DSimulatorProjectConfig();
    OutError.Reset();
    if (!Json.IsValid()) { OutError = TEXT("Project project.json is invalid."); return false; }
    for (const TCHAR* Key : {TEXT("PhysicalMaterials"), TEXT("DefaultPhysicalMaterial"), TEXT("MaterialPhysicalMappings"), TEXT("FootstepMappings"), TEXT("SoundLists"), TEXT("Events")})
        if (Json->HasField(Key))
        { OutError = FString::Printf(TEXT("%s belongs in configs/physmats.json or configs/sounds.json, not project.json."), Key); return false; }

    FString TypeText;
    FString UUIDText;
    if (!Json->TryGetStringField(V3DSimulatorJsonMetadata::ProjectType, TypeText)
        || !V3DSimulatorProjectTypes::TryParse(TypeText, OutConfig.ProjectType))
    {
        OutError = TEXT("Project config requires a valid ProjectType.");
        return false;
    }
    if (!Json->TryGetStringField(V3DSimulatorJsonMetadata::UUID, UUIDText)
        || !FGuid::Parse(UUIDText, OutConfig.UUID) || !OutConfig.UUID.IsValid())
    {
        OutError = TEXT("Project config requires a valid UUID.");
        return false;
    }
    if (!Json->TryGetStringField(V3DSimulatorJsonMetadata::Name, OutConfig.Name))
    {
        OutError = TEXT("Project config requires Name.");
        return false;
    }
    OutConfig.Name.TrimStartAndEndInline();
    if (OutConfig.Name.IsEmpty()) { OutError = TEXT("Project Name is empty."); return false; }
    if (!V3DSimulatorJsonMetadata::IsSupportedVersion(Json))
    {
        OutError = TEXT("Unsupported project Version; use integer Version 1.");
        return false;
    }

    Json->TryGetStringField(V3DSimulatorJsonMetadata::Notes, OutConfig.Notes);
    Json->TryGetBoolField(V3DSimulatorJsonMetadata::AutoDetectLinkedInstances, OutConfig.bAutoDetectLinkedInstances);
    Json->TryGetBoolField(V3DSimulatorJsonMetadata::BuildLumenCards, OutConfig.bBuildLumenCards);
    Json->TryGetBoolField(V3DSimulatorJsonMetadata::BuildNavMesh, OutConfig.bBuildNavMesh);
    if (!V3DProjectConfigPrivate::ParseModuleUuidArray(Json, V3DSimulatorJsonMetadata::RequiredModules, OutConfig.RequiredModules, OutError))
    {
        return false;
    }

    if (OutConfig.ProjectType == EV3DSimulatorProjectType::World)
    {
        Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldName, OutConfig.WorldName);
        OutConfig.WorldName.TrimStartAndEndInline();
        if (OutConfig.WorldName.IsEmpty()) OutConfig.WorldName = OutConfig.Name.IsEmpty() ? FolderFallback : OutConfig.Name;
        Json->TryGetBoolField(V3DSimulatorJsonMetadata::AllowProjectAssets, OutConfig.bAllowProjectAssets);
        if (!V3DProjectConfigPrivate::ParseModuleUuidArray(Json, V3DSimulatorJsonMetadata::AllowedModules, OutConfig.AllowedModules, OutError))
        {
            return false;
        }
        Json->TryGetBoolField(V3DSimulatorJsonMetadata::AllowPlayerSwitching, OutConfig.bAllowPlayerSwitching);
        Json->TryGetStringField(V3DSimulatorJsonMetadata::DefaultPlayerCharacter, OutConfig.DefaultPlayerCharacter);
        OutConfig.DefaultPlayerCharacter.TrimStartAndEndInline();
        Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldIcon, OutConfig.WorldIcon);
        OutConfig.WorldIcon.TrimStartAndEndInline();
        FString PermText;
        Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldPermissionMode, PermText);
        OutConfig.WorldPermissionMode = ParsePermissionMode(PermText);
        FString AuthText;
        Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldAuthMethod, AuthText);
        OutConfig.WorldAuthMethod = ParseAuthMethod(AuthText, OutConfig.WorldPermissionMode);
        Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldPasswordHash, OutConfig.WorldPasswordHash);
        OutConfig.WorldPasswordHash.TrimStartAndEndInline();
        Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldPassword, OutConfig.WorldPassword);
        Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldAuthServerUrl, OutConfig.WorldAuthServerUrl);
        OutConfig.WorldAuthServerUrl.TrimStartAndEndInline();
        Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldAuthKeyId, OutConfig.WorldAuthKeyId);
        OutConfig.WorldAuthKeyId.TrimStartAndEndInline();
        if (OutConfig.WorldPasswordHash.IsEmpty() && !OutConfig.WorldPassword.IsEmpty())
        {
            OutConfig.WorldPasswordHash = ComputePasswordHash(OutConfig.WorldPassword);
        }
    }
    return true;
}

FString V3DSimulatorProjectConfig::ComputePasswordHash(const FString& PlainPassword)
{
    const FTCHARToUTF8 Utf8(*PlainPassword);
    char OutHash[128] = {};
    if (!v3d_password_hash_compute(Utf8.Get(), static_cast<size_t>(Utf8.Length()), OutHash, sizeof(OutHash)))
    {
        return FString();
    }
    return UTF8_TO_TCHAR(OutHash);
}

bool V3DSimulatorProjectConfig::VerifyWorldPassword(const FV3DSimulatorProjectConfig& Config, const FString& CandidatePassword)
{
    if (Config.WorldPermissionMode == EV3DWorldPermissionMode::Open)
    {
        return true;
    }
    if (Config.WorldPasswordHash.IsEmpty() && Config.WorldPassword.IsEmpty())
    {
        return false;
    }
    if (!Config.WorldPasswordHash.IsEmpty())
    {
        const FTCHARToUTF8 HashUtf8(*Config.WorldPasswordHash);
        const FTCHARToUTF8 PassUtf8(*CandidatePassword);
        if (v3d_password_hash_verify(
                HashUtf8.Get(), static_cast<size_t>(HashUtf8.Length()),
                PassUtf8.Get(), static_cast<size_t>(PassUtf8.Length())))
        {
            return true;
        }
    }
    if (!Config.WorldPassword.IsEmpty() && CandidatePassword.Equals(Config.WorldPassword, ESearchCase::CaseSensitive))
    {
        return true;
    }
    return false;
}

bool V3DSimulatorProjectConfig::Load(
    const FString& ConfigPath,
    const FString& FolderFallback,
    FV3DSimulatorProjectConfig& OutConfig,
    TSharedPtr<FJsonObject>* OutJson,
    FString& OutError)
{
    FSafeJsonLimits Limits;
    Limits.MaxFileBytes = 64ll * 1024ll * 1024ll;
    Limits.MaxDepth = 32;
    Limits.MaxValues = 131072;
    Limits.MaxContainerEntries = 65536;
    Limits.MaxStringCharacters = 32768;
    Limits.bAllowBackupRecovery = false;

    const FSafeJsonLoadResult Loaded = FSafeFileIO::LoadJsonBlocking(ConfigPath, Limits);
    if (!Loaded.IsSuccess() || !Loaded.JsonObject.IsValid())
    {
        OutError = Loaded.Error.IsEmpty() ? TEXT("Project project.json could not be read.") : Loaded.Error;
        if (OutJson) OutJson->Reset();
        return false;
    }

    if (!Parse(Loaded.JsonObject, FolderFallback, OutConfig, OutError)) return false;
    if (OutJson) *OutJson = Loaded.JsonObject;
    return true;
}
