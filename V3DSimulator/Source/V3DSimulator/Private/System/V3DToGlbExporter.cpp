// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#include "System/V3DToGlbExporter.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/PlatformFileManager.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Math/Float16Color.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "PixelFormat.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "System/V3DImpostor.h"
#include "System/V3DMaterialTextureArray.h"
#include "System/V3DTerrain.h"
#include "System/WorldArchive.h"

namespace V3DToGlbExporterPrivate
{
    constexpr uint32 GlbMagic = 0x46546C67u;       // "glTF"
    constexpr uint32 GlbVersion = 2u;
    constexpr uint32 ChunkTypeJson = 0x4E4F534Au;  // "JSON"
    constexpr uint32 ChunkTypeBin = 0x004E4942u;   // "BIN\0"

    constexpr int32 CompTypeUnsignedInt = 5125;
    constexpr int32 CompTypeFloat = 5126;
    constexpr int32 TargetArrayBuffer = 34962;
    constexpr int32 TargetElementArrayBuffer = 34963;

    // Precomputed linear-byte -> sRGB-byte lookup table for fast Texture2DArray slice conversion.
    const uint8* GetLinearToSrgbLut()
    {
        static uint8 Lut[256];
        static bool bInitialized = false;
        if (!bInitialized)
        {
            for (int32 i = 0; i < 256; ++i)
            {
                const float Linear = static_cast<float>(i) / 255.0f;
                const FColor Srgb = FLinearColor(Linear, Linear, Linear, 1.0f).ToFColor(true);
                Lut[i] = Srgb.R;
            }
            bInitialized = true;
        }
        return Lut;
    }

    FVector3f ConvertPositionUeToGltf(const FVector3f& P)
    {
        return FVector3f(-P.Y * 0.01f, P.Z * 0.01f, P.X * 0.01f);
    }

    FVector3f ConvertNormalUeToGltf(const FVector3f& N)
    {
        const FVector3f Converted(-N.Y, N.Z, N.X);
        const float LenSq = Converted.SizeSquared();
        return (LenSq > 1.0e-8f && FMath::IsFinite(LenSq)) ? (Converted / FMath::Sqrt(LenSq)) : FVector3f(0.0f, 1.0f, 0.0f);
    }

    FVector ConvertTranslationUeToGltf(const FVector& T)
    {
        return FVector(-T.Y * 0.01, T.Z * 0.01, T.X * 0.01);
    }

    FQuat ConvertRotationUeToGltf(const FQuat& Q)
    {
        FQuat Converted(-Q.Y, Q.Z, Q.X, -Q.W);
        Converted.Normalize();
        return Converted;
    }

    FVector ConvertScaleUeToGltf(const FVector& S)
    {
        return FVector(
            FMath::IsFinite(S.Y) ? S.Y : 1.0,
            FMath::IsFinite(S.Z) ? S.Z : 1.0,
            FMath::IsFinite(S.X) ? S.X : 1.0);
    }

    struct FTextureSliceCacheKey
    {
        int32 TextureId = INDEX_NONE;
        int32 SliceIndex = 0;
        bool bConvertLinearToSrgb = false;

        bool operator==(const FTextureSliceCacheKey& Other) const
        {
            return TextureId == Other.TextureId
                && SliceIndex == Other.SliceIndex
                && bConvertLinearToSrgb == Other.bConvertLinearToSrgb;
        }
    };

    uint32 GetTypeHash(const FTextureSliceCacheKey& Key)
    {
        uint32 H = ::GetTypeHash(Key.TextureId);
        H = HashCombine(H, ::GetTypeHash(Key.SliceIndex));
        H = HashCombine(H, ::GetTypeHash(Key.bConvertLinearToSrgb));
        return H;
    }

    struct FGlbBuilder
    {
        TArray<uint8> BinBuffer;
        TArray<TSharedPtr<FJsonValue>> BufferViews;
        TArray<TSharedPtr<FJsonValue>> Accessors;
        TArray<TSharedPtr<FJsonValue>> Images;
        TArray<TSharedPtr<FJsonValue>> Textures;
        TArray<TSharedPtr<FJsonValue>> Materials;
        TArray<TSharedPtr<FJsonValue>> Meshes;
        TArray<TSharedPtr<FJsonValue>> Nodes;
        TArray<TSharedPtr<FJsonValue>> RootNodeIndices;
        bool bUsedUnlitExtension = false;

        void AlignBin4()
        {
            while ((BinBuffer.Num() & 3) != 0)
            {
                BinBuffer.Add(0);
            }
        }

        int32 AddBufferView(const void* Data, const int32 ByteLength, const int32 Target)
        {
            AlignBin4();
            const int32 Offset = BinBuffer.Num();
            if (ByteLength > 0 && Data != nullptr)
            {
                BinBuffer.Append(static_cast<const uint8*>(Data), ByteLength);
            }
            AlignBin4();

            TSharedRef<FJsonObject> View = MakeShared<FJsonObject>();
            View->SetNumberField(TEXT("buffer"), 0);
            View->SetNumberField(TEXT("byteOffset"), Offset);
            View->SetNumberField(TEXT("byteLength"), ByteLength);
            if (Target != 0)
            {
                View->SetNumberField(TEXT("target"), Target);
            }
            const int32 Index = BufferViews.Num();
            BufferViews.Add(MakeShared<FJsonValueObject>(View));
            return Index;
        }

        int32 AddAccessorVec3(const TArray<FVector3f>& Values, const bool bIncludeMinMax)
        {
            const int32 ViewIdx = AddBufferView(Values.GetData(), Values.Num() * sizeof(FVector3f), TargetArrayBuffer);
            TSharedRef<FJsonObject> Acc = MakeShared<FJsonObject>();
            Acc->SetNumberField(TEXT("bufferView"), ViewIdx);
            Acc->SetNumberField(TEXT("componentType"), CompTypeFloat);
            Acc->SetNumberField(TEXT("count"), Values.Num());
            Acc->SetStringField(TEXT("type"), TEXT("VEC3"));

            if (bIncludeMinMax && Values.Num() > 0)
            {
                FVector3f MinV = Values[0];
                FVector3f MaxV = Values[0];
                for (const FVector3f& V : Values)
                {
                    MinV.X = FMath::Min(MinV.X, V.X);
                    MinV.Y = FMath::Min(MinV.Y, V.Y);
                    MinV.Z = FMath::Min(MinV.Z, V.Z);
                    MaxV.X = FMath::Max(MaxV.X, V.X);
                    MaxV.Y = FMath::Max(MaxV.Y, V.Y);
                    MaxV.Z = FMath::Max(MaxV.Z, V.Z);
                }
                TArray<TSharedPtr<FJsonValue>> MinArr;
                MinArr.Add(MakeShared<FJsonValueNumber>(MinV.X));
                MinArr.Add(MakeShared<FJsonValueNumber>(MinV.Y));
                MinArr.Add(MakeShared<FJsonValueNumber>(MinV.Z));
                TArray<TSharedPtr<FJsonValue>> MaxArr;
                MaxArr.Add(MakeShared<FJsonValueNumber>(MaxV.X));
                MaxArr.Add(MakeShared<FJsonValueNumber>(MaxV.Y));
                MaxArr.Add(MakeShared<FJsonValueNumber>(MaxV.Z));
                Acc->SetArrayField(TEXT("min"), MinArr);
                Acc->SetArrayField(TEXT("max"), MaxArr);
            }

            const int32 Index = Accessors.Num();
            Accessors.Add(MakeShared<FJsonValueObject>(Acc));
            return Index;
        }

