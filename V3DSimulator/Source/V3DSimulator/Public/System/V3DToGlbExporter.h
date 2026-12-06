// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#pragma once

#include "CoreMinimal.h"

struct V3DSIMULATOR_API FV3DGlbExportSummary
{
    int32 ExportedModels = 0;
    int32 ExportedMeshes = 0;
    int32 ExportedPrimitives = 0;
    int32 ExportedMaterials = 0;
    int32 ExportedTextures = 0;
    int64 OutputBytes = 0;
};

/**
 * Exports all glTF-compatible geometry, materials, textures, and node transforms from a
 * built .v3d world archive into a standard binary glTF 2.0 (.glb) file.
 */
class V3DSIMULATOR_API FV3DToGlbExporter
{
public:
    static bool ExportArchiveToGlb(
        const FString& ArchivePath,
        const FString& OutputGlbPath,
        FV3DGlbExportSummary& OutSummary,
        FString& OutError);
};
