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
}
} // namespace V3DProjectConfigPrivate

FString FV3DSimulatorProjectConfig::GetDisplayName(const FString& FolderFallback) const
{
    if (!Name.IsEmpty()) return Name;
    if (ProjectType == EV3DSimulatorProjectType::World && !WorldName.IsEmpty()) return WorldName;
    return FolderFallback;
}

bool V3DSimulatorProjectConfig::Normalize(
    const TSharedRef<FJsonObject>& Json,
    const FString& FolderFallback,
    bool& bOutChanged,
    FString& OutError)
{
    bOutChanged = false;
    OutError.Reset();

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

    bool bAllow = false;
    if (Type == EV3DSimulatorProjectType::World)
    {
        if (!Json->TryGetBoolField(V3DSimulatorJsonMetadata::AllowProjectAssets, bAllow))
        {
            bOutChanged |= V3DProjectConfigPrivate::SetBoolIfDifferent(Json, V3DSimulatorJsonMetadata::AllowProjectAssets, false);
        }
        FString WorldName;
        Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldName, WorldName);
        WorldName.TrimStartAndEndInline();
        if (WorldName.IsEmpty()) bOutChanged |= V3DProjectConfigPrivate::SetStringIfDifferent(Json, V3DSimulatorJsonMetadata::WorldName, Name);
        bool bLockEdit = false;
        if (!Json->TryGetBoolField(V3DSimulatorJsonMetadata::LockWorldEdit, bLockEdit))
        {
            bOutChanged |= V3DProjectConfigPrivate::SetBoolIfDifferent(Json, V3DSimulatorJsonMetadata::LockWorldEdit, false);
        }
        bool bEncrypt = false;
        if (!Json->TryGetBoolField(V3DSimulatorJsonMetadata::EncryptWorld, bEncrypt))
        {
            bOutChanged |= V3DProjectConfigPrivate::SetBoolIfDifferent(Json, V3DSimulatorJsonMetadata::EncryptWorld, false);
        }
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
    if (!V3DSimulatorJsonMetadata::TryReadVersion(Json, OutConfig.Version)
        || OutConfig.Version != V3DSimulatorJsonMetadata::SchemaVersion)
    {
        OutError = TEXT("Unsupported project Version; use integer Version 1.");
        return false;
    }

    Json->TryGetStringField(V3DSimulatorJsonMetadata::Notes, OutConfig.Notes);
    Json->TryGetBoolField(V3DSimulatorJsonMetadata::AutoDetectLinkedInstances, OutConfig.bAutoDetectLinkedInstances);

    if (OutConfig.ProjectType == EV3DSimulatorProjectType::World)
    {
        Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldName, OutConfig.WorldName);
        OutConfig.WorldName.TrimStartAndEndInline();
        if (OutConfig.WorldName.IsEmpty()) OutConfig.WorldName = OutConfig.Name.IsEmpty() ? FolderFallback : OutConfig.Name;
        Json->TryGetBoolField(V3DSimulatorJsonMetadata::AllowProjectAssets, OutConfig.bAllowProjectAssets);
        Json->TryGetBoolField(V3DSimulatorJsonMetadata::LockWorldEdit, OutConfig.bLockWorldEdit);
        Json->TryGetBoolField(V3DSimulatorJsonMetadata::EncryptWorld, OutConfig.bEncryptWorld);
        Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldPasswordHash, OutConfig.WorldPasswordHash);
        OutConfig.WorldPasswordHash.TrimStartAndEndInline();
        Json->TryGetStringField(V3DSimulatorJsonMetadata::WorldPassword, OutConfig.WorldPassword);
        if (OutConfig.WorldPasswordHash.IsEmpty() && !OutConfig.WorldPassword.IsEmpty())
        {
            OutConfig.WorldPasswordHash = ComputePasswordHash(OutConfig.WorldPassword);
        }
    }
    return true;
}

FString V3DSimulatorProjectConfig::ComputePasswordHash(const FString& PlainPassword)
{
    const FString Salted = FString(TEXT("V3DSimulator::WorldLock::v1:")) + PlainPassword;
    const FTCHARToUTF8 Utf8(*Salted);
    FSHAHash Hash;
    FSHA1::HashBuffer(Utf8.Get(), Utf8.Length(), Hash.Hash);
    return Hash.ToString();
}

bool V3DSimulatorProjectConfig::VerifyWorldPassword(const FV3DSimulatorProjectConfig& Config, const FString& CandidatePassword)
{
    if (!Config.bEncryptWorld)
    {
        return true;
    }
    if (Config.WorldPasswordHash.IsEmpty() && Config.WorldPassword.IsEmpty())
    {
        return false;
    }
    if (!Config.WorldPasswordHash.IsEmpty())
    {
        if (ComputePasswordHash(CandidatePassword).Equals(Config.WorldPasswordHash, ESearchCase::IgnoreCase))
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