        int32 AddAccessorVec2(const TArray<FVector2f>& Values)
        {
            const int32 ViewIdx = AddBufferView(Values.GetData(), Values.Num() * sizeof(FVector2f), TargetArrayBuffer);
            TSharedRef<FJsonObject> Acc = MakeShared<FJsonObject>();
            Acc->SetNumberField(TEXT("bufferView"), ViewIdx);
            Acc->SetNumberField(TEXT("componentType"), CompTypeFloat);
            Acc->SetNumberField(TEXT("count"), Values.Num());
            Acc->SetStringField(TEXT("type"), TEXT("VEC2"));
            const int32 Index = Accessors.Num();
            Accessors.Add(MakeShared<FJsonValueObject>(Acc));
            return Index;
        }

        int32 AddAccessorVec4(const TArray<FVector4f>& Values)
        {
            const int32 ViewIdx = AddBufferView(Values.GetData(), Values.Num() * sizeof(FVector4f), TargetArrayBuffer);
            TSharedRef<FJsonObject> Acc = MakeShared<FJsonObject>();
            Acc->SetNumberField(TEXT("bufferView"), ViewIdx);
            Acc->SetNumberField(TEXT("componentType"), CompTypeFloat);
            Acc->SetNumberField(TEXT("count"), Values.Num());
            Acc->SetStringField(TEXT("type"), TEXT("VEC4"));
            const int32 Index = Accessors.Num();
            Accessors.Add(MakeShared<FJsonValueObject>(Acc));
            return Index;
        }

        int32 AddAccessorIndices(const TArray<uint32>& Values)
        {
            const int32 ViewIdx = AddBufferView(Values.GetData(), Values.Num() * sizeof(uint32), TargetElementArrayBuffer);
            TSharedRef<FJsonObject> Acc = MakeShared<FJsonObject>();
            Acc->SetNumberField(TEXT("bufferView"), ViewIdx);
            Acc->SetNumberField(TEXT("componentType"), CompTypeUnsignedInt);
            Acc->SetNumberField(TEXT("count"), Values.Num());
            Acc->SetStringField(TEXT("type"), TEXT("SCALAR"));
            const int32 Index = Accessors.Num();
            Accessors.Add(MakeShared<FJsonValueObject>(Acc));
            return Index;
        }

        /**
         * Extracts a single 2D slice (SliceIndex = 0 for regular Texture2D, 0..NumLayers-1 for Texture2DArray)
         * from BakedTex, converts to RGBA8 (applying linear->sRGB when requested for color/emissive maps),
         * skips trivial 1x1 neutral placeholders when bSkipIfTrivialDefault is true, and embeds as PNG.
         */
        int32 TryAddTextureSlicePng(
            const FGWorldBakedTexture& BakedTex,
            const int32 SliceIndex,
            const bool bConvertLinearToSrgb,
            const FString& LabelSuffix,
            const bool bSkipIfAllBlack,
            const bool bSkipIfFlatNormal,
            const bool bSkipIfOpaqueWhite)
        {
            if (BakedTex.Mips.IsEmpty())
            {
                return INDEX_NONE;
            }
            const FGWorldBakedTextureMip& Mip0 = BakedTex.Mips[0];
            const int32 NumSlices = FMath::Max(1, Mip0.SizeZ > 0 ? Mip0.SizeZ : BakedTex.NumLayers);
            if (Mip0.SizeX <= 0 || Mip0.SizeY <= 0 || SliceIndex < 0 || SliceIndex >= NumSlices || Mip0.Bytes.IsEmpty())
            {
                return INDEX_NONE;
            }

            const int64 PixelCount = static_cast<int64>(Mip0.SizeX) * static_cast<int64>(Mip0.SizeY);
            const bool bIsBGRA8 = (BakedTex.PixelFormat == static_cast<int32>(PF_B8G8R8A8));
            const bool bIsRGBA8 = (BakedTex.PixelFormat == static_cast<int32>(PF_R8G8B8A8));
            const bool bIsFloatRGBA = (BakedTex.PixelFormat == static_cast<int32>(PF_FloatRGBA));
            if (!bIsBGRA8 && !bIsRGBA8 && !bIsFloatRGBA)
            {
                return INDEX_NONE;
            }

            const int64 BytesPerPixel = bIsFloatRGBA ? 8ll : 4ll;
            const int64 SliceBytes = PixelCount * BytesPerPixel;
            const int64 SliceOffset = static_cast<int64>(SliceIndex) * SliceBytes;
            if (SliceOffset + SliceBytes > Mip0.Bytes.Num())
            {
                return INDEX_NONE;
            }

            TArray<uint8> RgbaBytes;
            RgbaBytes.SetNumUninitialized(static_cast<int32>(PixelCount * 4ll));
            const uint8* Src = Mip0.Bytes.GetData() + SliceOffset;
            const uint8* SrgbLut = bConvertLinearToSrgb ? GetLinearToSrgbLut() : nullptr;

            bool bAllBlack = bSkipIfAllBlack;
            bool bFlatNormal = bSkipIfFlatNormal;
            bool bOpaqueWhite = bSkipIfOpaqueWhite;

            if (bIsFloatRGBA)
            {
                const FFloat16Color* HalfPixels = reinterpret_cast<const FFloat16Color*>(Src);
                for (int64 p = 0; p < PixelCount; ++p)
                {
                    const FLinearColor Lin(
                        FMath::Clamp(static_cast<float>(HalfPixels[p].R), 0.0f, 1.0f),
                        FMath::Clamp(static_cast<float>(HalfPixels[p].G), 0.0f, 1.0f),
                        FMath::Clamp(static_cast<float>(HalfPixels[p].B), 0.0f, 1.0f),
                        FMath::Clamp(static_cast<float>(HalfPixels[p].A), 0.0f, 1.0f));
                    const FColor C = Lin.ToFColor(bConvertLinearToSrgb);
                    const int64 OutIdx = p * 4ll;
                    RgbaBytes[OutIdx + 0] = C.R;
                    RgbaBytes[OutIdx + 1] = C.G;
                    RgbaBytes[OutIdx + 2] = C.B;
                    RgbaBytes[OutIdx + 3] = C.A;

                    if (bAllBlack && (C.R > 2 || C.G > 2 || C.B > 2)) bAllBlack = false;
                    if (bFlatNormal && (FMath::Abs(int32(C.R) - 128) > 3 || FMath::Abs(int32(C.G) - 128) > 3 || C.B < 245)) bFlatNormal = false;
                    if (bOpaqueWhite && (C.R < 252 || C.G < 252 || C.B < 252 || C.A < 252)) bOpaqueWhite = false;
                }
            }
            else
            {
                for (int64 p = 0; p < PixelCount; ++p)
                {
                    const int64 Idx = p * 4ll;
                    uint8 R = bIsBGRA8 ? Src[Idx + 2] : Src[Idx + 0];
                    uint8 G = Src[Idx + 1];
                    uint8 B = bIsBGRA8 ? Src[Idx + 0] : Src[Idx + 2];
                    const uint8 A = Src[Idx + 3];
                    if (SrgbLut)
                    {
                        R = SrgbLut[R];
                        G = SrgbLut[G];
                        B = SrgbLut[B];
                    }
                    RgbaBytes[Idx + 0] = R;
                    RgbaBytes[Idx + 1] = G;
                    RgbaBytes[Idx + 2] = B;
                    RgbaBytes[Idx + 3] = A;

                    if (bAllBlack && (R > 2 || G > 2 || B > 2)) bAllBlack = false;
                    if (bFlatNormal && (FMath::Abs(int32(R) - 128) > 3 || FMath::Abs(int32(G) - 128) > 3 || B < 245)) bFlatNormal = false;
                    if (bOpaqueWhite && (R < 252 || G < 252 || B < 252 || A < 252)) bOpaqueWhite = false;
                }
            }

            if (bAllBlack || bFlatNormal || bOpaqueWhite)
            {
                return INDEX_NONE;
            }

            IImageWrapperModule& ImageWrapperModule = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
            TSharedPtr<IImageWrapper> PngWriter = ImageWrapperModule.CreateImageWrapper(EImageFormat::PNG);
            if (!PngWriter.IsValid() || !PngWriter->SetRaw(RgbaBytes.GetData(), RgbaBytes.Num(), Mip0.SizeX, Mip0.SizeY, ERGBFormat::RGBA, 8))
            {
                return INDEX_NONE;
            }
            const TArray64<uint8> PngBytes = PngWriter->GetCompressed();
            if (PngBytes.IsEmpty() || PngBytes.Num() > MAX_int32)
            {
                return INDEX_NONE;
            }

            const int32 ViewIdx = AddBufferView(PngBytes.GetData(), static_cast<int32>(PngBytes.Num()), 0);
            TSharedRef<FJsonObject> ImageObj = MakeShared<FJsonObject>();
            ImageObj->SetNumberField(TEXT("bufferView"), ViewIdx);
            ImageObj->SetStringField(TEXT("mimeType"), TEXT("image/png"));
            if (!BakedTex.Name.IsEmpty())
            {
                ImageObj->SetStringField(TEXT("name"), LabelSuffix.IsEmpty() ? BakedTex.Name : (BakedTex.Name + LabelSuffix));
            }
            const int32 ImageIdx = Images.Num();
            Images.Add(MakeShared<FJsonValueObject>(ImageObj));

            TSharedRef<FJsonObject> TexObj = MakeShared<FJsonObject>();
            TexObj->SetNumberField(TEXT("source"), ImageIdx);
            const int32 TexIdx = Textures.Num();
            Textures.Add(MakeShared<FJsonValueObject>(TexObj));
            return TexIdx;
        }

