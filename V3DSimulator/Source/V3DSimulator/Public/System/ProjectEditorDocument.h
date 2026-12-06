// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once
#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Format/v3d.h"

/** Authoring-only document (JSON metadata or V3S script). No transforms are applied to runtime actors. */
struct V3DSIMULATOR_API FV3DEditorDocument
{
    FString Path, SourcePath, Label, DiskText, TextContent;
    TSharedPtr<FJsonObject> Json;
    bool bIsV3SScript = false;
    bool bDirty = false;
    bool bNewFile = false;
    TArray<FString> Undo;
};
namespace V3DProjectEditor
{
    /** Deep copy for independently editable defaults and worker save snapshots. */
    V3DSIMULATOR_API TSharedPtr<FJsonObject> CloneObject(const TSharedPtr<FJsonObject>& Object);
    V3DSIMULATOR_API bool Discover(const FString& Project, TArray<TSharedPtr<FV3DEditorDocument>>& Documents, FString& Error);
    V3DSIMULATOR_API bool Validate(const FV3DEditorDocument& Document, const FString& Project, FString& Error, const TArray<FV3DEditorDocument>* Batch = nullptr);
    V3DSIMULATOR_API TSharedPtr<FJsonObject> Suggestions(const FV3DEditorDocument& Document);
    V3DSIMULATOR_API TSharedPtr<FJsonObject> EntryTemplate(const FString& Container);
    V3DSIMULATOR_API FString Serialize(const TSharedPtr<FJsonObject>& Json);
    V3DSIMULATOR_API FString DefaultV3STemplate(const FString& ScriptName = TEXT("main"));
    V3DSIMULATOR_API v3d::v3s::import_resolver_fn MakeV3SImportResolver(
        const FString& Project, const FString& CurrentScriptPath = FString(),
        const TArray<FV3DEditorDocument>* Batch = nullptr);
    V3DSIMULATOR_API bool Save(FV3DEditorDocument& Document, const FString& Project, FString& Error, const TArray<FV3DEditorDocument>* Batch = nullptr);
    V3DSIMULATOR_API bool DeleteV3S(const FV3DEditorDocument& Document, const FString& Project, FString& Error);
}
