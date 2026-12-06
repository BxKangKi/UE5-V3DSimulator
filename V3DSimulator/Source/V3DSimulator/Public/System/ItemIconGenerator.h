// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file ItemIconGenerator.h
 * Role: Fast, worker-thread-safe parallel build-time item icon renderer and PNG/Texture2D codec.
 * Key responsibilities:
 *   - Identifies itemizable models (Vehicle, Weapon/Item, Prop) that require an icon.
 *   - Captures a crisp 3/4 studio-lit, Z-buffered, textured software-rendered thumbnail directly from
 *     each model's decoded FGWorldBuildModel meshes (or loads an explicit IconPath override if authored).
 *   - Stores the resulting PNG bytes in the model's V3D custom node ("item_icon_png") in parallel
 *     during archive builds without touching the GameThread or RenderThread.
 *   - Decodes V3D custom node PNG bytes asynchronously into BGRA8 and materializes UTexture2D on GT.
 */

#pragma once

#include "CoreMinimal.h"
#include "System/WorldArchive.h"

class UTexture2D;

class V3DSIMULATOR_API FV3DItemIconGenerator
{
public:
    static constexpr int32 DefaultIconSize = 128;

    /** Returns true for every asset kind that can appear as an inventory/hotbar item. */
    static bool IsItemizableModel(const FModelDefinition& Definition);

    /**
     * Generates icons for all itemizable models in parallel using ParallelFor, storing each PNG
     * payload in Model.Metadata.CustomNodes["item_icon_png"]. Worker-thread safe.
     */
    static void GenerateIconsParallel(
        TArray<FGWorldBuildModel>& Models,
        const FString& ProjectRoot,
        const TFunction<bool()>& ShouldCancel = nullptr,
        int32 IconSize = DefaultIconSize);

    /**
     * Generates a single icon PNG for one model. Uses Definition.IconPath if present and valid on disk;
     * otherwise renders the model's 3D meshes from a 3/4 studio angle with lighting and diffuse textures.
     */
    static bool GenerateIconPngForModel(
        const FGWorldBuildModel& Model,
        const FString& ProjectRoot,
        TArray<uint8>& OutPngBytes,
        int32 IconSize = DefaultIconSize);

    /** Worker-thread-safe PNG decode to tightly packed BGRA8 pixels. */
    static bool DecodePngToBGRA(
        const TArray<uint8>& PngBytes,
        TArray<uint8>& OutBGRA,
        int32& OutWidth,
        int32& OutHeight);

    /** Game-thread helper: creates a UI UTexture2D from already-decoded BGRA8 pixels. */
    static UTexture2D* CreateTextureFromBGRA(
        const TArray<uint8>& BGRA,
        int32 Width,
        int32 Height,
        UObject* Outer = nullptr);

    /** Convenience game-thread helper: decodes PNG bytes and returns a UI UTexture2D. */
    static UTexture2D* CreateTextureFromPng(
        const TArray<uint8>& PngBytes,
        UObject* Outer = nullptr);
};