        int32 AddStandardMaterial(
            const FGWorldBakedMaterial& BakedMat,
            const TMap<int32, const FGWorldBakedTexture*>& TextureById,
            TMap<FTextureSliceCacheKey, int32>& SliceTexCache,
            int32& InOutExportedTextures)
        {
            TSharedRef<FJsonObject> MatObj = MakeShared<FJsonObject>();
            if (!BakedMat.Name.IsEmpty())
            {
                MatObj->SetStringField(TEXT("name"), BakedMat.Name);
            }

            FLinearColor BaseColor(1.0f, 1.0f, 1.0f, 1.0f);
            FLinearColor EmissiveColor(0.0f, 0.0f, 0.0f, 1.0f);
            float Metallic = 0.0f;
            float Roughness = 0.8f;
            float AlphaCutoff = 0.5f;

            for (const FGWorldBakedVectorParameter& Vec : BakedMat.Vectors)
            {
                if (Vec.Name.Equals(TEXT("baseColorFactor"), ESearchCase::IgnoreCase)
                    || Vec.Name.Contains(TEXT("BaseColor"), ESearchCase::IgnoreCase)
                    || Vec.Name.Equals(TEXT("Color"), ESearchCase::IgnoreCase))
                {
                    BaseColor = Vec.Value;
                }
                else if (Vec.Name.Contains(TEXT("Emissive"), ESearchCase::IgnoreCase))
                {
                    EmissiveColor = Vec.Value;
                }
            }
            for (const FGWorldBakedScalarParameter& Sc : BakedMat.Scalars)
            {
                if (Sc.Name.Contains(TEXT("Metallic"), ESearchCase::IgnoreCase))
                {
                    Metallic = FMath::Clamp(Sc.Value, 0.0f, 1.0f);
                }
                else if (Sc.Name.Contains(TEXT("Roughness"), ESearchCase::IgnoreCase))
                {
                    Roughness = FMath::Clamp(Sc.Value, 0.0f, 1.0f);
                }
                else if (Sc.Name.Contains(TEXT("AlphaCutoff"), ESearchCase::IgnoreCase))
                {
                    AlphaCutoff = FMath::Clamp(Sc.Value, 0.0f, 1.0f);
                }
            }

            auto ResolveCachedSlice = [&](
                const FGWorldBakedTexture* Tex,
                const int32 SliceIndex,
                const bool bConvertLinearToSrgb,
                const FString& Suffix,
                const bool bSkipBlack,
                const bool bSkipFlatNormal,
                const bool bSkipWhite) -> int32
            {
                if (!Tex) return INDEX_NONE;
                const FTextureSliceCacheKey Key{ Tex->TextureId, SliceIndex, bConvertLinearToSrgb };
                if (const int32* Cached = SliceTexCache.Find(Key))
                {
                    return *Cached;
                }
                const int32 Created = TryAddTextureSlicePng(
                    *Tex, SliceIndex, bConvertLinearToSrgb, Suffix, bSkipBlack, bSkipFlatNormal, bSkipWhite);
                SliceTexCache.Add(Key, Created);
                if (Created != INDEX_NONE)
                {
                    ++InOutExportedTextures;
                }
                return Created;
            };

            int32 BaseColorTexIdx = INDEX_NONE;
            int32 NormalTexIdx = INDEX_NONE;
            int32 OrmTexIdx = INDEX_NONE;
            int32 EmissiveTexIdx = INDEX_NONE;

            // 1) Check packed 4-slice V3D_MaterialArray first
            const FGWorldBakedTexture* MaterialArrayTex = nullptr;
            for (const FGWorldBakedTextureParameter& TexParam : BakedMat.Textures)
            {
                if (TexParam.Name.Equals(V3DMaterialTextureArray::ArrayTextureParamName, ESearchCase::IgnoreCase))
                {
                    if (const FGWorldBakedTexture* const* Found = TextureById.Find(TexParam.TextureId))
                    {
                        MaterialArrayTex = *Found;
                        break;
                    }
                }
            }

            if (MaterialArrayTex && MaterialArrayTex->NumLayers >= V3DMaterialTextureArray::SliceCount)
            {
                // V3D_MaterialArray stores linear BGRA8 (bSRGB == false); convert color/emissive slices to sRGB for glTF.
                const bool bNeedSrgb = !MaterialArrayTex->bSRGB;
                BaseColorTexIdx = ResolveCachedSlice(MaterialArrayTex, V3DMaterialTextureArray::SliceBaseColor, bNeedSrgb, TEXT("_BaseColor"), false, false, true);
                NormalTexIdx = ResolveCachedSlice(MaterialArrayTex, V3DMaterialTextureArray::SliceNormal, false, TEXT("_Normal"), false, true, false);
                OrmTexIdx = ResolveCachedSlice(MaterialArrayTex, V3DMaterialTextureArray::SliceORM, false, TEXT("_ORM"), false, false, true);
                EmissiveTexIdx = ResolveCachedSlice(MaterialArrayTex, V3DMaterialTextureArray::SliceEmissive, bNeedSrgb, TEXT("_Emissive"), true, false, false);
            }
            else
            {
                // 2) Standard unpacked Texture2D parameters
                for (const FGWorldBakedTextureParameter& TexParam : BakedMat.Textures)
                {
                    const FGWorldBakedTexture* const* Found = TextureById.Find(TexParam.TextureId);
                    if (!Found || !(*Found)) continue;
                    const FGWorldBakedTexture* Tex = *Found;
                    if (BaseColorTexIdx == INDEX_NONE
                        && (TexParam.Name.Contains(TEXT("BaseColor"), ESearchCase::IgnoreCase)
                            || TexParam.Name.Contains(TEXT("Albedo"), ESearchCase::IgnoreCase)
                            || TexParam.Name.Contains(TEXT("Diffuse"), ESearchCase::IgnoreCase)))
                    {
                        BaseColorTexIdx = ResolveCachedSlice(Tex, 0, !Tex->bSRGB, TEXT(""), false, false, false);
                    }
                    else if (NormalTexIdx == INDEX_NONE && TexParam.Name.Contains(TEXT("Normal"), ESearchCase::IgnoreCase))
                    {
                        NormalTexIdx = ResolveCachedSlice(Tex, 0, false, TEXT(""), false, true, false);
                    }
                    else if (OrmTexIdx == INDEX_NONE
                        && (TexParam.Name.Contains(TEXT("MetallicRoughness"), ESearchCase::IgnoreCase)
                            || TexParam.Name.Contains(TEXT("ORM"), ESearchCase::IgnoreCase)))
                    {
                        OrmTexIdx = ResolveCachedSlice(Tex, 0, false, TEXT(""), false, false, false);
                    }
                    else if (EmissiveTexIdx == INDEX_NONE && TexParam.Name.Contains(TEXT("Emissive"), ESearchCase::IgnoreCase))
                    {
                        EmissiveTexIdx = ResolveCachedSlice(Tex, 0, !Tex->bSRGB, TEXT(""), true, false, false);
                    }
                }
            }

            TSharedRef<FJsonObject> Pbr = MakeShared<FJsonObject>();
            TArray<TSharedPtr<FJsonValue>> BaseColorArr;
            BaseColorArr.Add(MakeShared<FJsonValueNumber>(FMath::Clamp(BaseColor.R, 0.0f, 1.0f)));
            BaseColorArr.Add(MakeShared<FJsonValueNumber>(FMath::Clamp(BaseColor.G, 0.0f, 1.0f)));
            BaseColorArr.Add(MakeShared<FJsonValueNumber>(FMath::Clamp(BaseColor.B, 0.0f, 1.0f)));
            BaseColorArr.Add(MakeShared<FJsonValueNumber>(FMath::Clamp(BaseColor.A, 0.0f, 1.0f)));
            Pbr->SetArrayField(TEXT("baseColorFactor"), BaseColorArr);
            Pbr->SetNumberField(TEXT("metallicFactor"), Metallic);
            Pbr->SetNumberField(TEXT("roughnessFactor"), Roughness);

            if (BaseColorTexIdx != INDEX_NONE)
            {
                TSharedRef<FJsonObject> TexInfo = MakeShared<FJsonObject>();
                TexInfo->SetNumberField(TEXT("index"), BaseColorTexIdx);
                Pbr->SetObjectField(TEXT("baseColorTexture"), TexInfo);
            }
            if (OrmTexIdx != INDEX_NONE)
            {
                TSharedRef<FJsonObject> TexInfo = MakeShared<FJsonObject>();
                TexInfo->SetNumberField(TEXT("index"), OrmTexIdx);
                Pbr->SetObjectField(TEXT("metallicRoughnessTexture"), TexInfo);
            }

            MatObj->SetObjectField(TEXT("pbrMetallicRoughness"), Pbr);

            if (NormalTexIdx != INDEX_NONE)
            {
                TSharedRef<FJsonObject> NormInfo = MakeShared<FJsonObject>();
                NormInfo->SetNumberField(TEXT("index"), NormalTexIdx);
                MatObj->SetObjectField(TEXT("normalTexture"), NormInfo);
            }
            if (OrmTexIdx != INDEX_NONE)
            {
                TSharedRef<FJsonObject> OccInfo = MakeShared<FJsonObject>();
                OccInfo->SetNumberField(TEXT("index"), OrmTexIdx);
                MatObj->SetObjectField(TEXT("occlusionTexture"), OccInfo);
            }
            if (EmissiveTexIdx != INDEX_NONE)
            {
                TSharedRef<FJsonObject> EmInfo = MakeShared<FJsonObject>();
                EmInfo->SetNumberField(TEXT("index"), EmissiveTexIdx);
                MatObj->SetObjectField(TEXT("emissiveTexture"), EmInfo);
                TArray<TSharedPtr<FJsonValue>> EmissiveArr;
                EmissiveArr.Add(MakeShared<FJsonValueNumber>(FMath::Max(EmissiveColor.R, 1.0f)));
                EmissiveArr.Add(MakeShared<FJsonValueNumber>(FMath::Max(EmissiveColor.G, 1.0f)));
                EmissiveArr.Add(MakeShared<FJsonValueNumber>(FMath::Max(EmissiveColor.B, 1.0f)));
                MatObj->SetArrayField(TEXT("emissiveFactor"), EmissiveArr);
            }
            else if (EmissiveColor.R > 0.001f || EmissiveColor.G > 0.001f || EmissiveColor.B > 0.001f)
            {
                TArray<TSharedPtr<FJsonValue>> EmissiveArr;
                EmissiveArr.Add(MakeShared<FJsonValueNumber>(FMath::Clamp(EmissiveColor.R, 0.0f, 1.0f)));
                EmissiveArr.Add(MakeShared<FJsonValueNumber>(FMath::Clamp(EmissiveColor.G, 0.0f, 1.0f)));
                EmissiveArr.Add(MakeShared<FJsonValueNumber>(FMath::Clamp(EmissiveColor.B, 0.0f, 1.0f)));
                MatObj->SetArrayField(TEXT("emissiveFactor"), EmissiveArr);
            }

            // EglTFRuntimeMaterialType: 0=Opaque, 1=Translucent, 2=TwoSided, 3=TwoSidedTranslucent, 4=Masked, 5=TwoSidedMasked
            const bool bIsMasked = (BakedMat.MaterialType == 4 || BakedMat.MaterialType == 5);
            const bool bIsTranslucent = (BakedMat.MaterialType == 1 || BakedMat.MaterialType == 3);
            const bool bIsTwoSided = (BakedMat.MaterialType == 2 || BakedMat.MaterialType == 3 || BakedMat.MaterialType == 5);
            if (bIsMasked)
            {
                MatObj->SetStringField(TEXT("alphaMode"), TEXT("MASK"));
                MatObj->SetNumberField(TEXT("alphaCutoff"), AlphaCutoff);
            }
            else if (bIsTranslucent)
            {
                MatObj->SetStringField(TEXT("alphaMode"), TEXT("BLEND"));
            }
            if (bIsTwoSided)
            {
                MatObj->SetBoolField(TEXT("doubleSided"), true);
            }
            if (BakedMat.bUnlit)
            {
                TSharedRef<FJsonObject> Ext = MakeShared<FJsonObject>();
                Ext->SetObjectField(TEXT("KHR_materials_unlit"), MakeShared<FJsonObject>());
                MatObj->SetObjectField(TEXT("extensions"), Ext);
                bUsedUnlitExtension = true;
            }

            const int32 MatIdx = Materials.Num();
            Materials.Add(MakeShared<FJsonValueObject>(MatObj));
            return MatIdx;
        }

