// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#include "System/ItemIconGenerator.h"

#include "Async/ParallelFor.h"
#include "Engine/Texture2D.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "PixelFormat.h"
#include "TextureResource.h"

namespace V3DItemIconPrivate
{
    inline float SRGBToLinear(const uint8 Value)
    {
        const float S = static_cast<float>(Value) / 255.0f;
        return S <= 0.04045f ? (S / 12.92f) : FMath::Pow((S + 0.055f) / 1.055f, 2.4f);
    }

    inline uint8 LinearToSRGBByte(const float Linear)
    {
        const float C = FMath::Clamp(Linear, 0.0f, 1.0f);
        const float S = C <= 0.0031308f ? (C * 12.92f) : (1.055f * FMath::Pow(C, 1.0f / 2.4f) - 0.055f);
        return static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(S * 255.0f), 0, 255));
    }

    inline void DecodeRGB565(const uint16 Color565, float& OutR, float& OutG, float& OutB)
    {
        OutR = static_cast<float>((Color565 >> 11) & 0x1F) / 31.0f;
        OutG = static_cast<float>((Color565 >> 5) & 0x3F) / 63.0f;
        OutB = static_cast<float>(Color565 & 0x1F) / 31.0f;
    }

    /** Samples a single texel from mip 0 of a baked texture (BGRA8, RGBA8, DXT1/BC1, DXT5/BC3). */
    FLinearColor SampleBakedTexture(const FGWorldBakedTexture& Tex, float U, float V)
    {
        if (Tex.Mips.IsEmpty())
        {
            return FLinearColor::White;
        }
        const FGWorldBakedTextureMip& Mip = Tex.Mips[0];
        if (Mip.SizeX <= 0 || Mip.SizeY <= 0 || Mip.Bytes.IsEmpty())
        {
            return FLinearColor::White;
        }

        const float WrappedU = U - FMath::FloorToFloat(U);
        const float WrappedV = V - FMath::FloorToFloat(V);
        const int32 X = FMath::Clamp(FMath::FloorToInt(WrappedU * static_cast<float>(Mip.SizeX)), 0, Mip.SizeX - 1);
        const int32 Y = FMath::Clamp(FMath::FloorToInt(WrappedV * static_cast<float>(Mip.SizeY)), 0, Mip.SizeY - 1);

        const EPixelFormat Fmt = static_cast<EPixelFormat>(Tex.PixelFormat);
        const auto ToLinearChannel = [bSRGB = Tex.bSRGB](const float C) -> float
        {
            return bSRGB ? FMath::Pow(FMath::Clamp(C, 0.0f, 1.0f), 2.2f) : FMath::Clamp(C, 0.0f, 1.0f);
        };

        if (Fmt == PF_B8G8R8A8 || Fmt == PF_R8G8B8A8)
        {
            const int64 Offset = (static_cast<int64>(Y) * Mip.SizeX + X) * 4;
            if (Offset + 3 >= Mip.Bytes.Num())
            {
                return FLinearColor::White;
            }
            const uint8 C0 = Mip.Bytes[Offset + 0];
            const uint8 C1 = Mip.Bytes[Offset + 1];
            const uint8 C2 = Mip.Bytes[Offset + 2];
            const uint8 A = Mip.Bytes[Offset + 3];
            const float R = (Fmt == PF_B8G8R8A8 ? C2 : C0) / 255.0f;
            const float G = C1 / 255.0f;
            const float B = (Fmt == PF_B8G8R8A8 ? C0 : C2) / 255.0f;
            return FLinearColor(ToLinearChannel(R), ToLinearChannel(G), ToLinearChannel(B), A / 255.0f);
        }

        if (Fmt == PF_DXT1 || Fmt == PF_DXT5)
        {
            const int32 BlocksX = FMath::Max(1, (Mip.SizeX + 3) / 4);
            const int32 BX = X / 4;
            const int32 BY = Y / 4;
            const int32 LocalX = X % 4;
            const int32 LocalY = Y % 4;
            const int32 BlockStride = (Fmt == PF_DXT5) ? 16 : 8;
            const int64 BlockOffset = (static_cast<int64>(BY) * BlocksX + BX) * BlockStride;
            if (BlockOffset + BlockStride > Mip.Bytes.Num())
            {
                return FLinearColor::White;
            }

            const uint8* ColorBlock = Mip.Bytes.GetData() + BlockOffset + (Fmt == PF_DXT5 ? 8 : 0);
            const uint16 C0 = static_cast<uint16>(ColorBlock[0]) | (static_cast<uint16>(ColorBlock[1]) << 8);
            const uint16 C1 = static_cast<uint16>(ColorBlock[2]) | (static_cast<uint16>(ColorBlock[3]) << 8);
            const uint32 Bits = static_cast<uint32>(ColorBlock[4])
                | (static_cast<uint32>(ColorBlock[5]) << 8)
                | (static_cast<uint32>(ColorBlock[6]) << 16)
                | (static_cast<uint32>(ColorBlock[7]) << 24);
            const uint32 Code = (Bits >> (2 * (LocalY * 4 + LocalX))) & 0x3u;

            float R0, G0, B0, R1, G1, B1;
            DecodeRGB565(C0, R0, G0, B0);
            DecodeRGB565(C1, R1, G1, B1);

            float R = R0, G = G0, B = B0;
            if (Code == 1) { R = R1; G = G1; B = B1; }
            else if (Code == 2)
            {
                if (C0 > C1 || Fmt == PF_DXT5)
                {
                    R = (2.0f * R0 + R1) / 3.0f; G = (2.0f * G0 + G1) / 3.0f; B = (2.0f * B0 + B1) / 3.0f;
                }
                else
                {
                    R = 0.5f * (R0 + R1); G = 0.5f * (G0 + G1); B = 0.5f * (B0 + B1);
                }
            }
            else if (Code == 3)
            {
                if (C0 > C1 || Fmt == PF_DXT5)
                {
                    R = (R0 + 2.0f * R1) / 3.0f; G = (G0 + 2.0f * G1) / 3.0f; B = (B0 + 2.0f * B1) / 3.0f;
                }
                else
                {
                    return FLinearColor(0.0f, 0.0f, 0.0f, 0.0f);
                }
            }
            return FLinearColor(ToLinearChannel(R), ToLinearChannel(G), ToLinearChannel(B), 1.0f);
        }

        return FLinearColor::White;
    }

    /** Encodes RGBA8 raw pixels into PNG bytes using IImageWrapper (thread-safe per wrapper instance). */
    bool EncodeRGBAToPng(const TArray<uint8>& RGBA, int32 Width, int32 Height, TArray<uint8>& OutPngBytes)
    {
        if (Width <= 0 || Height <= 0 || RGBA.Num() != Width * Height * 4)
        {
            return false;
        }
        IImageWrapperModule* ImageWrapperModule = FModuleManager::GetModulePtr<IImageWrapperModule>(TEXT("ImageWrapper"));
        if (!ImageWrapperModule)
        {
            return false;
        }
        const TSharedPtr<IImageWrapper> Wrapper = ImageWrapperModule->CreateImageWrapper(EImageFormat::PNG);
        if (!Wrapper.IsValid())
        {
            return false;
        }
        if (!Wrapper->SetRaw(RGBA.GetData(), RGBA.Num(), Width, Height, ERGBFormat::RGBA, 8))
        {
            return false;
        }
        const TArray64<uint8>& Compressed = Wrapper->GetCompressed(5);
        if (Compressed.IsEmpty() || Compressed.Num() > MAX_int32)
        {
            return false;
        }
        OutPngBytes.Reset(static_cast<int32>(Compressed.Num()));
        OutPngBytes.Append(Compressed.GetData(), static_cast<int32>(Compressed.Num()));
        return true;
    }

    /** Loads and resizes an authored icon image file to IconSize x IconSize PNG if IconPath exists. */
    bool TryLoadAuthoredIconPng(const FModelDefinition& Definition, const FString& ProjectRoot, int32 IconSize, TArray<uint8>& OutPngBytes)
    {
        const FString Trimmed = Definition.IconPath.TrimStartAndEnd();
        if (Trimmed.IsEmpty())
        {
            return false;
        }

        TArray<FString> Candidates;
        if (!FPaths::IsRelative(Trimmed))
        {
            Candidates.Add(Trimmed);
        }
        else
        {
            if (!ProjectRoot.IsEmpty())
            {
                Candidates.Add(FPaths::Combine(ProjectRoot, Trimmed));
                Candidates.Add(FPaths::Combine(ProjectRoot, TEXT("resources"), Trimmed));
            }
            if (!Definition.JsonPath.IsEmpty())
            {
                Candidates.Add(FPaths::Combine(FPaths::GetPath(Definition.JsonPath), Trimmed));
            }
        }

        FString FoundPath;
        for (const FString& Candidate : Candidates)
        {
            const FString Normalized = FPaths::ConvertRelativePathToFull(Candidate);
            if (FPaths::FileExists(Normalized))
            {
                FoundPath = Normalized;
                break;
            }
        }
        if (FoundPath.IsEmpty())
        {
            return false;
        }

        TArray<uint8> FileBytes;
        if (!FFileHelper::LoadFileToArray(FileBytes, *FoundPath) || FileBytes.IsEmpty())
        {
            return false;
        }

        IImageWrapperModule* ImageWrapperModule = FModuleManager::GetModulePtr<IImageWrapperModule>(TEXT("ImageWrapper"));
        if (!ImageWrapperModule)
        {
            return false;
        }
        const EImageFormat Format = ImageWrapperModule->DetectImageFormat(FileBytes.GetData(), FileBytes.Num());
        if (Format == EImageFormat::Invalid)
        {
            return false;
        }
        const TSharedPtr<IImageWrapper> Wrapper = ImageWrapperModule->CreateImageWrapper(Format);
        if (!Wrapper.IsValid() || !Wrapper->SetCompressed(FileBytes.GetData(), FileBytes.Num()))
        {
            return false;
        }
        TArray<uint8> SrcRGBA;
        if (!Wrapper->GetRaw(ERGBFormat::RGBA, 8, SrcRGBA))
        {
            return false;
        }
        const int32 SrcW = Wrapper->GetWidth();
        const int32 SrcH = Wrapper->GetHeight();
        if (SrcW <= 0 || SrcH <= 0 || SrcRGBA.Num() < SrcW * SrcH * 4)
        {
            return false;
        }

        // Bilinear resample to square IconSize x IconSize preserving aspect ratio with transparent padding.
        TArray<uint8> DstRGBA;
        DstRGBA.SetNumZeroed(IconSize * IconSize * 4);
        const float Scale = FMath::Min(static_cast<float>(IconSize) / static_cast<float>(SrcW),
            static_cast<float>(IconSize) / static_cast<float>(SrcH));
        const float ScaledW = SrcW * Scale;
        const float ScaledH = SrcH * Scale;
        const float OffsetX = (IconSize - ScaledW) * 0.5f;
        const float OffsetY = (IconSize - ScaledH) * 0.5f;

        for (int32 Y = 0; Y < IconSize; ++Y)
        {
            for (int32 X = 0; X < IconSize; ++X)
            {
                const float U = (static_cast<float>(X) + 0.5f - OffsetX) / Scale - 0.5f;
                const float V = (static_cast<float>(Y) + 0.5f - OffsetY) / Scale - 0.5f;
                if (U < -0.5f || V < -0.5f || U > SrcW - 0.5f || V > SrcH - 0.5f)
                {
                    continue;
                }
                const int32 X0 = FMath::Clamp(FMath::FloorToInt(U), 0, SrcW - 1);
                const int32 Y0 = FMath::Clamp(FMath::FloorToInt(V), 0, SrcH - 1);
                const int32 X1 = FMath::Clamp(X0 + 1, 0, SrcW - 1);
                const int32 Y1 = FMath::Clamp(Y0 + 1, 0, SrcH - 1);
                const float FX = FMath::Clamp(U - X0, 0.0f, 1.0f);
                const float FY = FMath::Clamp(V - Y0, 0.0f, 1.0f);

                const int32 DstIdx = (Y * IconSize + X) * 4;
                for (int32 C = 0; C < 4; ++C)
                {
                    const float P00 = SrcRGBA[(Y0 * SrcW + X0) * 4 + C];
                    const float P10 = SrcRGBA[(Y0 * SrcW + X1) * 4 + C];
                    const float P01 = SrcRGBA[(Y1 * SrcW + X0) * 4 + C];
                    const float P11 = SrcRGBA[(Y1 * SrcW + X1) * 4 + C];
                    const float Top = FMath::Lerp(P00, P10, FX);
                    const float Bot = FMath::Lerp(P01, P11, FX);
                    DstRGBA[DstIdx + C] = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(FMath::Lerp(Top, Bot, FY)), 0, 255));
                }
            }
        }
        return EncodeRGBAToPng(DstRGBA, IconSize, IconSize, OutPngBytes);
    }

    struct FResolvedMaterialLook
    {
        FLinearColor BaseColor = FLinearColor(0.76f, 0.80f, 0.86f, 1.0f);
        const FGWorldBakedTexture* BaseColorTex = nullptr;
        bool bUnlit = false;
    };

    FResolvedMaterialLook ResolveMaterialLook(
        int32 MaterialId,
        const TMap<int32, const FGWorldBakedMaterial*>& MaterialMap,
        const TMap<int32, const FGWorldBakedTexture*>& TextureMap)
    {
        FResolvedMaterialLook Look;
        const FGWorldBakedMaterial* const* FoundMat = MaterialMap.Find(MaterialId);
        if (!FoundMat || !(*FoundMat))
        {
            return Look;
        }
        const FGWorldBakedMaterial& Mat = **FoundMat;
        Look.bUnlit = Mat.bUnlit;

        for (const FGWorldBakedVectorParameter& Vec : Mat.Vectors)
        {
            if (Vec.Name.Contains(TEXT("BaseColor"), ESearchCase::IgnoreCase)
                || Vec.Name.Equals(TEXT("Color"), ESearchCase::IgnoreCase))
            {
                Look.BaseColor = Vec.Value;
                break;
            }
        }
        for (const FGWorldBakedTextureParameter& TexParam : Mat.Textures)
        {
            if (TexParam.Name.Contains(TEXT("BaseColor"), ESearchCase::IgnoreCase)
                || TexParam.Name.Contains(TEXT("Albedo"), ESearchCase::IgnoreCase)
                || TexParam.Name.Contains(TEXT("Diffuse"), ESearchCase::IgnoreCase))
            {
                if (const FGWorldBakedTexture* const* FoundTex = TextureMap.Find(TexParam.TextureId))
                {
                    Look.BaseColorTex = *FoundTex;
                    break;
                }
            }
        }
        return Look;
    }

    struct FMeshInstanceRef
    {
        const FGWorldBakedMesh* Mesh = nullptr;
        FTransform WorldTransform = FTransform::Identity;
    };

    /** Collects all mesh instances with their resolved world transforms from FGWorldBuildModel. */
    void CollectMeshInstances(const FGWorldBuildModel& Model, TArray<FMeshInstanceRef>& OutInstances)
    {
        TMap<int32, const FGWorldBakedMesh*> MeshByIndex;
        for (const FGWorldBakedMesh& Mesh : Model.BakedData.Meshes)
        {
            MeshByIndex.Add(Mesh.MeshIndex, &Mesh);
        }

        if (!Model.Metadata.NodeTransforms.IsEmpty())
        {
            TMap<int32, const FGWorldNodeTransform*> NodeById;
            for (const FGWorldNodeTransform& Node : Model.Metadata.NodeTransforms)
            {
                NodeById.Add(Node.NodeIndex, &Node);
            }

            TMap<int32, FTransform> WorldTransformCache;
            TFunction<FTransform(int32, int32)> ComputeWorldTransform =
                [&](int32 NodeIdx, int32 Depth) -> FTransform
            {
                if (Depth > 64) return FTransform::Identity;
                if (const FTransform* Cached = WorldTransformCache.Find(NodeIdx))
                {
                    return *Cached;
                }
                const FGWorldNodeTransform* const* Found = NodeById.Find(NodeIdx);
                if (!Found || !(*Found))
                {
                    return FTransform::Identity;
                }
                const FGWorldNodeTransform& Node = **Found;
                FTransform WorldXform = Node.LocalTransform;
                if (Node.ParentIndex != INDEX_NONE && Node.ParentIndex != Node.NodeIndex)
                {
                    WorldXform = WorldXform * ComputeWorldTransform(Node.ParentIndex, Depth + 1);
                }
                WorldTransformCache.Add(NodeIdx, WorldXform);
                return WorldXform;
            };

            for (const FGWorldNodeTransform& Node : Model.Metadata.NodeTransforms)
            {
                if (Node.MeshIndex == INDEX_NONE) continue;
                if (const FGWorldBakedMesh* const* FoundMesh = MeshByIndex.Find(Node.MeshIndex))
                {
                    const FTransform WorldXform = ComputeWorldTransform(Node.NodeIndex, 0);
                    OutInstances.Add({*FoundMesh, WorldXform});
                }
            }
        }

        // Fallback: if no node explicitly referenced a mesh, render all baked meshes at identity.
        if (OutInstances.IsEmpty())
        {
            for (const FGWorldBakedMesh& Mesh : Model.BakedData.Meshes)
            {
                OutInstances.Add({&Mesh, FTransform::Identity});
            }
        }
    }

    /** Software-renders the model's meshes into an IconSize x IconSize RGBA PNG with 2x SSAA. */
    bool RenderModelMeshToPng(const FGWorldBuildModel& Model, int32 IconSize, TArray<uint8>& OutPngBytes)
    {
        TArray<FMeshInstanceRef> Instances;
        CollectMeshInstances(Model, Instances);
        if (Instances.IsEmpty())
        {
            return false;
        }

        // 1. Compute world-space bounding box of all renderable vertices.
        FBox Bounds(ForceInit);
        int64 TotalTriangles = 0;
        for (const FMeshInstanceRef& Inst : Instances)
        {
            if (!Inst.Mesh) continue;
            for (const FGWorldBakedPrimitive& Prim : Inst.Mesh->Primitives)
            {
                const int32 NumVerts = Prim.Positions.Num();
                if (NumVerts < 3) continue;
                const int32 Step = FMath::Max(1, NumVerts / 4096);
                for (int32 V = 0; V < NumVerts; V += Step)
                {
                    const FVector P = Inst.WorldTransform.TransformPosition(FVector(Prim.Positions[V]));
                    if (!P.ContainsNaN())
                    {
                        Bounds += P;
                    }
                }
                TotalTriangles += Prim.bHasIndices ? (Prim.Indices.Num() / 3) : (NumVerts / 3);
            }
        }
        if (!Bounds.IsValid || TotalTriangles <= 0)
        {
            return false;
        }

        const FVector Center = Bounds.GetCenter();
        const FVector Extent = Bounds.GetExtent();
        const float Radius = FMath::Max(static_cast<float>(Extent.Size()), 1.0f);

        // 2. Build 3/4 isometric studio camera basis.
        const FVector CamDir = FVector(0.76f, -0.52f, 0.39f).GetSafeNormal();
        const FVector WorldUp = FVector::UpVector;
        const FVector CamRight = FVector::CrossProduct(WorldUp, CamDir).GetSafeNormal();
        const FVector CamUp = FVector::CrossProduct(CamDir, CamRight).GetSafeNormal();

        // Compute tight projected orthographic half-extent so the item fills ~80% of the icon.
        float MaxProj = 0.0f;
        for (int32 Corner = 0; Corner < 8; ++Corner)
        {
            const FVector CornerPt(
                (Corner & 1) ? Bounds.Max.X : Bounds.Min.X,
                (Corner & 2) ? Bounds.Max.Y : Bounds.Min.Y,
                (Corner & 4) ? Bounds.Max.Z : Bounds.Min.Z);
            const FVector Rel = CornerPt - Center;
            MaxProj = FMath::Max(MaxProj, FMath::Abs(static_cast<float>(FVector::DotProduct(Rel, CamRight))));
            MaxProj = FMath::Max(MaxProj, FMath::Abs(static_cast<float>(FVector::DotProduct(Rel, CamUp))));
        }
        const float OrthoHalfExtent = FMath::Max(MaxProj * 1.14f, Radius * 0.5f);
        const float InvOrthoHalf = 1.0f / FMath::Max(OrthoHalfExtent, 1.0e-4f);

        // 3. Allocate 2x supersampled framebuffer (e.g. 256x256 -> downsampled to 128x128).
        const int32 SS = 2;
        const int32 W = IconSize * SS;
        const int32 H = IconSize * SS;
        TArray<FLinearColor> ColorBuf;
        ColorBuf.SetNumZeroed(W * H);
        TArray<float> DepthBuf;
        DepthBuf.Init(-FLT_MAX, W * H);

        // Lookup maps for materials and textures.
        TMap<int32, const FGWorldBakedMaterial*> MaterialMap;
        for (const FGWorldBakedMaterial& Mat : Model.BakedData.Materials)
        {
            MaterialMap.Add(Mat.MaterialId, &Mat);
        }
        TMap<int32, const FGWorldBakedTexture*> TextureMap;
        for (const FGWorldBakedTexture& Tex : Model.BakedData.Textures)
        {
            TextureMap.Add(Tex.TextureId, &Tex);
        }

        // Studio 3-point lighting vectors (world space).
        const FVector KeyLightDir = FVector(0.55f, -0.35f, 0.76f).GetSafeNormal();
        const FVector FillLightDir = FVector(-0.70f, 0.55f, 0.45f).GetSafeNormal();
        const FVector RimLightDir = (-CamDir + FVector(0.0f, 0.0f, 0.55f)).GetSafeNormal();
        const FLinearColor KeyColor(1.05f, 1.00f, 0.94f, 1.0f);
        const FLinearColor FillColor(0.36f, 0.44f, 0.56f, 1.0f);
        const FLinearColor RimColor(0.30f, 0.36f, 0.44f, 1.0f);

        // Stride for ultra-high-poly meshes (> 80k tris) so icon capture always stays < 10 ms.
        const int32 TriStep = TotalTriangles > 80000 ? static_cast<int32>(FMath::Max<int64>(1, TotalTriangles / 60000)) : 1;

        auto ProjectPoint = [&](const FVector& WorldPos) -> FVector
        {
            const FVector Rel = WorldPos - Center;
            const float SX = (static_cast<float>(FVector::DotProduct(Rel, CamRight)) * InvOrthoHalf * 0.5f + 0.5f) * W;
            const float SY = (0.5f - static_cast<float>(FVector::DotProduct(Rel, CamUp)) * InvOrthoHalf * 0.5f) * H;
            const float SZ = static_cast<float>(FVector::DotProduct(Rel, CamDir)); // larger = closer to camera
            return FVector(SX, SY, SZ);
        };

        auto EdgeFunc = [](const float AX, const float AY, const float BX, const float BY, const float CX, const float CY) -> float
        {
            return (CX - AX) * (BY - AY) - (CY - AY) * (BX - AX);
        };

        // 4. Rasterize triangles.
        for (const FMeshInstanceRef& Inst : Instances)
        {
            if (!Inst.Mesh) continue;
            for (const FGWorldBakedPrimitive& Prim : Inst.Mesh->Primitives)
            {
                const int32 NumVerts = Prim.Positions.Num();
                if (NumVerts < 3) continue;

                const FResolvedMaterialLook MatLook = ResolveMaterialLook(Prim.MaterialId, MaterialMap, TextureMap);
                const bool bHasNormals = Prim.Normals.Num() == NumVerts;
                const bool bHasUV0 = !Prim.UVs.IsEmpty() && Prim.UVs[0].Num() == NumVerts;
                const bool bHasColors = Prim.Colors.Num() == NumVerts;

                const int32 NumTris = Prim.bHasIndices ? (Prim.Indices.Num() / 3) : (NumVerts / 3);
                for (int32 Tri = 0; Tri < NumTris; Tri += TriStep)
                {
                    const uint32 I0 = Prim.bHasIndices ? Prim.Indices[Tri * 3 + 0] : static_cast<uint32>(Tri * 3 + 0);
                    const uint32 I1 = Prim.bHasIndices ? Prim.Indices[Tri * 3 + 1] : static_cast<uint32>(Tri * 3 + 1);
                    const uint32 I2 = Prim.bHasIndices ? Prim.Indices[Tri * 3 + 2] : static_cast<uint32>(Tri * 3 + 2);
                    if (I0 >= static_cast<uint32>(NumVerts) || I1 >= static_cast<uint32>(NumVerts) || I2 >= static_cast<uint32>(NumVerts))
                    {
                        continue;
                    }

                    const FVector W0 = Inst.WorldTransform.TransformPosition(FVector(Prim.Positions[I0]));
                    const FVector W1 = Inst.WorldTransform.TransformPosition(FVector(Prim.Positions[I1]));
                    const FVector W2 = Inst.WorldTransform.TransformPosition(FVector(Prim.Positions[I2]));

                    const FVector S0 = ProjectPoint(W0);
                    const FVector S1 = ProjectPoint(W1);
                    const FVector S2 = ProjectPoint(W2);

                    const float Area = EdgeFunc(S0.X, S0.Y, S1.X, S1.Y, S2.X, S2.Y);
                    if (FMath::Abs(Area) < 1.0e-4f)
                    {
                        continue;
                    }
                    const float InvArea = 1.0f / Area;

                    const int32 MinX = FMath::Clamp(FMath::FloorToInt(FMath::Min3(S0.X, S1.X, S2.X)), 0, W - 1);
                    const int32 MaxX = FMath::Clamp(FMath::CeilToInt(FMath::Max3(S0.X, S1.X, S2.X)), 0, W - 1);
                    const int32 MinY = FMath::Clamp(FMath::FloorToInt(FMath::Min3(S0.Y, S1.Y, S2.Y)), 0, H - 1);
                    const int32 MaxY = FMath::Clamp(FMath::CeilToInt(FMath::Max3(S0.Y, S1.Y, S2.Y)), 0, H - 1);

                    FVector FaceNormal = FVector::CrossProduct(W1 - W0, W2 - W0).GetSafeNormal();
                    if (FaceNormal.IsNearlyZero())
                    {
                        FaceNormal = CamDir;
                    }
                    const FVector N0 = bHasNormals ? Inst.WorldTransform.TransformVectorNoScale(FVector(Prim.Normals[I0])).GetSafeNormal() : FaceNormal;
                    const FVector N1 = bHasNormals ? Inst.WorldTransform.TransformVectorNoScale(FVector(Prim.Normals[I1])).GetSafeNormal() : FaceNormal;
                    const FVector N2 = bHasNormals ? Inst.WorldTransform.TransformVectorNoScale(FVector(Prim.Normals[I2])).GetSafeNormal() : FaceNormal;

                    const FVector2f UV0 = bHasUV0 ? Prim.UVs[0][I0] : FVector2f::ZeroVector;
                    const FVector2f UV1 = bHasUV0 ? Prim.UVs[0][I1] : FVector2f::ZeroVector;
                    const FVector2f UV2 = bHasUV0 ? Prim.UVs[0][I2] : FVector2f::ZeroVector;

                    const FVector4f VC0 = bHasColors ? Prim.Colors[I0] : FVector4f(1, 1, 1, 1);
                    const FVector4f VC1 = bHasColors ? Prim.Colors[I1] : FVector4f(1, 1, 1, 1);
                    const FVector4f VC2 = bHasColors ? Prim.Colors[I2] : FVector4f(1, 1, 1, 1);

                    for (int32 PY = MinY; PY <= MaxY; ++PY)
                    {
                        const float CY = static_cast<float>(PY) + 0.5f;
                        for (int32 PX = MinX; PX <= MaxX; ++PX)
                        {
                            const float CX = static_cast<float>(PX) + 0.5f;
                            const float E0 = EdgeFunc(S1.X, S1.Y, S2.X, S2.Y, CX, CY) * InvArea;
                            const float E1 = EdgeFunc(S2.X, S2.Y, S0.X, S0.Y, CX, CY) * InvArea;
                            const float E2 = EdgeFunc(S0.X, S0.Y, S1.X, S1.Y, CX, CY) * InvArea;
                            if (E0 < -1.0e-4f || E1 < -1.0e-4f || E2 < -1.0e-4f)
                            {
                                continue;
                            }

                            const float Z = E0 * S0.Z + E1 * S1.Z + E2 * S2.Z;
                            const int32 Idx = PY * W + PX;
                            if (Z <= DepthBuf[Idx])
                            {
                                continue;
                            }
                            DepthBuf[Idx] = Z;

                            FLinearColor Albedo = MatLook.BaseColor;
                            if (bHasColors)
                            {
                                Albedo.R *= E0 * VC0.X + E1 * VC1.X + E2 * VC2.X;
                                Albedo.G *= E0 * VC0.Y + E1 * VC1.Y + E2 * VC2.Y;
                                Albedo.B *= E0 * VC0.Z + E1 * VC1.Z + E2 * VC2.Z;
                            }
                            if (MatLook.BaseColorTex && bHasUV0)
                            {
                                const float U = E0 * UV0.X + E1 * UV1.X + E2 * UV2.X;
                                const float V = E0 * UV0.Y + E1 * UV1.Y + E2 * UV2.Y;
                                const FLinearColor TexSample = SampleBakedTexture(*MatLook.BaseColorTex, U, V);
                                Albedo.R *= TexSample.R;
                                Albedo.G *= TexSample.G;
                                Albedo.B *= TexSample.B;
                            }

                            FLinearColor Lit = Albedo;
                            if (!MatLook.bUnlit)
                            {
                                FVector N = (N0 * E0 + N1 * E1 + N2 * E2).GetSafeNormal();
                                if (N.IsNearlyZero()) N = CamDir;
                                if (FVector::DotProduct(N, CamDir) < 0.0f) N = -N; // Double-sided shading safety

                                const float NdotK = FMath::Max(0.0f, static_cast<float>(FVector::DotProduct(N, KeyLightDir)));
                                const float NdotF = FMath::Max(0.0f, static_cast<float>(FVector::DotProduct(N, FillLightDir)));
                                const float NdotR = FMath::Max(0.0f, static_cast<float>(FVector::DotProduct(N, RimLightDir)));
                                const float Hemi = 0.24f + 0.14f * (static_cast<float>(N.Z) * 0.5f + 0.5f);

                                const FVector HalfVec = (KeyLightDir + CamDir).GetSafeNormal();
                                const float Spec = FMath::Pow(FMath::Max(0.0f, static_cast<float>(FVector::DotProduct(N, HalfVec))), 24.0f) * 0.18f;

                                Lit.R = Albedo.R * (Hemi + NdotK * KeyColor.R + NdotF * FillColor.R + NdotR * RimColor.R) + Spec;
                                Lit.G = Albedo.G * (Hemi + NdotK * KeyColor.G + NdotF * FillColor.G + NdotR * RimColor.G) + Spec;
                                Lit.B = Albedo.B * (Hemi + NdotK * KeyColor.B + NdotF * FillColor.B + NdotR * RimColor.B) + Spec;
                            }
                            // Gentle Filmic-like highlight roll-off
                            Lit.R = Lit.R / (1.0f + Lit.R * 0.22f);
                            Lit.G = Lit.G / (1.0f + Lit.G * 0.22f);
                            Lit.B = Lit.B / (1.0f + Lit.B * 0.22f);
                            Lit.A = 1.0f;
                            ColorBuf[Idx] = Lit;
                        }
                    }
                }
            }
        }

        // 5. 2x2 SSAA downsample to IconSize x IconSize RGBA8.
        TArray<uint8> OutRGBA;
        OutRGBA.SetNumZeroed(IconSize * IconSize * 4);
        bool bHasAnyPixel = false;
        for (int32 Y = 0; Y < IconSize; ++Y)
        {
            for (int32 X = 0; X < IconSize; ++X)
            {
                float SumR = 0.0f, SumG = 0.0f, SumB = 0.0f, SumA = 0.0f;
                for (int32 DY = 0; DY < SS; ++DY)
                {
                    for (int32 DX = 0; DX < SS; ++DX)
                    {
                        const FLinearColor& Sample = ColorBuf[(Y * SS + DY) * W + (X * SS + DX)];
                        if (Sample.A > 0.0f)
                        {
                            SumR += Sample.R * Sample.A;
                            SumG += Sample.G * Sample.A;
                            SumB += Sample.B * Sample.A;
                            SumA += Sample.A;
                        }
                    }
                }
                if (SumA > 0.001f)
                {
                    bHasAnyPixel = true;
                    const float InvA = 1.0f / SumA;
                    const int32 DstIdx = (Y * IconSize + X) * 4;
                    OutRGBA[DstIdx + 0] = LinearToSRGBByte(SumR * InvA);
                    OutRGBA[DstIdx + 1] = LinearToSRGBByte(SumG * InvA);
                    OutRGBA[DstIdx + 2] = LinearToSRGBByte(SumB * InvA);
                    OutRGBA[DstIdx + 3] = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt((SumA / (SS * SS)) * 255.0f), 0, 255));
                }
            }
        }
        if (!bHasAnyPixel)
        {
            return false;
        }
        return EncodeRGBAToPng(OutRGBA, IconSize, IconSize, OutPngBytes);
    }
}

