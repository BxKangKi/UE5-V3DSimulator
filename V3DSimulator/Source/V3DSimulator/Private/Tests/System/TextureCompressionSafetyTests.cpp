// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#include "System/V3DTextureCompression.h"
#include "System/V3DTextureByteLayout.h"
#include "Misc/AutomationTest.h"
#include "PixelFormat.h"

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DTextureLayoutBoundsTest,
    "V3DSimulator.Format.TextureLayoutBounds",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FV3DTextureLayoutBoundsTest::RunTest(const FString& Parameters)
{
    (void)Parameters;
    V3DTextureByteLayout::FLayout Layout;
    TestTrue(TEXT("Partial BC blocks preserve small array mips"),
        V3DTextureByteLayout::TryMake(3, 5, 4, 16, Layout));
    TestEqual(TEXT("RGBA byte count includes all slices"), Layout.RGBABytes, int32(240));
    TestEqual(TEXT("Block byte count rounds both extents"), Layout.BlockBytes, int32(128));
    TestFalse(TEXT("Hostile extents cannot overflow into an allocation"),
        V3DTextureByteLayout::TryMake(MAX_int32, MAX_int32, MAX_int32, 16, Layout));
    TestEqual(TEXT("Rejected layout cannot expose stale offsets"), Layout.RGBABytes, int32(0));
    TestFalse(TEXT("BC data fitting in int32 cannot expand past the RGBA limit"),
        V3DTextureByteLayout::TryMake(32768, 32768, 1, 8, Layout));
    TestFalse(TEXT("Tiny array mips must also fit padded block bytes"),
        V3DTextureByteLayout::TryMake(1, 1, MAX_int32 / 4, 16, Layout));
    TestFalse(TEXT("Zero extent is invalid"), V3DTextureByteLayout::TryMake(0, 4, 1, 8, Layout));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DTextureDecodeAtomicityTest,
    "V3DSimulator.Format.TextureDecodeRejectsWithoutMutation",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FV3DTextureDecodeAtomicityTest::RunTest(const FString& Parameters)
{
    (void)Parameters;
    FGWorldBakedTexture Texture;
    Texture.SizeX = Texture.SizeY = 4;
    Texture.NumLayers = 1;
    Texture.PixelFormat = PF_DXT1;
    auto& Top = Texture.Mips.AddDefaulted_GetRef();
    Top.SizeX = Top.SizeY = 4;
    Top.SizeZ = 1;
    // BC1: opaque RGB565 red followed by black, all indices selecting red.
    Top.Bytes = { 0x00, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
    const TArray<uint8> OriginalTop = Top.Bytes;
    auto& Tail = Texture.Mips.AddDefaulted_GetRef();
    Tail.SizeX = Tail.SizeY = 2;
    Tail.SizeZ = 1;
    Tail.Bytes.Init(0, 7); // BC1 still needs a full 8-byte block for a 2x2 mip.

    TestFalse(TEXT("Malformed later mip rejects the entire conversion"),
        V3DTextureCompression::DecompressToBGRA(Texture));
    TestTrue(TEXT("Earlier mip payload stays compressed on failure"), Texture.Mips[0].Bytes == OriginalTop);
    TestEqual(TEXT("Pixel-format metadata stays unchanged on failure"), Texture.PixelFormat, int32(PF_DXT1));

    Texture.Mips[1].Bytes.Init(0, 8);
    TestTrue(TEXT("Valid chain decodes"), V3DTextureCompression::DecompressToBGRA(Texture));
    TestEqual(TEXT("Decoded top mip has 16 BGRA pixels"), Texture.Mips[0].Bytes.Num(), 64);
    TestEqual(TEXT("Decoded partial block has only four BGRA pixels"), Texture.Mips[1].Bytes.Num(), 16);
    for (int32 Pixel = 0; Pixel < 16; ++Pixel)
    {
        const uint8* BGRA = Texture.Mips[0].Bytes.GetData() + Pixel * 4;
        TestTrue(TEXT("BC1 reference red is decoded exactly"),
            BGRA[0] == 0 && BGRA[1] == 0 && BGRA[2] == 255 && BGRA[3] == 255);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DTextureCompressionArrayTest,
    "V3DSimulator.Format.TextureCompressionArrayRoundtrip",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FV3DTextureCompressionArrayTest::RunTest(const FString& Parameters)
{
    (void)Parameters;
    FGWorldBakedModel Model;
    for (int32 Index = 0; Index < 3; ++Index)
    {
        auto& Texture = Model.Textures.AddDefaulted_GetRef();
        Texture.SizeX = Texture.SizeY = 4;
        Texture.NumLayers = 2;
        Texture.bTextureArray = true;
        Texture.PixelFormat = PF_B8G8R8A8;
        auto& Mip = Texture.Mips.AddDefaulted_GetRef();
        Mip.SizeX = Mip.SizeY = 4;
        Mip.SizeZ = 2;
        Mip.Bytes.Init(255, 4 * 4 * 2 * 4);
    }
    V3DTextureCompression::CompressModelTextures(Model);
    TestTrue(TEXT("Sequential texture jobs produce identical deterministic blocks"),
        Model.Textures[0].Mips[0].Bytes == Model.Textures[2].Mips[0].Bytes);
    for (auto& Texture : Model.Textures)
    {
        TestEqual(TEXT("Opaque textures use BC1"), Texture.PixelFormat, int32(PF_DXT1));
        TestEqual(TEXT("Each array slice has its own block"), Texture.Mips[0].Bytes.Num(), 16);
        TestEqual(TEXT("Mobile alternate mip is retained"), Texture.AltMips.Num(), 1);
        TestTrue(TEXT("Compressed array decodes"), V3DTextureCompression::DecompressToBGRA(Texture));
        TestEqual(TEXT("Array byte count survives roundtrip"), Texture.Mips[0].Bytes.Num(), 128);
        for (uint8 Byte : Texture.Mips[0].Bytes)
            if (Byte != 255) { AddError(TEXT("Solid white array roundtrip changed a byte")); return false; }
    }
    return true;
}
#endif