        /**
         * Splits a V3D.TerrainPalette material into up to 4 independent standard glTF PBR materials,
         * one per Texture2DArray slice (Layer 0..3), so terrain exports cleanly without vertex-color splat tinting.
         */
        TArray<int32> AddSeparatedTerrainMaterials(
            const FGWorldBakedMaterial& PaletteMat,
            const TMap<int32, const FGWorldBakedMaterial*>& MaterialById,
            const TMap<int32, const FGWorldBakedTexture*>& TextureById,
            TMap<FTextureSliceCacheKey, int32>& SliceTexCache,
            int32& InOutExportedTextures,
            int32& InOutExportedMaterials)
        {
            TArray<int32> LayerMatIndices;
            LayerMatIndices.Init(INDEX_NONE, 4);

            const FGWorldBakedTexture* BaseColorArr = nullptr;
            const FGWorldBakedTexture* NormalArr = nullptr;
            const FGWorldBakedTexture* OrmArr = nullptr;
            const FGWorldBakedTexture* EmissiveArr = nullptr;

            for (const FGWorldBakedTextureParameter& Param : PaletteMat.Textures)
            {
                const FGWorldBakedTexture* const* Found = TextureById.Find(Param.TextureId);
                if (!Found || !(*Found)) continue;
                if (Param.Name.Equals(TEXT("V3D_BaseColorArray"), ESearchCase::IgnoreCase)) BaseColorArr = *Found;
                else if (Param.Name.Equals(TEXT("V3D_NormalArray"), ESearchCase::IgnoreCase)) NormalArr = *Found;
                else if (Param.Name.Equals(TEXT("V3D_ORMArray"), ESearchCase::IgnoreCase)) OrmArr = *Found;
                else if (Param.Name.Equals(TEXT("V3D_EmissiveArray"), ESearchCase::IgnoreCase)) EmissiveArr = *Found;
            }

            TMap<int32, FString> LayerNames;
            for (const FGWorldBakedScalarParameter& Sc : PaletteMat.Scalars)
            {
                if (Sc.Name.StartsWith(TEXT("V3D_SourceMaterial"), ESearchCase::IgnoreCase) && Sc.Name.Len() == 19)
                {
                    const int32 Layer = Sc.Name[18] - TEXT('0');
                    if (Layer >= 0 && Layer < 4)
                    {
                        const int32 SrcId = FMath::RoundToInt(Sc.Value);
                        if (const FGWorldBakedMaterial* const* SrcMat = MaterialById.Find(SrcId); SrcMat && *SrcMat)
                        {
                            LayerNames.Add(Layer, (*SrcMat)->Name);
                        }
                    }
                }
            }

            auto ResolveSlice = [&](const FGWorldBakedTexture* Tex, int32 Layer, bool bLinearToSrgb, const TCHAR* Suffix, bool bSkipBlack, bool bSkipFlatNormal) -> int32
            {
                if (!Tex || Layer >= FMath::Max(1, Tex->NumLayers)) return INDEX_NONE;
                const FTextureSliceCacheKey Key{ Tex->TextureId, Layer, bLinearToSrgb };
                if (const int32* Cached = SliceTexCache.Find(Key))
                {
                    return *Cached;
                }
                const int32 Created = TryAddTextureSlicePng(
                    *Tex, Layer, bLinearToSrgb, FString::Printf(TEXT("_L%d_%s"), Layer, Suffix), bSkipBlack, bSkipFlatNormal, false);
                SliceTexCache.Add(Key, Created);
                if (Created != INDEX_NONE)
                {
                    ++InOutExportedTextures;
                }
                return Created;
            };

            for (int32 Layer = 0; Layer < 4; ++Layer)
            {
                TSharedRef<FJsonObject> MatObj = MakeShared<FJsonObject>();
                const FString* FoundName = LayerNames.Find(Layer);
                MatObj->SetStringField(TEXT("name"), (FoundName && !FoundName->IsEmpty())
                    ? *FoundName
                    : FString::Printf(TEXT("Terrain_Layer_%d"), Layer));

                const int32 BaseTex = ResolveSlice(BaseColorArr, Layer, BaseColorArr ? !BaseColorArr->bSRGB : false, TEXT("Base"), false, false);
                const int32 NormTex = ResolveSlice(NormalArr, Layer, false, TEXT("Normal"), false, true);
                const int32 OrmTex = ResolveSlice(OrmArr, Layer, false, TEXT("ORM"), false, false);
                const int32 EmTex = ResolveSlice(EmissiveArr, Layer, EmissiveArr ? !EmissiveArr->bSRGB : true, TEXT("Emissive"), true, false);

                TSharedRef<FJsonObject> Pbr = MakeShared<FJsonObject>();
                TArray<TSharedPtr<FJsonValue>> WhiteArr;
                WhiteArr.Add(MakeShared<FJsonValueNumber>(1.0));
                WhiteArr.Add(MakeShared<FJsonValueNumber>(1.0));
                WhiteArr.Add(MakeShared<FJsonValueNumber>(1.0));
                WhiteArr.Add(MakeShared<FJsonValueNumber>(1.0));
                Pbr->SetArrayField(TEXT("baseColorFactor"), WhiteArr);
                Pbr->SetNumberField(TEXT("metallicFactor"), OrmTex != INDEX_NONE ? 1.0 : 0.0);
                Pbr->SetNumberField(TEXT("roughnessFactor"), OrmTex != INDEX_NONE ? 1.0 : 0.85);

                if (BaseTex != INDEX_NONE)
                {
                    TSharedRef<FJsonObject> TexInfo = MakeShared<FJsonObject>();
                    TexInfo->SetNumberField(TEXT("index"), BaseTex);
                    Pbr->SetObjectField(TEXT("baseColorTexture"), TexInfo);
                }
                if (OrmTex != INDEX_NONE)
                {
                    TSharedRef<FJsonObject> TexInfo = MakeShared<FJsonObject>();
                    TexInfo->SetNumberField(TEXT("index"), OrmTex);
                    Pbr->SetObjectField(TEXT("metallicRoughnessTexture"), TexInfo);
                }
                MatObj->SetObjectField(TEXT("pbrMetallicRoughness"), Pbr);

                if (NormTex != INDEX_NONE)
                {
                    TSharedRef<FJsonObject> NormInfo = MakeShared<FJsonObject>();
                    NormInfo->SetNumberField(TEXT("index"), NormTex);
                    MatObj->SetObjectField(TEXT("normalTexture"), NormInfo);
                }
                if (OrmTex != INDEX_NONE)
                {
                    TSharedRef<FJsonObject> OccInfo = MakeShared<FJsonObject>();
                    OccInfo->SetNumberField(TEXT("index"), OrmTex);
                    MatObj->SetObjectField(TEXT("occlusionTexture"), OccInfo);
                }
                if (EmTex != INDEX_NONE)
                {
                    TSharedRef<FJsonObject> EmInfo = MakeShared<FJsonObject>();
                    EmInfo->SetNumberField(TEXT("index"), EmTex);
                    MatObj->SetObjectField(TEXT("emissiveTexture"), EmInfo);
                    TArray<TSharedPtr<FJsonValue>> OneRgb;
                    OneRgb.Add(MakeShared<FJsonValueNumber>(1.0));
                    OneRgb.Add(MakeShared<FJsonValueNumber>(1.0));
                    OneRgb.Add(MakeShared<FJsonValueNumber>(1.0));
                    MatObj->SetArrayField(TEXT("emissiveFactor"), OneRgb);
                }

                const int32 MatIdx = Materials.Num();
                Materials.Add(MakeShared<FJsonValueObject>(MatObj));
                LayerMatIndices[Layer] = MatIdx;
                ++InOutExportedMaterials;
            }

            return LayerMatIndices;
        }
    };