bool FV3DItemIconGenerator::IsItemizableModel(const FModelDefinition& Definition)
{
    return Definition.IsVehicle() || Definition.IsItem() || Definition.IsProp();
}

bool FV3DItemIconGenerator::GenerateIconPngForModel(
    const FGWorldBuildModel& Model,
    const FString& ProjectRoot,
    TArray<uint8>& OutPngBytes,
    int32 IconSize)
{
    OutPngBytes.Reset();
    const int32 SafeSize = FMath::Clamp(IconSize, 32, 256);

    // 1. Honor explicit author-supplied IconPath if it exists on disk.
    if (V3DItemIconPrivate::TryLoadAuthoredIconPng(Model.Definition, ProjectRoot, SafeSize, OutPngBytes))
    {
        return true;
    }

    // 2. Default: capture rendered 3D mesh thumbnail directly from baked geometry + textures.
    return V3DItemIconPrivate::RenderModelMeshToPng(Model, SafeSize, OutPngBytes);
}

void FV3DItemIconGenerator::GenerateIconsParallel(
    TArray<FGWorldBuildModel>& Models,
    const FString& ProjectRoot,
    const TFunction<bool()>& ShouldCancel,
    int32 IconSize)
{
    if (Models.IsEmpty())
    {
        return;
    }

    // Ensure ImageWrapper module is already loaded before parallel workers invoke it.
    if (!FModuleManager::Get().IsModuleLoaded(TEXT("ImageWrapper")))
    {
        if (IsInGameThread())
        {
            FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
        }
    }

    ParallelFor(Models.Num(), [&](int32 Index)
    {
        if (ShouldCancel && ShouldCancel())
        {
            return;
        }
        FGWorldBuildModel& Model = Models[Index];
        if (!IsItemizableModel(Model.Definition))
        {
            return;
        }
        // Skip if already populated.
        if (const TArray<uint8>* Existing = Model.Metadata.CustomNodes.Find(FGWorldModelMetadata::CustomNodeKey_ItemIconPng))
        {
            if (!Existing->IsEmpty())
            {
                return;
            }
        }

        TArray<uint8> PngBytes;
        if (GenerateIconPngForModel(Model, ProjectRoot, PngBytes, IconSize) && !PngBytes.IsEmpty())
        {
            Model.Metadata.CustomNodes.Add(FGWorldModelMetadata::CustomNodeKey_ItemIconPng, MoveTemp(PngBytes));
        }
    });
}

