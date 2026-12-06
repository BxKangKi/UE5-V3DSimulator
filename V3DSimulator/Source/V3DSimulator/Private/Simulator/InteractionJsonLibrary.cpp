/**
 * @file InteractionJsonLibrary.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Simulator/InteractionJsonLibrary.h"
#include "System/JsonMetadata.h"

#include "JsonObjectConverter.h"
#include "System/SafeFileIO.h"

namespace
{
    template <typename StructType>
    bool ParseStructJson(const FString& Json, StructType& OutStruct, FString& OutError)
    {
        OutError.Reset();
        if (Json.TrimStartAndEnd().IsEmpty())
        {
            OutError = TEXT("JSON text is empty.");
            return false;
        }

        FSafeJsonLimits Limits;
        Limits.MaxFileBytes = 1024 * 1024;
        Limits.MaxDepth = 16;
        Limits.MaxValues = 8192;
        Limits.MaxContainerEntries = 1024;
        Limits.MaxStringCharacters = 32768;
        Limits.bAllowBackupRecovery = false;
        const FSafeJsonLoadResult Loaded = FSafeFileIO::ParseJsonText(Json, TEXT("Interaction"), Limits);
        if (!Loaded.IsSuccess()) { OutError = Loaded.Error; return false; }
        // JsonObjectConverter uses lower camel case for reflected property names.
        if (!V3DSimulatorJsonMetadata::IsSupportedVersion(Loaded.JsonObject, TEXT("schemaVersion"))
            || Loaded.JsonObject->HasField(TEXT("SchemaVersion")))
        {
            OutError = TEXT("Expected numeric schemaVersion 1.");
            return false;
        }
        StructType Parsed{};
        if (!FJsonObjectConverter::JsonObjectToUStruct(Loaded.JsonObject.ToSharedRef(), &Parsed, 0, 0))
        {
            OutError = TEXT("Failed to parse interaction JSON. Check property names, enum values, and value types.");
            return false;
        }

        OutStruct = MoveTemp(Parsed);
        return true;
    }

    template <typename StructType>
    bool StructToJson(const StructType& StructValue, FString& OutJson)
    {
        OutJson.Reset();
        return StructValue.SchemaVersion == V3DSimulatorJsonMetadata::SchemaVersion
            && FJsonObjectConverter::UStructToJsonObjectString(StructValue, OutJson, 0, 0);
    }
}

bool USimulatorInteractionJsonLibrary::ParseCharacterInteractionJson(
    const FString& Json,
    FSimulatorCharacterInteractionConfig& OutConfig,
    FString& OutError)
{
    FSimulatorCharacterInteractionConfig Parsed;
    if (!ParseStructJson(Json, Parsed, OutError))
    {
        return false;
    }

    OutConfig = MoveTemp(Parsed);
    return true;
}

bool USimulatorInteractionJsonLibrary::ParseEquipmentInteractionJson(
    const FString& Json,
    FSimulatorEquipmentInteractionConfig& OutConfig,
    FString& OutError)
{
    FSimulatorEquipmentInteractionConfig Parsed;
    if (!ParseStructJson(Json, Parsed, OutError))
    {
        return false;
    }

    Parsed.Sanitize();
    OutConfig = MoveTemp(Parsed);
    return true;
}

bool USimulatorInteractionJsonLibrary::CharacterInteractionToJson(
    const FSimulatorCharacterInteractionConfig& Config,
    FString& OutJson)
{
    return StructToJson(Config, OutJson);
}

bool USimulatorInteractionJsonLibrary::EquipmentInteractionToJson(
    const FSimulatorEquipmentInteractionConfig& Config,
    FString& OutJson)
{
    FSimulatorEquipmentInteractionConfig Sanitized = Config;
    Sanitized.Sanitize();
    return StructToJson(Sanitized, OutJson);
}