    bool ShouldExportVertexColors(const TArray<FVector4f>& Colors)
    {
        if (Colors.IsEmpty()) return false;
        bool bAllWhite = true;
        bool bAllZero = true;
        for (const FVector4f& C : Colors)
        {
            if (bAllWhite && (FMath::Abs(C.X - 1.0f) > 0.01f || FMath::Abs(C.Y - 1.0f) > 0.01f
                || FMath::Abs(C.Z - 1.0f) > 0.01f || FMath::Abs(C.W - 1.0f) > 0.01f))
            {
                bAllWhite = false;
            }
            if (bAllZero && (FMath::Abs(C.X) > 0.005f || FMath::Abs(C.Y) > 0.005f || FMath::Abs(C.Z) > 0.005f))
            {
                bAllZero = false;
            }
            if (!bAllWhite && !bAllZero) return true;
        }
        return false;
    }
}

bool FV3DToGlbExporter::ExportArchiveToGlb(
    const FString& ArchivePath,
    const FString& OutputGlbPath,
    FV3DGlbExportSummary& OutSummary,
    FString& OutError)
{
    using namespace V3DToGlbExporterPrivate;
    OutSummary = FV3DGlbExportSummary();
    OutError.Reset();

    const TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> Reader = FGWorldArchiveReader::Open(ArchivePath, OutError);
    if (!Reader.IsValid())
    {
        if (OutError.IsEmpty()) OutError = TEXT("Failed to open .v3d archive.");
        return false;
    }

    TArray<FGWorldModelRecord> Records;
    Reader->GetRecords(Records);
    if (Records.IsEmpty())
    {
        OutError = TEXT("Archive contains no exportable 3D models.");
        return false;
    }

    FGlbBuilder Builder;
    Builder.BinBuffer.Reserve(4 * 1024 * 1024);

    for (const FGWorldModelRecord& Record : Records)
    {
        FGWorldModelMetadata Metadata;
        FGWorldModelManifest Manifest;
        FString ModelError;
        if (!Reader->ReadModelMetadata(Record.Definition.UUID, Metadata, ModelError))
        {
            continue;
        }
        if (!Reader->ReadModelManifest(Record.Definition.UUID, Manifest, ModelError))
        {
            continue;
        }

        TArray<int32> MeshIndices;
        Manifest.MeshRanges.GetKeys(MeshIndices);
        MeshIndices.Sort();
        if (MeshIndices.IsEmpty())
        {
            continue;
        }

        FGWorldBakedAssetBundle Bundle;
        if (!Reader->ReadMeshBundle(
                Record.Definition.UUID,
                Manifest,
                MeshIndices,
                INDEX_NONE,
                true,
                Bundle,
                ModelError))
        {
            continue;
        }

        // Index textures and materials by local ID
        TMap<int32, const FGWorldBakedTexture*> TextureById;
        TextureById.Reserve(Bundle.Textures.Num());
        for (const FGWorldBakedTexture& Tex : Bundle.Textures)
        {
            TextureById.Add(Tex.TextureId, &Tex);
        }

        TMap<int32, const FGWorldBakedMaterial*> MaterialById;
        MaterialById.Reserve(Bundle.Materials.Num());
        for (const FGWorldBakedMaterial& Mat : Bundle.Materials)
        {
            MaterialById.Add(Mat.MaterialId, &Mat);
        }

        TMap<FTextureSliceCacheKey, int32> SliceTexCache;
        TMap<int32, int32> LocalMatIdToGltfMatIdx;
        TMap<int32, TArray<int32>> TerrainPaletteToLayerMats;
        TSet<int32> ImpostorMaterialIds;

        // 1. Export materials (separating TerrainPalette into up to 4 standard PBR materials, skipping Impostors)
        for (const FGWorldBakedMaterial& Mat : Bundle.Materials)
        {
            if (V3DImpostor::IsImpostorMaterial(Mat) || Mat.Name.Contains(TEXT("Impostor"), ESearchCase::IgnoreCase))
            {
                ImpostorMaterialIds.Add(Mat.MaterialId);
                continue;
            }
            if (V3DTerrain::IsPaletteMaterial(Mat) || Mat.Name.Equals(TEXT("V3D.TerrainPalette"), ESearchCase::IgnoreCase))
            {
                TArray<int32> LayerMats = Builder.AddSeparatedTerrainMaterials(
                    Mat, MaterialById, TextureById, SliceTexCache,
                    OutSummary.ExportedTextures, OutSummary.ExportedMaterials);
                TerrainPaletteToLayerMats.Add(Mat.MaterialId, MoveTemp(LayerMats));
                continue;
            }
            const int32 GltfMatIdx = Builder.AddStandardMaterial(
                Mat, TextureById, SliceTexCache, OutSummary.ExportedTextures);
            LocalMatIdToGltfMatIdx.Add(Mat.MaterialId, GltfMatIdx);
            ++OutSummary.ExportedMaterials;
        }

        // 2. Export meshes and primitives
        TMap<int32, int32> LocalMeshIdxToGltfMeshIdx;
        for (const FGWorldBakedMesh& Mesh : Bundle.Meshes)
        {
            TArray<TSharedPtr<FJsonValue>> PrimitivesJson;
            for (const FGWorldBakedPrimitive& Prim : Mesh.Primitives)
            {
                if (Prim.Positions.IsEmpty() || ImpostorMaterialIds.Contains(Prim.MaterialId))
                {
                    continue;
                }

                const TArray<int32>* TerrainLayerMats = TerrainPaletteToLayerMats.Find(Prim.MaterialId);
                const bool bIsTerrainPrim = (TerrainLayerMats != nullptr)
                    || Prim.MaterialName.Equals(TEXT("V3D.TerrainPalette"), ESearchCase::IgnoreCase);

                TArray<FVector3f> ConvertedPos;
                ConvertedPos.Reserve(Prim.Positions.Num());
                for (const FVector3f& P : Prim.Positions)
                {
                    ConvertedPos.Add(ConvertPositionUeToGltf(P));
                }
                const int32 PosAccIdx = Builder.AddAccessorVec3(ConvertedPos, true);

                int32 NormAccIdx = INDEX_NONE;
                if (Prim.Normals.Num() == Prim.Positions.Num())
                {
                    TArray<FVector3f> ConvertedNorms;
                    ConvertedNorms.Reserve(Prim.Normals.Num());
                    for (const FVector3f& N : Prim.Normals)
                    {
                        ConvertedNorms.Add(ConvertNormalUeToGltf(N));
                    }
                    NormAccIdx = Builder.AddAccessorVec3(ConvertedNorms, false);
                }

                int32 Uv0AccIdx = INDEX_NONE;
                if (Prim.UVs.Num() > 0 && Prim.UVs[0].Num() == Prim.Positions.Num())
                {
                    Uv0AccIdx = Builder.AddAccessorVec2(Prim.UVs[0]);
                }

                // NEVER emit COLOR_0 for terrain primitives (Prim.Colors holds RGBA splat weights, not visual colors!).
                int32 ColorAccIdx = INDEX_NONE;
                if (!bIsTerrainPrim && Prim.Colors.Num() == Prim.Positions.Num() && ShouldExportVertexColors(Prim.Colors))
                {
                    ColorAccIdx = Builder.AddAccessorVec4(Prim.Colors);
                }

                auto MakeAttribs = [&]() -> TSharedRef<FJsonObject>
                {
                    TSharedRef<FJsonObject> Attribs = MakeShared<FJsonObject>();
                    Attribs->SetNumberField(TEXT("POSITION"), PosAccIdx);
                    if (NormAccIdx != INDEX_NONE) Attribs->SetNumberField(TEXT("NORMAL"), NormAccIdx);
                    if (Uv0AccIdx != INDEX_NONE) Attribs->SetNumberField(TEXT("TEXCOORD_0"), Uv0AccIdx);
                    if (ColorAccIdx != INDEX_NONE) Attribs->SetNumberField(TEXT("COLOR_0"), ColorAccIdx);
                    return Attribs;
                };

                // Terrain splitting: partition triangles by dominant RGBA splat layer into separate materials
                if (bIsTerrainPrim && TerrainLayerMats != nullptr && Prim.Mode == 4 && Prim.Indices.Num() >= 3)
                {
                    TArray<uint32> LayerBuckets[4];
                    const bool bHasWeights = (Prim.Colors.Num() == Prim.Positions.Num());
                    for (int32 i = 0; i + 2 < Prim.Indices.Num(); i += 3)
                    {
                        const uint32 I0 = Prim.Indices[i];
                        const uint32 I1 = Prim.Indices[i + 1];
                        const uint32 I2 = Prim.Indices[i + 2];
                        int32 DominantLayer = 0;
                        if (bHasWeights && I0 < static_cast<uint32>(Prim.Colors.Num())
                            && I1 < static_cast<uint32>(Prim.Colors.Num())
                            && I2 < static_cast<uint32>(Prim.Colors.Num()))
                        {
                            const FVector4f Avg = Prim.Colors[I0] + Prim.Colors[I1] + Prim.Colors[I2];
                            const float W[4] = { Avg.X, Avg.Y, Avg.Z, Avg.W };
                            float Best = W[0];
                            for (int32 L = 1; L < 4; ++L)
                            {
                                if (W[L] > Best)
                                {
                                    Best = W[L];
                                    DominantLayer = L;
                                }
                            }
                        }
                        // Flip winding for LH->RH basis conversion
                        LayerBuckets[DominantLayer].Add(I0);
                        LayerBuckets[DominantLayer].Add(I2);
                        LayerBuckets[DominantLayer].Add(I1);
                    }

                    for (int32 L = 0; L < 4; ++L)
                    {
                        if (LayerBuckets[L].IsEmpty()) continue;
                        TSharedRef<FJsonObject> SubPrim = MakeShared<FJsonObject>();
                        SubPrim->SetObjectField(TEXT("attributes"), MakeAttribs());
                        SubPrim->SetNumberField(TEXT("mode"), 4);
                        SubPrim->SetNumberField(TEXT("indices"), Builder.AddAccessorIndices(LayerBuckets[L]));
                        if (TerrainLayerMats->IsValidIndex(L) && (*TerrainLayerMats)[L] != INDEX_NONE)
                        {
                            SubPrim->SetNumberField(TEXT("material"), (*TerrainLayerMats)[L]);
                        }
                        PrimitivesJson.Add(MakeShared<FJsonValueObject>(SubPrim));
                        ++OutSummary.ExportedPrimitives;
                    }
                    continue;
                }

                // Standard primitive export
                TSharedRef<FJsonObject> PrimJson = MakeShared<FJsonObject>();
                PrimJson->SetObjectField(TEXT("attributes"), MakeAttribs());
                PrimJson->SetNumberField(TEXT("mode"), Prim.Mode == 4 ? 4 : Prim.Mode);

                if (Prim.Indices.Num() >= 3)
                {
                    TArray<uint32> FlippedIndices = Prim.Indices;
                    if (Prim.Mode == 4)
                    {
                        for (int32 i = 0; i + 2 < FlippedIndices.Num(); i += 3)
                        {
                            Swap(FlippedIndices[i + 1], FlippedIndices[i + 2]);
                        }
                    }
                    PrimJson->SetNumberField(TEXT("indices"), Builder.AddAccessorIndices(FlippedIndices));
                }

                if (const int32* GltfMatIdx = LocalMatIdToGltfMatIdx.Find(Prim.MaterialId))
                {
                    PrimJson->SetNumberField(TEXT("material"), *GltfMatIdx);
                }

                PrimitivesJson.Add(MakeShared<FJsonValueObject>(PrimJson));
                ++OutSummary.ExportedPrimitives;
            }

            if (PrimitivesJson.IsEmpty())
            {
                continue;
            }

            TSharedRef<FJsonObject> MeshObj = MakeShared<FJsonObject>();
            if (!Mesh.Name.IsEmpty())
            {
                MeshObj->SetStringField(TEXT("name"), Mesh.Name);
            }
            MeshObj->SetArrayField(TEXT("primitives"), PrimitivesJson);
            const int32 GltfMeshIdx = Builder.Meshes.Num();
            Builder.Meshes.Add(MakeShared<FJsonValueObject>(MeshObj));
            LocalMeshIdxToGltfMeshIdx.Add(Mesh.MeshIndex, GltfMeshIdx);
            ++OutSummary.ExportedMeshes;
        }

        if (LocalMeshIdxToGltfMeshIdx.IsEmpty())
        {
            continue;
        }

        // 3. Create scene nodes for this model
        TSharedRef<FJsonObject> ModelRootNode = MakeShared<FJsonObject>();
        const FString ModelName = !Record.Definition.Name.IsEmpty()
            ? Record.Definition.Name
            : Record.Definition.UUID.ToString(EGuidFormats::DigitsWithHyphensLower);
        ModelRootNode->SetStringField(TEXT("name"), ModelName);
        const int32 ModelRootIdx = Builder.Nodes.Num();
        Builder.Nodes.Add(MakeShared<FJsonValueObject>(ModelRootNode));
        Builder.RootNodeIndices.Add(MakeShared<FJsonValueNumber>(ModelRootIdx));

        TArray<TSharedPtr<FJsonValue>> ModelRootChildren;
        if (!Metadata.NodeTransforms.IsEmpty())
        {
            TMap<int32, int32> LocalNodeToGltfNode;
            TMap<int32, TArray<int32>> ChildrenByParent;

            for (const FGWorldNodeTransform& SrcNode : Metadata.NodeTransforms)
            {
                TSharedRef<FJsonObject> NodeObj = MakeShared<FJsonObject>();
                if (!SrcNode.Name.IsEmpty())
                {
                    NodeObj->SetStringField(TEXT("name"), SrcNode.Name);
                }

                const FVector T = ConvertTranslationUeToGltf(SrcNode.LocalTransform.GetLocation());
                if (!T.IsNearlyZero(1.0e-5))
                {
                    TArray<TSharedPtr<FJsonValue>> TArr;
                    TArr.Add(MakeShared<FJsonValueNumber>(T.X));
                    TArr.Add(MakeShared<FJsonValueNumber>(T.Y));
                    TArr.Add(MakeShared<FJsonValueNumber>(T.Z));
                    NodeObj->SetArrayField(TEXT("translation"), TArr);
                }

                const FQuat R = ConvertRotationUeToGltf(SrcNode.LocalTransform.GetRotation());
                if (!R.Equals(FQuat::Identity, 1.0e-5))
                {
                    TArray<TSharedPtr<FJsonValue>> RArr;
                    RArr.Add(MakeShared<FJsonValueNumber>(R.X));
                    RArr.Add(MakeShared<FJsonValueNumber>(R.Y));
                    RArr.Add(MakeShared<FJsonValueNumber>(R.Z));
                    RArr.Add(MakeShared<FJsonValueNumber>(R.W));
                    NodeObj->SetArrayField(TEXT("rotation"), RArr);
                }

                const FVector S = ConvertScaleUeToGltf(SrcNode.LocalTransform.GetScale3D());
                if (!S.Equals(FVector::OneVector, 1.0e-5))
                {
                    TArray<TSharedPtr<FJsonValue>> SArr;
                    SArr.Add(MakeShared<FJsonValueNumber>(S.X));
                    SArr.Add(MakeShared<FJsonValueNumber>(S.Y));
                    SArr.Add(MakeShared<FJsonValueNumber>(S.Z));
                    NodeObj->SetArrayField(TEXT("scale"), SArr);
                }

                if (const int32* GltfMeshIdx = LocalMeshIdxToGltfMeshIdx.Find(SrcNode.MeshIndex))
                {
                    NodeObj->SetNumberField(TEXT("mesh"), *GltfMeshIdx);
                }

                const int32 GltfNodeIdx = Builder.Nodes.Num();
                Builder.Nodes.Add(MakeShared<FJsonValueObject>(NodeObj));
                LocalNodeToGltfNode.Add(SrcNode.NodeIndex, GltfNodeIdx);
                ChildrenByParent.FindOrAdd(SrcNode.ParentIndex).Add(GltfNodeIdx);
            }

            for (const TPair<int32, TArray<int32>>& Pair : ChildrenByParent)
            {
                if (const int32* ParentGltfIdx = LocalNodeToGltfNode.Find(Pair.Key))
                {
                    TArray<TSharedPtr<FJsonValue>> ChildVals;
                    for (const int32 ChildIdx : Pair.Value)
                    {
                        ChildVals.Add(MakeShared<FJsonValueNumber>(ChildIdx));
                    }
                    Builder.Nodes[*ParentGltfIdx]->AsObject()->SetArrayField(TEXT("children"), ChildVals);
                }
                else
                {
                    for (const int32 ChildIdx : Pair.Value)
                    {
                        ModelRootChildren.Add(MakeShared<FJsonValueNumber>(ChildIdx));
                    }
                }
            }
        }
        else
        {
            for (const TPair<int32, int32>& Pair : LocalMeshIdxToGltfMeshIdx)
            {
                TSharedRef<FJsonObject> NodeObj = MakeShared<FJsonObject>();
                NodeObj->SetNumberField(TEXT("mesh"), Pair.Value);
                const int32 GltfNodeIdx = Builder.Nodes.Num();
                Builder.Nodes.Add(MakeShared<FJsonValueObject>(NodeObj));
                ModelRootChildren.Add(MakeShared<FJsonValueNumber>(GltfNodeIdx));
            }
        }

        if (!ModelRootChildren.IsEmpty())
        {
            ModelRootNode->SetArrayField(TEXT("children"), ModelRootChildren);
        }

        ++OutSummary.ExportedModels;
    }

    if (Builder.Meshes.IsEmpty())
    {
        OutError = TEXT("No compatible 3D meshes were found in this .v3d archive.");
        return false;
    }

    Builder.AlignBin4();

    // 4. Assemble root glTF 2.0 JSON
    TSharedRef<FJsonObject> RootJson = MakeShared<FJsonObject>();
    {
        TSharedRef<FJsonObject> AssetObj = MakeShared<FJsonObject>();
        AssetObj->SetStringField(TEXT("version"), TEXT("2.0"));
        AssetObj->SetStringField(TEXT("generator"), TEXT("V3DSimulator GLB Exporter"));
        RootJson->SetObjectField(TEXT("asset"), AssetObj);
    }

    if (Builder.bUsedUnlitExtension)
    {
        TArray<TSharedPtr<FJsonValue>> ExtUsed;
        ExtUsed.Add(MakeShared<FJsonValueString>(TEXT("KHR_materials_unlit")));
        RootJson->SetArrayField(TEXT("extensionsUsed"), ExtUsed);
    }

    RootJson->SetNumberField(TEXT("scene"), 0);
    {
        TSharedRef<FJsonObject> SceneObj = MakeShared<FJsonObject>();
        SceneObj->SetArrayField(TEXT("nodes"), Builder.RootNodeIndices);
        TArray<TSharedPtr<FJsonValue>> ScenesArr;
        ScenesArr.Add(MakeShared<FJsonValueObject>(SceneObj));
        RootJson->SetArrayField(TEXT("scenes"), ScenesArr);
    }

    RootJson->SetArrayField(TEXT("nodes"), Builder.Nodes);
    RootJson->SetArrayField(TEXT("meshes"), Builder.Meshes);
    if (!Builder.Materials.IsEmpty()) RootJson->SetArrayField(TEXT("materials"), Builder.Materials);
    if (!Builder.Textures.IsEmpty()) RootJson->SetArrayField(TEXT("textures"), Builder.Textures);
    if (!Builder.Images.IsEmpty()) RootJson->SetArrayField(TEXT("images"), Builder.Images);
    RootJson->SetArrayField(TEXT("accessors"), Builder.Accessors);
    RootJson->SetArrayField(TEXT("bufferViews"), Builder.BufferViews);
    {
        TSharedRef<FJsonObject> BufObj = MakeShared<FJsonObject>();
        BufObj->SetNumberField(TEXT("byteLength"), Builder.BinBuffer.Num());
        TArray<TSharedPtr<FJsonValue>> BufsArr;
        BufsArr.Add(MakeShared<FJsonValueObject>(BufObj));
        RootJson->SetArrayField(TEXT("buffers"), BufsArr);
    }

    FString JsonStr;
    const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
        TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&JsonStr);
    if (!FJsonSerializer::Serialize(RootJson, Writer))
    {
        OutError = TEXT("Failed to serialize glTF JSON header.");
        return false;
    }

    FTCHARToUTF8 JsonUtf8(*JsonStr);
    TArray<uint8> JsonBytes;
    JsonBytes.Append(reinterpret_cast<const uint8*>(JsonUtf8.Get()), JsonUtf8.Length());
    while ((JsonBytes.Num() & 3) != 0)
    {
        JsonBytes.Add(0x20); // JSON chunk requires ASCII space padding
    }

    const uint32 JsonChunkLen = static_cast<uint32>(JsonBytes.Num());
    const uint32 BinChunkLen = static_cast<uint32>(Builder.BinBuffer.Num());
    const uint32 TotalLen = 12u + 8u + JsonChunkLen + (BinChunkLen > 0u ? (8u + BinChunkLen) : 0u);

    TArray<uint8> GlbBytes;
    GlbBytes.Reserve(TotalLen);
    auto AppendU32 = [&GlbBytes](const uint32 Value)
    {
        GlbBytes.Add(static_cast<uint8>(Value & 0xFFu));
        GlbBytes.Add(static_cast<uint8>((Value >> 8) & 0xFFu));
        GlbBytes.Add(static_cast<uint8>((Value >> 16) & 0xFFu));
        GlbBytes.Add(static_cast<uint8>((Value >> 24) & 0xFFu));
    };

    AppendU32(GlbMagic);
    AppendU32(GlbVersion);
    AppendU32(TotalLen);

    AppendU32(JsonChunkLen);
    AppendU32(ChunkTypeJson);
    GlbBytes.Append(JsonBytes);

    if (BinChunkLen > 0u)
    {
        AppendU32(BinChunkLen);
        AppendU32(ChunkTypeBin);
        GlbBytes.Append(Builder.BinBuffer);
    }

    IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
    const FString OutDir = FPaths::GetPath(OutputGlbPath);
    if (!OutDir.IsEmpty())
    {
        PlatformFile.CreateDirectoryTree(*OutDir);
    }

    if (!FFileHelper::SaveArrayToFile(GlbBytes, *OutputGlbPath))
    {
        OutError = FString::Printf(TEXT("Failed to write GLB file: %s"), *OutputGlbPath);
        return false;
    }

    OutSummary.OutputBytes = GlbBytes.Num();
    return true;
}