bool FV3DItemIconGenerator::DecodePngToBGRA(
    const TArray<uint8>& PngBytes,
    TArray<uint8>& OutBGRA,
    int32& OutWidth,
    int32& OutHeight)
{
    OutBGRA.Reset();
    OutWidth = 0;
    OutHeight = 0;
    if (PngBytes.IsEmpty())
    {
        return false;
    }
    IImageWrapperModule* ImageWrapperModule = FModuleManager::GetModulePtr<IImageWrapperModule>(TEXT("ImageWrapper"));
    if (!ImageWrapperModule)
    {
        return false;
    }
    const TSharedPtr<IImageWrapper> Wrapper = ImageWrapperModule->CreateImageWrapper(EImageFormat::PNG);
    if (!Wrapper.IsValid() || !Wrapper->SetCompressed(PngBytes.GetData(), PngBytes.Num()))
    {
        return false;
    }
    if (!Wrapper->GetRaw(ERGBFormat::BGRA, 8, OutBGRA))
    {
        return false;
    }
    OutWidth = Wrapper->GetWidth();
    OutHeight = Wrapper->GetHeight();
    return OutWidth > 0 && OutHeight > 0 && OutBGRA.Num() == OutWidth * OutHeight * 4;
}

UTexture2D* FV3DItemIconGenerator::CreateTextureFromBGRA(
    const TArray<uint8>& BGRA,
    int32 Width,
    int32 Height,
    UObject* Outer)
{
    check(IsInGameThread());
    if (Width <= 0 || Height <= 0 || Width > 8192 || Height > 8192)
    {
        return nullptr;
    }
    const int64 ExpectedBytes = static_cast<int64>(Width) * static_cast<int64>(Height) * 4ll;
    if (static_cast<int64>(BGRA.Num()) != ExpectedBytes)
    {
        return nullptr;
    }
    UTexture2D* Texture = UTexture2D::CreateTransient(Width, Height, PF_B8G8R8A8);
    if (!IsValid(Texture))
    {
        return nullptr;
    }
    if (Outer)
    {
        Texture->Rename(nullptr, Outer, REN_DontCreateRedirectors | REN_NonTransactional);
    }
    Texture->NeverStream = true;
    Texture->SRGB = true;
    Texture->CompressionSettings = TC_EditorIcon;
    Texture->LODGroup = TEXTUREGROUP_UI;
    Texture->AddressX = TA_Clamp;
    Texture->AddressY = TA_Clamp;
    Texture->Filter = TF_Bilinear;

    FTexturePlatformData* PlatformData = Texture->GetPlatformData();
    if (!PlatformData || PlatformData->Mips.IsEmpty())
    {
        return nullptr;
    }
    void* MipData = PlatformData->Mips[0].BulkData.Lock(LOCK_READ_WRITE);
    if (!MipData)
    {
        PlatformData->Mips[0].BulkData.Unlock();
        return nullptr;
    }
    FMemory::Memcpy(MipData, BGRA.GetData(), static_cast<SIZE_T>(ExpectedBytes));
    PlatformData->Mips[0].BulkData.Unlock();
    Texture->UpdateResource();
    return Texture;
}

UTexture2D* FV3DItemIconGenerator::CreateTextureFromPng(const TArray<uint8>& PngBytes, UObject* Outer)
{
    TArray<uint8> BGRA;
    int32 Width = 0, Height = 0;
    if (!DecodePngToBGRA(PngBytes, BGRA, Width, Height))
    {
        return nullptr;
    }
    return CreateTextureFromBGRA(BGRA, Width, Height, Outer);
}
