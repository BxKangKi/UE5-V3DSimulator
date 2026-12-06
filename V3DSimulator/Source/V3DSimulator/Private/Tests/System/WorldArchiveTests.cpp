/**
 * @file WorldArchiveTests.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "System/EntityArchive.h"
#include "System/GameManagerSubSystem.h"
#include "System/WorldArchive.h"
#include <atomic>
#include "Format/v3d.h"
#include "System/WorldBakedModelAsset.h"
#include "System/WorldBakedTexture.h"
#include "System/WorldObjectStreamingSubsystem.h"
#include "Simulator/ModelDefinitionJson.h"
#include "Simulator/RuntimeModelResolver.h"

#include "Engine/StaticMesh.h"
#include "RenderingThread.h"
#include "Misc/App.h"
#include "UObject/StrongObjectPtr.h"
#include "StaticMeshResources.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Compression.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "PixelFormat.h"
#include "UObject/UObjectGlobals.h"

#if WITH_DEV_AUTOMATION_TESTS
namespace WorldArchiveTestsPrivate
{
    void AppendU16(TArray<uint8>& Bytes, const uint16 Value)
    {
        Bytes.Add(static_cast<uint8>(Value));
        Bytes.Add(static_cast<uint8>(Value >> 8u));
    }

    void AppendU32(TArray<uint8>& Bytes, const uint32 Value)
    {
        Bytes.Add(static_cast<uint8>(Value));
        Bytes.Add(static_cast<uint8>(Value >> 8u));
        Bytes.Add(static_cast<uint8>(Value >> 16u));
        Bytes.Add(static_cast<uint8>(Value >> 24u));
    }

    /** Creates the smallest useful GLB 2.0: one JSON chunk and no binary payload. */
    TArray<uint8> MakeMinimalGlb()
    {
        const ANSICHAR Json[] =
            "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{\"name\":\"Root\"}]}";
        TArray<uint8> JsonBytes;
        JsonBytes.Append(reinterpret_cast<const uint8*>(Json), UE_ARRAY_COUNT(Json) - 1);
        while ((JsonBytes.Num() & 3) != 0) JsonBytes.Add(static_cast<uint8>(' '));

        TArray<uint8> Bytes;
        AppendU32(Bytes, 0x46546C67u); // glTF
        AppendU32(Bytes, 2u);
        AppendU32(Bytes, static_cast<uint32>(20 + JsonBytes.Num()));
        AppendU32(Bytes, static_cast<uint32>(JsonBytes.Num()));
        AppendU32(Bytes, 0x4E4F534Au); // JSON
        Bytes.Append(JsonBytes);
        return Bytes;
    }

    /** Small mono 16-bit PCM RIFF/WAVE used to verify Sound archive members. */
    TArray<uint8> MakeMinimalPcmWav()
    {
        constexpr uint16 Channels = 1;
        constexpr uint32 SampleRate = 8000;
        constexpr uint16 BitsPerSample = 16;
        const int16 Samples[] = {0, 1000, -1000, 0};
        const uint32 DataBytes = sizeof(Samples);

        TArray<uint8> Bytes;
        Bytes.Append(reinterpret_cast<const uint8*>("RIFF"), 4);
        AppendU32(Bytes, 36u + DataBytes);
        Bytes.Append(reinterpret_cast<const uint8*>("WAVE"), 4);
        Bytes.Append(reinterpret_cast<const uint8*>("fmt "), 4);
        AppendU32(Bytes, 16u);
        AppendU16(Bytes, 1u); // PCM
        AppendU16(Bytes, Channels);
        AppendU32(Bytes, SampleRate);
        AppendU32(Bytes, SampleRate * Channels * (BitsPerSample / 8u));
        AppendU16(Bytes, Channels * (BitsPerSample / 8u));
        AppendU16(Bytes, BitsPerSample);
        Bytes.Append(reinterpret_cast<const uint8*>("data"), 4);
        AppendU32(Bytes, DataBytes);
        Bytes.Append(reinterpret_cast<const uint8*>(Samples), DataBytes);
        return Bytes;
    }

    FString MakeTestRoot(const TCHAR* Prefix)
    {
        return FPaths::Combine(
            FPaths::ProjectSavedDir(),
            TEXT("Automation"),
            FString::Printf(TEXT("%s-%s"), Prefix,
                *FGuid::NewGuid().ToString(EGuidFormats::Digits)));
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldFolderNameValidationTest,
    "V3DSimulator.World.WorldFolderNameValidation",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWorldFolderNameValidationTest::RunTest(const FString& Parameters)
{
    (void)Parameters;
    FString Normalized;

    // The transport accepts an opaque child-folder key and normalizes only surrounding whitespace.
    TestTrue(TEXT("Valid direct world key is accepted"),
        UGameManagerSubSystem::TryNormalizeWorldFolderName(
            TEXT("  DemoWorld  "), Normalized, false));
    TestEqual(TEXT("World key whitespace is normalized"),
        Normalized, FString(TEXT("DemoWorld")));

    // Exercise every path-escape class independently so future travel/reflection edits cannot
    // accidentally weaken the common validator used by URL and replicated world names.
    TestFalse(TEXT("Parent traversal is rejected"),
        UGameManagerSubSystem::TryNormalizeWorldFolderName(
            TEXT("../Outside"), Normalized, false));
    TestFalse(TEXT("Nested forward-slash path is rejected"),
        UGameManagerSubSystem::TryNormalizeWorldFolderName(
            TEXT("Nested/World"), Normalized, false));
    TestFalse(TEXT("Nested backslash path is rejected"),
        UGameManagerSubSystem::TryNormalizeWorldFolderName(
            TEXT("Nested\\World"), Normalized, false));
    TestFalse(TEXT("Empty key is rejected"),
        UGameManagerSubSystem::TryNormalizeWorldFolderName(
            FString(), Normalized, false));

    // Current persisted entity rows use fixed toolbar wire values; keep the serialization contract explicit.
    TestEqual(TEXT("Static toolbar wire value"),
        static_cast<uint8>(EToolbarItemKind::Static), static_cast<uint8>(2));
    TestEqual(TEXT("Weapon toolbar wire value"),
        static_cast<uint8>(EToolbarItemKind::Weapon), static_cast<uint8>(3));
    TestEqual(TEXT("Vehicle toolbar wire value"),
        static_cast<uint8>(EToolbarItemKind::Vehicle), static_cast<uint8>(4));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecursiveWorldSourceDiscoveryTest,
    "V3DSimulator.Streaming.RecursiveWorldSourceDiscovery",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRecursiveWorldSourceDiscoveryTest::RunTest(const FString& Parameters)
{
    (void)Parameters;
    using namespace WorldArchiveTestsPrivate;
    const FString Root = MakeTestRoot(TEXT("RecursiveSources"));
    ON_SCOPE_EXIT
    {
        IFileManager::Get().DeleteDirectory(*Root, false, true);
    };

    const FString ProjectRoot = FPaths::Combine(Root, TEXT("Project"));
    const FString NestedA = FPaths::Combine(ProjectRoot, TEXT("model"), TEXT("city"));
    const FString NestedB = FPaths::Combine(ProjectRoot, TEXT("props"), TEXT("vehicles"), TEXT("land"));
    TestTrue(TEXT("Create first recursive source directory"),
        IFileManager::Get().MakeDirectory(*NestedA, true));
    TestTrue(TEXT("Create second recursive source directory"),
        IFileManager::Get().MakeDirectory(*NestedB, true));

    const TArray<uint8> MinimalGlb = MakeMinimalGlb();
    const FString DirectGlb = FPaths::Combine(ProjectRoot, TEXT("direct.glb"));
    const FString UpperGlb = FPaths::Combine(NestedA, TEXT("upper.GLB"));
    const FString MixedGlb = FPaths::Combine(NestedB, TEXT("mixed.GlB"));
    TestTrue(TEXT("Write direct GLB"), FFileHelper::SaveArrayToFile(MinimalGlb, *DirectGlb));
    TestTrue(TEXT("Write upper-case nested GLB"), FFileHelper::SaveArrayToFile(MinimalGlb, *UpperGlb));
    TestTrue(TEXT("Write mixed-case deeply nested GLB"), FFileHelper::SaveArrayToFile(MinimalGlb, *MixedGlb));
    TestTrue(TEXT("Write an unrelated file"), FFileHelper::SaveStringToFile(
        TEXT("not a model"), *FPaths::Combine(NestedB, TEXT("ignore.txt"))));

    // ModelType may be omitted; the current schema normalizes an untyped GLB to Static.
    const FGuid DirectUUID = FGuid::NewGuid();
    const FString DirectJson = FPaths::ChangeExtension(DirectGlb, TEXT("json"));
    const FString UntypedDefinition = FString::Printf(
        TEXT("{\"UUID\":\"%s\",\"Name\":\"direct\",\"DisplayName\":\"Direct\"}"),
        *DirectUUID.ToString(EGuidFormats::DigitsWithHyphensLower));
    TestTrue(TEXT("Write existing untyped definition"),
        FFileHelper::SaveStringToFile(UntypedDefinition, *DirectJson));

    TArray<FString> CreatedJsonFiles;
    TArray<FString> DiscoveredGlbFiles;
    TestTrue(TEXT("Recursively discover every GLB and create missing definitions"),
        ModelDefinitionJson::EnsureDefinitions(
            ProjectRoot, EV3DSimulatorProjectType::World, &CreatedJsonFiles, &DiscoveredGlbFiles));
    TestEqual(TEXT("Every extension/case/depth is discovered"), DiscoveredGlbFiles.Num(), 3);
    TestEqual(TEXT("Only missing sibling definitions are generated"), CreatedJsonFiles.Num(), 2);
    TestTrue(TEXT("Upper-case GLB gets a sibling JSON"),
        IFileManager::Get().FileExists(*FPaths::ChangeExtension(UpperGlb, TEXT("json"))));
    TestTrue(TEXT("Mixed-case GLB gets a sibling JSON"),
        IFileManager::Get().FileExists(*FPaths::ChangeExtension(MixedGlb, TEXT("json"))));

    FModelDefinition ParsedDefinition;
    FString ParseError;
    FString CanonicalJson;
    TestTrue(TEXT("Untyped Model definition remains buildable"),
        ModelDefinitionJson::LoadDefinition(
            DirectJson, DirectGlb, ParsedDefinition, ParseError, &CanonicalJson));
    TestEqual(TEXT("Portable build resolution default"), ParsedDefinition.BuildTextureResolution, 1024);
    TestEqual(TEXT("Portable terrain resolution default"), ParsedDefinition.BuildTerrainTextureResolution, 1024);
    TestTrue(TEXT("Untyped definition defaults AssetType to Model"),
        ParsedDefinition.AssetType == EAssetDefinitionType::Model);
    TestTrue(TEXT("Untyped definition normalizes to Static"),
        ParsedDefinition.ModelType == EModelDefinitionType::Static);
    TestTrue(TEXT("Archive snapshot contains canonical AssetType"),
        CanonicalJson.Contains(TEXT("\"AssetType\":\"Model\"")));
    TestTrue(TEXT("Archive snapshot contains normalized Static type"),
        CanonicalJson.Contains(TEXT("\"ModelType\":\"Static\"")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DReferenceSchemeTest,
    "V3DSimulator.Streaming.V3DReferenceScheme",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FV3DReferenceSchemeTest::RunTest(const FString&)
{
    FGuid UUID;
    FGuid::Parse(TEXT("ed3f9cfd-42a8-fd21-45fe-ddb4f2ea8af7"), UUID);
    const FString Model = FGWorldArchive::MakeModelReference(UUID);
    const FString Sound = FGWorldArchive::MakeSoundReference(UUID);
    TestEqual(TEXT("Canonical model URI uses v3d"), Model,
        FString(TEXT("v3d://model/ed3f9cfd-42a8-fd21-45fe-ddb4f2ea8af7")));
    TestEqual(TEXT("Canonical sound URI uses v3d"), Sound,
        FString(TEXT("v3d://sound/ed3f9cfd-42a8-fd21-45fe-ddb4f2ea8af7")));
    FGuid Parsed;
    TestTrue(TEXT("Model UUID round trips"), FGWorldArchive::ParseModelReference(Model, Parsed) && Parsed == UUID);
    TestTrue(TEXT("Sound UUID round trips"), FGWorldArchive::ParseSoundReference(Sound, Parsed) && Parsed == UUID);
    TestFalse(TEXT("Sound URI is not a model selector"), FGWorldArchive::ParseModelReference(Sound, Parsed));
    TestFalse(TEXT("Model URI is not a sound selector"), FGWorldArchive::ParseSoundReference(Model, Parsed));
    // Old URI strings are deliberately unsupported; there is no compatibility alias.
    TestFalse(TEXT("Old model scheme is rejected"), FGWorldArchive::ParseModelReference(
        Model.Replace(TEXT("v3d://"), TEXT("gworld://")), Parsed));
    TestFalse(TEXT("Old sound scheme is rejected"), FGWorldArchive::ParseSoundReference(
        Sound.Replace(TEXT("v3d://"), TEXT("gworld://")), Parsed));
    TestFalse(TEXT("A filename is not accepted as an internal model selector"),
        FGWorldArchive::ParseModelReference(TEXT("example.v3d"), Parsed));
    TestFalse(TEXT("Zero UUID is rejected"),
        FGWorldArchive::ParseModelReference(TEXT("v3d://model/00000000-0000-0000-0000-000000000000"), Parsed));
    TestFalse(TEXT("Fragments are not silently included in model identity"),
        FGWorldArchive::ParseModelReference(Model + TEXT("#definition"), Parsed));
    TestTrue(TEXT("Invalid UUID produces no reference"), FGWorldArchive::MakeModelReference(FGuid()).IsEmpty());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGWorldArchiveRoundTripTest,
    "V3DSimulator.Streaming.V3dRoundTrip",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGWorldArchiveRoundTripTest::RunTest(const FString& Parameters)
{
    (void)Parameters;
    using namespace WorldArchiveTestsPrivate;
    const FString Sandbox = MakeTestRoot(TEXT("V3D"));
    const FString Root = FPaths::Combine(Sandbox, TEXT("Worlds"), TEXT("TestWorld"));
    ON_SCOPE_EXIT
    {
        IFileManager::Get().DeleteDirectory(*Sandbox, false, true);
    };

    const FString ModelDirectory = FPaths::Combine(
        Sandbox, TEXT("Projects"), TEXT("TestWorld"), TEXT("assets"), TEXT("model"));
    TestTrue(TEXT("Create model source directory"),
        IFileManager::Get().MakeDirectory(*ModelDirectory, true));
    const FString GlbPath = FPaths::Combine(ModelDirectory, TEXT("minimal.glb"));
    const TArray<uint8> OriginalGlb = MakeMinimalGlb();
    TestTrue(TEXT("Write minimal source GLB"),
        FFileHelper::SaveArrayToFile(OriginalGlb, *GlbPath));

    FGWorldBuildModel Model;
    Model.Definition.UUID = FGuid::NewGuid();
    Model.Definition.Name = TEXT("Minimal");
    Model.Definition.DisplayName = TEXT("Minimal Test Model");
    Model.Definition.GlbPath = GlbPath;
    Model.Definition.JsonPath = FPaths::ChangeExtension(GlbPath, TEXT("json"));
    Model.Definition.ModelType = EModelDefinitionType::Dynamic;
    Model.Definition.DynamicType = EModelDynamicType::Prop;
    Model.DefinitionJson = FString::Printf(
        TEXT("{\"UUID\":\"%s\",\"Name\":\"Minimal\",\"DisplayName\":\"Minimal Test Model\",\"ModelType\":\"Dynamic\",\"DynamicType\":\"Prop\"}"),
        *Model.Definition.UUID.ToString(EGuidFormats::DigitsWithHyphensLower));
    Model.Metadata.SourceNodeCount = 1;
    Model.Metadata.SourceMeshCount = 2;
    Model.Metadata.SourceMaterialCount = 2;
    Model.Metadata.SourceTextureCount = 2;

    FModelMeshData& SceneMesh = Model.Metadata.SceneData.MeshMap.Add(FName(TEXT("Triangle")));
    SceneMesh.LOD0 = 0;
    SceneMesh.Size = FVector(100.0, 100.0, 0.0);
    SceneMesh.Extent = SceneMesh.Size * 0.5;
    FModelNodeData& SceneNode = Model.Metadata.SceneData.NodeMap.Add(FName(TEXT("Root")));
    SceneNode.MeshName = FName(TEXT("Triangle"));
    SceneNode.Transform = FTransform(
        FQuat(FVector::UpVector, 0.125).GetNormalized(),
        FVector(10.0, 20.0, 30.0),
        FVector::OneVector);
    SceneNode.CoarseChunk = FIntVector::ZeroValue;
    SceneNode.FineChunk = FIntVector::ZeroValue;
    SceneNode.bAlwaysLoaded = false;

    FGWorldNodeTransform& RootNode = Model.Metadata.NodeTransforms.AddDefaulted_GetRef();
    RootNode.NodeIndex = 0;
    RootNode.Name = TEXT("Root");
    RootNode.MeshIndex = 0;
    RootNode.LocalTransform = FTransform(
        FQuat(FVector::UpVector, 0.125).GetNormalized(),
        FVector(10.0, 20.0, 30.0),
        FVector::OneVector);
    Model.SourceFileSize = IFileManager::Get().FileSize(*GlbPath);
    Model.SourceTimestamp = IFileManager::Get().GetTimeStamp(*GlbPath);

    // Feed the archive writer the same decoded, Unreal-coordinate data produced by the build-time
    // glTFRuntime capture pass. The source GLB is only an identity stamp from this point onward.
    FGWorldBakedMesh& BakedMesh = Model.BakedData.Meshes.AddDefaulted_GetRef();
    BakedMesh.MeshIndex = 0;
    BakedMesh.Name = TEXT("Triangle");
    FGWorldBakedPrimitive& Primitive = BakedMesh.Primitives.AddDefaulted_GetRef();
    Primitive.Positions = {
        FVector3f(0.0f, 0.0f, 0.0f),
        FVector3f(100.0f, 0.0f, 0.0f),
        FVector3f(0.0f, 100.0f, 0.0f)};
    Primitive.Indices = {0u, 1u, 2u};
    Primitive.bHasIndices = true;
    Primitive.bHasMaterial = true;
    Primitive.MaterialId = 0;
    Primitive.MaterialName = TEXT("TestMaterial");

    // A second unrequested mesh with distinct dependencies proves that a bundle read does not
    // materialize every model member merely because they share one .v3d container.
    FGWorldBakedMesh SecondMesh = BakedMesh;
    SecondMesh.MeshIndex = 1;
    SecondMesh.Name = TEXT("UnrequestedTriangle");
    SecondMesh.Primitives[0].MaterialId = 1;
    SecondMesh.Primitives[0].MaterialName = TEXT("UnrequestedMaterial");
    Model.BakedData.Meshes.Add(MoveTemp(SecondMesh));

    FGWorldBakedMaterial& BakedMaterial = Model.BakedData.Materials.AddDefaulted_GetRef();
    BakedMaterial.MaterialId = 0;
    BakedMaterial.Name = TEXT("TestMaterial");
    BakedMaterial.BaseMaterialPath = TEXT("/Engine/EngineMaterials/DefaultMaterial.DefaultMaterial");
    FGWorldBakedTextureParameter& TextureParameter = BakedMaterial.Textures.AddDefaulted_GetRef();
    TextureParameter.Name = TEXT("BaseColorTexture");
    TextureParameter.TextureId = 0;

    FGWorldBakedMaterial SecondMaterial = BakedMaterial;
    SecondMaterial.MaterialId = 1;
    SecondMaterial.Name = TEXT("UnrequestedMaterial");
    SecondMaterial.Textures[0].TextureId = 1;
    Model.BakedData.Materials.Add(MoveTemp(SecondMaterial));

    FGWorldBakedTexture& BakedTexture = Model.BakedData.Textures.AddDefaulted_GetRef();
    BakedTexture.TextureId = 0;
    BakedTexture.Name = TEXT("WhitePixel");
    BakedTexture.SizeX = 1;
    BakedTexture.SizeY = 1;
    BakedTexture.PixelFormat = PF_B8G8R8A8;
    FGWorldBakedTextureMip& BakedMip = BakedTexture.Mips.AddDefaulted_GetRef();
    BakedMip.SizeX = 1;
    BakedMip.SizeY = 1;
    BakedMip.Bytes = {255u, 255u, 255u, 255u};

    FGWorldBakedTexture SecondTexture = BakedTexture;
    SecondTexture.TextureId = 1;
    SecondTexture.Name = TEXT("UnrequestedPixel");
    // Identical pixels still require distinct TEXR members with their original slot IDs and names.
    Model.BakedData.Textures.Add(MoveTemp(SecondTexture));

    const FString SoundDirectory = FPaths::Combine(
        Sandbox, TEXT("Projects"), TEXT("TestWorld"), TEXT("assets"), TEXT("audio"));
    TestTrue(TEXT("Create sound source directory"),
        IFileManager::Get().MakeDirectory(*SoundDirectory, true));
    const FString WavPath = FPaths::Combine(SoundDirectory, TEXT("beep.wav"));
    const TArray<uint8> SourceWave = MakeMinimalPcmWav();
    TestTrue(TEXT("Write paired Sound WAV"), FFileHelper::SaveArrayToFile(SourceWave, *WavPath));

    FGWorldBuildSound Sound;
    Sound.Definition.AssetType = EAssetDefinitionType::Sound;
    Sound.Definition.UUID = FGuid::NewGuid();
    Sound.Definition.Name = TEXT("beep");
    Sound.Definition.DisplayName = TEXT("Beep");
    Sound.Definition.WavPath = WavPath;
    Sound.Definition.JsonPath = FPaths::ChangeExtension(WavPath, TEXT("json"));
    Sound.DefinitionJson = FString::Printf(
        TEXT("{\"AssetType\":\"Sound\",\"UUID\":\"%s\",\"Name\":\"beep\",\"DisplayName\":\"Beep\"}"),
        *Sound.Definition.UUID.ToString(EGuidFormats::DigitsWithHyphensLower));
    Sound.SourceFileSize = IFileManager::Get().FileSize(*WavPath);
    Sound.SourceTimestamp = IFileManager::Get().GetTimeStamp(*WavPath);

    TArray<FGWorldBuildModel> Models;
    Models.Add(Model);
    TArray<FGWorldBuildSound> Sounds;
    Sounds.Add(Sound);
    FString ArchivePath;
    FString Error;
    const FString WorldConfigJson = TEXT("{\"WorldName\":\"Archive Test World\"}");
    TestTrue(TEXT("Build immutable archive"),
        FGWorldArchive::BuildBlocking(
            Root, Models, Sounds, ArchivePath, Error, TFunction<bool()>(), WorldConfigJson));
    TestTrue(TEXT("Archive was published"), IFileManager::Get().FileExists(*ArchivePath));

    // This independent reader uses only the public header and proves that an external program
    // can consume bytes written by the Unreal adapter, including the scene metadata and both texture members.
    TArray<uint8> PortableFixture;
    if (!TestTrue(TEXT("Read portable fixture"), FFileHelper::LoadFileToArray(PortableFixture, *ArchivePath))) return false;
    TestTrue(TEXT("Archive begins with the public V3D signature"),
        PortableFixture.Num() >= int32(v3dx::archive_magic_bytes)
        && FMemory::Memcmp(PortableFixture.GetData(), v3dx::archive_magic.data(), v3dx::archive_magic_bytes) == 0);
    v3dx::archive_reader PortableReader;
    std::string PortableError;
    const auto PortableRead = [&PortableFixture](uint64 Offset, uint8* Destination, size_t Count)
    {
        if (Offset > static_cast<uint64>(PortableFixture.Num())
            || Count > static_cast<uint64>(PortableFixture.Num()) - Offset) return false;
        if (Count) FMemory::Memcpy(Destination, PortableFixture.GetData() + Offset, Count);
        return true;
    };
    if (!TestTrue(TEXT("Standalone V3D API opens Unreal output"),
        PortableReader.open(PortableRead, PortableFixture.Num(), PortableError))) return false;
    TestEqual(TEXT("Public format revision matches writer"), static_cast<uint64>(PortableReader.header().revision), static_cast<uint64>(v3d::archive_revision));
    if (!TestEqual(TEXT("Portable directory contains model"), static_cast<int32>(PortableReader.directory().models.size()), 1)) return false;
    v3d::manifest PortableManifest;
    if (!TestTrue(TEXT("Portable reader validates all child ranges"),
        PortableReader.read_manifest(PortableReader.directory().models[0], PortableManifest, PortableError))) return false;
    if (!TestEqual(TEXT("Portable directory contains sound"), int32(PortableReader.directory().sounds.size()), 1)) return false;
    std::string PortableSound;
    TestTrue(TEXT("Portable JSON decoder reads sound definition"),
        PortableReader.read_json(PortableReader.directory().sounds[0].definition_range, PortableSound, PortableError));
    v3d::model_metadata PortableMetadata;
    TestTrue(TEXT("Standalone API reads stored metadata without a decompressor"), PortableReader.read_metadata(
        PortableReader.directory().models[0], PortableMetadata, PortableError));
    TestEqual(TEXT("Portable node transform count"), static_cast<int32>(PortableMetadata.nodes.size()), 1);
    TestEqual(TEXT("Portable instance count"), static_cast<int32>(PortableMetadata.instances.size()), 1);
    const auto PortableMesh = PortableMetadata.meshes.find("Triangle");
    TestTrue(TEXT("Portable mesh dimensions are exposed"), PortableMesh != PortableMetadata.meshes.end()
        && PortableMesh->second.size.x == 100.0 && PortableMesh->second.size.y == 100.0);

    TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> Reader =
        FGWorldArchiveReader::Open(ArchivePath, Error);
    TestTrue(TEXT("Open archive directory"), Reader.IsValid());
    if (!Reader.IsValid()) return false;
    TestEqual(TEXT("Directory model count"), Reader->Num(), 1);
    TArray<FGWorldSoundRecord> SoundRecords;
    Reader->GetSoundRecords(SoundRecords);
    TestEqual(TEXT("Directory sound count"), SoundRecords.Num(), 1);
    FString SoundJson;
    TestTrue(TEXT("Range-read Sound definition"),
        Reader->ReadSoundDefinition(Sound.Definition.UUID, SoundJson, Error));
    TestEqual(TEXT("Sound definition JSON round-trips"), SoundJson, Sound.DefinitionJson);
    TArray<uint8> ArchivedWave;
    TestTrue(TEXT("Range-read Sound WAV"),
        Reader->ReadSoundWave(Sound.Definition.UUID, ArchivedWave, Error));
    TestTrue(TEXT("Sound WAV bytes round-trip"), ArchivedWave == SourceWave);
    FString EmbeddedConfig;
    TestTrue(TEXT("Range-read embedded project.json"),
        Reader->ReadWorldConfig(EmbeddedConfig, Error));
    TestEqual(TEXT("Embedded project.json round-trips"), EmbeddedConfig, WorldConfigJson);

    TMap<FString, FString> Bones;
    FString DefinitionJson;
    TestTrue(TEXT("Range-read model definition"), Reader->ReadModelDefinition(
        Model.Definition.UUID, Bones, DefinitionJson, Error));
    TestEqual(TEXT("Definition JSON round-trips"), DefinitionJson, Model.DefinitionJson);

    FGWorldModelMetadata Metadata;
    TestTrue(TEXT("Range-read model metadata"), Reader->ReadModelMetadata(
        Model.Definition.UUID, Metadata, Error));
    TestEqual(TEXT("Complete source-node count round-trips"), Metadata.SourceNodeCount, 1);
    TestEqual(TEXT("Complete node-transform row count"), Metadata.NodeTransforms.Num(), 1);
    TestEqual(TEXT("Static placement row count"), Metadata.SceneData.NodeMap.Num(), 1);
    if (const FModelNodeData* LoadedNode = Metadata.SceneData.NodeMap.Find(FName(TEXT("Root"))))
    {
        TestTrue(TEXT("8192 m coarse chunk round-trips"),
            LoadedNode->CoarseChunk == FIntVector::ZeroValue);
        TestTrue(TEXT("512 m fine chunk round-trips"),
            LoadedNode->FineChunk == FIntVector::ZeroValue);
        TestFalse(TEXT("Small mesh remains distance-streamed"), LoadedNode->bAlwaysLoaded);
    }
    if (Metadata.NodeTransforms.Num() == 1)
    {
        TestEqual(TEXT("Complete node index"), Metadata.NodeTransforms[0].NodeIndex, 0);
        TestEqual(TEXT("Complete node name"), Metadata.NodeTransforms[0].Name, FString(TEXT("Root")));
        TestTrue(TEXT("Complete node local transform"),
            Metadata.NodeTransforms[0].LocalTransform.Equals(RootNode.LocalTransform));
    }

    FGWorldModelManifest Manifest;
    TestTrue(TEXT("Range-read model manifest"), Reader->ReadModelManifest(
        Model.Definition.UUID, Manifest, Error));
    TestEqual(TEXT("Every mesh member is indexed"), Manifest.MeshRanges.Num(), 2);
    TestEqual(TEXT("Every material member is indexed"), Manifest.MaterialRanges.Num(), 2);
    TestEqual(TEXT("Every texture member is indexed"), Manifest.TextureRanges.Num(), 2);
    if (const FGWorldArchiveRange* MeshRange = Manifest.MeshRanges.Find(0))
    {
        TestTrue(TEXT("Mesh is an independently addressable archive member"),
            MeshRange->Name.EndsWith(TEXT("/meshes/0.dat")));
    }

    FGWorldBakedAssetBundle Bundle;
    const TArray<int32> RequestedMeshes{0};
    TestFalse(TEXT("An abandoned archive request reads no payload"), Reader->ReadMeshBundle(
        Model.Definition.UUID, Manifest, RequestedMeshes, INDEX_NONE, true, Bundle, Error,
        nullptr, nullptr, 0, false, []() { return true; }));
    TestTrue(TEXT("Cancellation is reported distinctly"), Error.Contains(TEXT("cancelled")));
    TestTrue(TEXT("Cancelled output contains no meshes, materials, skins or pixels"),
        Bundle.Meshes.IsEmpty() && Bundle.Materials.IsEmpty()
        && Bundle.Textures.IsEmpty() && Bundle.Skins.IsEmpty()
        && Bundle.MeshMaterialDependencies.IsEmpty());
    // Cancellation can arrive on any parallel shard. Use an atomic native token, never a UObject
    // read, and abandon after the operation has passed its initial cancellation check.
    std::atomic<int32> CancellationPolls{0};
    TestFalse(TEXT("An in-flight archive request can be abandoned"), Reader->ReadMeshBundle(
        Model.Definition.UUID, Manifest, RequestedMeshes, INDEX_NONE, true, Bundle, Error,
        nullptr, nullptr, 0, false, [&CancellationPolls]() { return ++CancellationPolls > 3; }));
    TestTrue(TEXT("In-flight cancellation leaves no partially decoded payload"),
        Bundle.Meshes.IsEmpty() && Bundle.Materials.IsEmpty()
        && Bundle.Textures.IsEmpty() && Bundle.Skins.IsEmpty()
        && Bundle.MeshMaterialDependencies.IsEmpty());
    TestTrue(TEXT("Dependency query reads material links without geometry or pixels"), Reader->ReadMeshBundle(
        Model.Definition.UUID, Manifest, RequestedMeshes, INDEX_NONE, true, Bundle, Error,
        nullptr, nullptr, 0, true));
    TestEqual(TEXT("Dependency query retains no decoded mesh"), Bundle.Meshes.Num(), 0);
    TestEqual(TEXT("Dependency query retains no pixel buffers"), Bundle.Textures.Num(), 0);
    TestEqual(TEXT("Dependency query identifies one material"), Bundle.Materials.Num(), 1);
    const TArray<int32>* DiscoveredIds = Bundle.MeshMaterialDependencies.Find(0);
    TestTrue(TEXT("Dependency query returns exact mesh material IDs"),
        DiscoveredIds && DiscoveredIds->Num() == 1 && (*DiscoveredIds)[0] == 0);
    Bundle.Reset();
    TestTrue(TEXT("Range-read one mesh and only its dependencies"), Reader->ReadMeshBundle(
        Model.Definition.UUID, Manifest, RequestedMeshes, INDEX_NONE, true, Bundle, Error));
    TestEqual(TEXT("One decoded mesh was loaded"), Bundle.Meshes.Num(), 1);
    TestEqual(TEXT("Referenced material was loaded"), Bundle.Materials.Num(), 1);
    TestEqual(TEXT("Referenced texture was loaded"), Bundle.Textures.Num(), 1);
    const TArray<int32>* MeshDependencies = Bundle.MeshMaterialDependencies.Find(0);
    TestTrue(TEXT("Native dependency IDs survive the read independently of geometry"),
        MeshDependencies && MeshDependencies->Num() == 1 && (*MeshDependencies)[0] == 0);
    if (Bundle.Meshes.Num() == 1 && Bundle.Meshes[0].Primitives.Num() == 1)
    {
        TestEqual(TEXT("Decoded vertex count round-trips"),
            Bundle.Meshes[0].Primitives[0].Positions.Num(), 3);
        TestEqual(TEXT("Decoded index count round-trips"),
            Bundle.Meshes[0].Primitives[0].Indices.Num(), 3);
    }

    Bundle.Reset();
    TSet<int32> ResidentTextureIds;
    ResidentTextureIds.Add(0);
    TestTrue(TEXT("Resident texture dependencies can skip repeated member I/O"), Reader->ReadMeshBundle(
        Model.Definition.UUID, Manifest, RequestedMeshes, INDEX_NONE, true, Bundle, Error,
        &ResidentTextureIds));
    TestEqual(TEXT("Referenced material is still loaded when texture I/O is skipped"),
        Bundle.Materials.Num(), 1);
    TestEqual(TEXT("Resident texture member is omitted from the decoded bundle"),
        Bundle.Textures.Num(), 0);

    Bundle.Reset();
    TestTrue(TEXT("Material-skipping read loads only mesh bytes"), Reader->ReadMeshBundle(
        Model.Definition.UUID, Manifest, RequestedMeshes, INDEX_NONE, false, Bundle, Error));
    TestEqual(TEXT("Skipped material table stays empty"), Bundle.Materials.Num(), 0);
    TestEqual(TEXT("Skipped texture table stays empty"), Bundle.Textures.Num(), 0);
    MeshDependencies = Bundle.MeshMaterialDependencies.Find(0);
    TestTrue(TEXT("Collision-only read still learns material dependency IDs"),
        MeshDependencies && MeshDependencies->Contains(0));

    Bundle.Reset();
    const TArray<int32> AuthoredLODOrder = {1, 0, 1};
    if (TestTrue(TEXT("Non-monotonic LOD bundle loads"), Reader->ReadMeshBundle(
        Model.Definition.UUID, Manifest, AuthoredLODOrder, INDEX_NONE, true, Bundle, Error))
        && TestEqual(TEXT("Duplicate mesh ids are read once"), Bundle.Meshes.Num(), 2))
    {
        TestEqual(TEXT("LOD0 retains the first requested mesh id"), Bundle.Meshes[0].MeshIndex, 1);
        TestEqual(TEXT("LOD1 retains the next distinct requested id"), Bundle.Meshes[1].MeshIndex, 0);
        TestEqual(TEXT("LOD0 retains its own material"), Bundle.Meshes[0].Primitives[0].MaterialId, 1);
        TestEqual(TEXT("LOD1 retains its own material"), Bundle.Meshes[1].Primitives[0].MaterialId, 0);
    }

    // Runtime must remain independent from authoring source files after a verified build exists.
    TestTrue(TEXT("Delete source GLB after build"), IFileManager::Get().Delete(*GlbPath));
    TestTrue(TEXT("Delete source WAV after build"), IFileManager::Get().Delete(*WavPath));
    Bundle.Reset();
    TestTrue(TEXT("Range-read decoded bundle without source GLB"), Reader->ReadMeshBundle(
        Model.Definition.UUID, Manifest, RequestedMeshes, INDEX_NONE, true, Bundle, Error));
    TestEqual(TEXT("Runtime never needs source GLB bytes"), Bundle.Meshes.Num(), 1);

    // Exercise the real gameplay path, not only the codecs: the facade must rebuild a native
    // UStaticMesh (including the baked material/texture dependencies) while the source is absent.
    FResolvedRuntimeModel RuntimeModel;
    RuntimeModel.UUID = Model.Definition.UUID;
    RuntimeModel.Definition = Model.Definition;
    RuntimeModel.Reference = FGWorldArchive::MakeModelReference(Model.Definition.UUID);
    RuntimeModel.DefinitionJson = Model.DefinitionJson;
    RuntimeModel.ArchiveReader = Reader;
    UWorldBakedModelAsset* RuntimeAsset =
        FRuntimeModelResolver::LoadAssetSynchronously(RuntimeModel, Error);
    TestNotNull(TEXT("Create baked runtime facade without source GLB"), RuntimeAsset);
    if (IsValid(RuntimeAsset))
    {
        TStrongObjectPtr<UWorldBakedModelAsset> FacadeGuard(RuntimeAsset);
        FglTFRuntimeStaticMeshConfig MeshConfig;
        MeshConfig.Outer = GetTransientPackage();
        MeshConfig.CacheMode = EglTFRuntimeCacheMode::None;
        MeshConfig.MaterialsConfig.CacheMode = EglTFRuntimeCacheMode::None;
        MeshConfig.bAllowCPUAccess = false;
        MeshConfig.bBuildLumenCards = true;
        UStaticMesh* RuntimeMesh = RuntimeAsset->LoadStaticMesh(0, MeshConfig, &Error);
        TestNotNull(TEXT("Build native static mesh from decoded archive members"), RuntimeMesh);
        if (RuntimeMesh)
        {
            TStrongObjectPtr<UStaticMesh> MeshGuard(RuntimeMesh);
            TestTrue(TEXT("Runtime mesh retains RT support before resource initialization"),
                bool(RuntimeMesh->bSupportRayTracing));
            TestFalse(TEXT("Render-only mesh does not request retained CPU vertices"),
                bool(RuntimeMesh->bAllowCPUAccess));
            const FStaticMeshRenderData* RenderData = RuntimeMesh->GetRenderData();
            if (TestNotNull(TEXT("Decoded mesh has render data"), RenderData)
                && TestTrue(TEXT("Decoded mesh has LOD0"), RenderData->LODResources.Num() > 0))
            {
                const FStaticMeshLODResources& LOD = RenderData->LODResources[0];
                TestTrue(TEXT("Runtime mesh has sections"), LOD.Sections.Num() > 0);
                for (const FStaticMeshSection& Section : LOD.Sections)
                {
                    TestTrue(TEXT("Decoded primitive casts shadows"), bool(Section.bCastShadow));
                }
                TestNotNull(TEXT("Runtime mesh supplies Lumen card metadata"),
                    LOD.CardRepresentationData);
            }
            // Test the provider independently of RHI, then exercise ordinary UTexture2D recreation.
            // DefaultMaterial has no texture parameter, so use the fixture's 1x1 member directly.
            TStrongObjectPtr<UTexture2D> Texture(NewObject<UTexture2D>());
            UWorldBakedTextureMipProvider* Provider = NewObject<UWorldBakedTextureMipProvider>(Texture.Get());
            Texture->AddAssetUserData(Provider);
            FGWorldBakedTexture Initial;
            const FGWorldArchiveRange& TextureRange = Manifest.TextureRanges.FindChecked(1);
            TestTrue(TEXT("Texture members retain independent identities"),
                TextureRange.Offset != Manifest.TextureRanges.FindChecked(0).Offset);
            FGWorldArchiveRange DamagedRange = TextureRange;
            DamagedRange.Crc ^= 1u;
            TestFalse(TEXT("Texture reads require the recorded checksum"),
                Reader->ReadTextureRange(DamagedRange, Initial, Error, 768));
            DamagedRange = TextureRange;
            DamagedRange.Offset = MAX_uint64;
            TestFalse(TEXT("An invalid texture range cannot return pixels"),
                Reader->ReadTextureRange(DamagedRange, Initial, Error, 768));
            FGWorldBakedAssetBundle AliasBundle;
            if (!TestTrue(TEXT("Read the second slot's texture through its mesh"), Reader->ReadMeshBundle(
                Model.Definition.UUID, Manifest, {1}, INDEX_NONE, true, AliasBundle, Error))
                || !TestEqual(TEXT("Second mesh has one texture"), AliasBundle.Textures.Num(), 1))
                return false;
            Initial = MoveTemp(AliasBundle.Textures[0]);
            TestEqual(TEXT("Bundle keeps the requesting slot's ID"), Initial.TextureId, 1);
            TestEqual(TEXT("Texture name survives the round trip"), Initial.Name, FString(TEXT("UnrequestedPixel")));
            TestTrue(TEXT("Attach immutable archive source"), Provider->InitializeArchiveSource(Reader, TextureRange, Initial, 0, 768));
            TestTrue(TEXT("Provider consumes decoder arrays"), Initial.Mips.IsEmpty());
            TestEqual(TEXT("One initial pixel is prepared"), Provider->GetRetainedMipBytes(), int64(4));
            TestFalse(TEXT("Short output view is rejected before consuming pixels"),
                Provider->GetInitialMipData(0, TArrayView<void*>(), TArrayView<int64>(), FStringView()));
            TestEqual(TEXT("Invalid request preserves initial payload"), Provider->GetRetainedMipBytes(), int64(4));
            void* FirstPixels[1] = {nullptr};
            void* SecondPixels[1] = {nullptr};
            int64 Sizes[1] = {0};
            TestTrue(TEXT("Initial mip ownership transfers to caller"),
                Provider->GetInitialMipData(0, MakeArrayView(FirstPixels), MakeArrayView(Sizes), FStringView()));
            TestEqual(TEXT("Pixel byte count is exact"), Sizes[0], int64(4));
            TestEqual(TEXT("Provider retains no uploaded pixels"), Provider->GetRetainedMipBytes(), int64(0));
            TestTrue(TEXT("Next request restores from checksummed archive"),
                Provider->GetInitialMipData(0, MakeArrayView(SecondPixels), MakeArrayView(Sizes), FStringView()));
            if (FirstPixels[0] && SecondPixels[0])
            {
                TestTrue(TEXT("Recreation allocates independent render-owned memory"), FirstPixels[0] != SecondPixels[0]);
                TestTrue(TEXT("Recreated pixels are identical"), FMemory::Memcmp(FirstPixels[0], SecondPixels[0], 4) == 0);
            }
            FMemory::Free(FirstPixels[0]);
            FMemory::Free(SecondPixels[0]);
            TestEqual(TEXT("Restore retains no pixel copy"), Provider->GetRetainedMipBytes(), int64(0));

            FTexturePlatformData* Data = new FTexturePlatformData();
            Data->SizeX = Data->SizeY = 1;
            Data->PixelFormat = PF_B8G8R8A8;
            FTexture2DMipMap* Mip = new FTexture2DMipMap();
            Mip->SizeX = Mip->SizeY = 1;
            Data->Mips.Add(Mip);
            Texture->SetPlatformData(Data);
            Texture->NeverStream = true;
            const FStreamableRenderResourceState State = Provider->GetResourcePostInitState(Texture.Get(), true);
            TestFalse(TEXT("Engine mip streaming is disabled for archive textures"), bool(State.bSupportsStreaming));
            TestEqual(TEXT("All selected mips are resident"), int32(State.NumResidentLODs), 1);
            TestTrue(TEXT("Texture itself is the exported engine class"), Texture->GetClass() == UTexture2D::StaticClass());
            if (FApp::CanEverRender())
            {
                Texture->UpdateResource();
                FlushRenderingCommands(); // Test only: production streaming never flushes.
                TestNotNull(TEXT("Ordinary Texture2D creates its resource through the provider"), Texture->GetResource());
                TestEqual(TEXT("Upload leaves no provider pixel copy"), Provider->GetRetainedMipBytes(), int64(0));
                TestFalse(TEXT("PlatformData never duplicates CPU pixels"), Mip->BulkData.IsBulkDataLoaded());
                Texture->UpdateResource();
                FlushRenderingCommands();
                TestNotNull(TEXT("Texture survives resource recreation"), Texture->GetResource());
                TestEqual(TEXT("Recreation leaves no provider pixel copy"), Provider->GetRetainedMipBytes(), int64(0));
            }
        }
    }

    // A replacement of exactly the same length must invalidate every old range reader.
    const FString SnapshotPath = FPaths::Combine(Sandbox, TEXT("Snapshot.v3dx"));
    if (!FFileHelper::SaveArrayToFile(PortableFixture, *SnapshotPath)) return false;
    auto Snapshot = FGWorldArchiveReader::Open(SnapshotPath, Error);
    if (!Snapshot) return false;
    v3d::archive_header ChangedHeader = PortableReader.header();
    ChangedHeader.build_id[0] ^= 1;
    v3d::bytes ChangedBytes;
    if (!v3dx::encode_header(ChangedHeader, ChangedBytes, PortableError)) return false;
    FMemory::Memcpy(PortableFixture.GetData(), ChangedBytes.data(), ChangedBytes.size());
    if (!FFileHelper::SaveArrayToFile(PortableFixture, *SnapshotPath)) return false;
    FString ChangedConfig;
    TestFalse(TEXT("Same-size replacement invalidates old build ranges"),
        Snapshot->ReadWorldConfig(ChangedConfig, Error));
    const FString JournalPath = SnapshotPath + TEXT(".publish.bak");
    if (!IFileManager::Get().Move(*JournalPath, *SnapshotPath)) return false;
    TestTrue(TEXT("World selection accepts a recoverable journal"), FGWorldArchive::HasPublishedArchive(SnapshotPath));
    TArray<FString> Discovered;
    FGWorldArchive::FindPublishedWorldArchives(Sandbox, Discovered);
    TestTrue(TEXT("World menu discovers the recoverable archive by its primary name"),
        Discovered.Contains(TEXT("Snapshot.v3dx")) && !Discovered.Contains(FPaths::GetCleanFilename(JournalPath)));
    const FString ModulePath = FPaths::Combine(Sandbox, TEXT("Restored.v3dx"));
    const FString ModuleJournal = ModulePath + TEXT(".publish.bak");
    if (!FFileHelper::SaveArrayToFile(PortableFixture, *ModuleJournal)
        || !FFileHelper::SaveArrayToFile(PortableFixture, *(ModulePath + TEXT(".tmp.unverified")))) return false;
    FGWorldArchive::FindPublishedArchives(Sandbox, TEXT(".v3dx"), Discovered);
    TestTrue(TEXT("Module scan discovers the journal once and ignores unverified temporaries"),
        Discovered.Contains(TEXT("Restored.v3dx")) && !Discovered.Contains(TEXT("Restored.v3dx.tmp.unverified")));
    if (!FFileHelper::SaveArrayToFile(PortableFixture, *ModulePath)) return false;
    FGWorldArchive::FindPublishedArchives(Sandbox, TEXT(".v3dx"), Discovered);
    int32 ModuleMatches = 0;
    for (const FString& Candidate : Discovered)
        if (Candidate == TEXT("Restored.v3dx")) ++ModuleMatches;
    TestEqual(TEXT("Primary plus journal yields one module"), ModuleMatches, 1);
    auto Restored = FGWorldArchiveReader::Open(SnapshotPath, Error);
    TestTrue(TEXT("Open recovers an interrupted publication"),
        Restored.IsValid() && Restored->ReadWorldConfig(ChangedConfig, Error));

    // A zlib stream generated independently for a current-format JSON member.
    // Its declared input length is varied to check that trailing bytes are rejected.
    constexpr uint8 CompressedJson[] = {
        0x78,0x9c,0xf3,0x0a,0xf6,0xf7,0x63,0x64,0x80,0x00,0x6f,0x20,0xae,0x56,0xf2,0x4b,
        0xcc,0x4d,0x55,0xb2,0x52,0x72,0xa4,0x10,0x28,0xd5,0x02,0x00,0x71,0xdc,0x15,0x02
    };
    auto CompressedDirectory = PortableReader.directory();
    auto& ConfigRange = CompressedDirectory.config_range;
    ConfigRange.codec = 1;
    ConfigRange.stored_size = sizeof(CompressedJson);
    ConfigRange.uncompressed_size = 91;
    ConfigRange.crc = 2091118134u;
    if (ConfigRange.offset + sizeof(CompressedJson) > uint64(PortableFixture.Num())) return false;
    FMemory::Memcpy(PortableFixture.GetData() + ConfigRange.offset, CompressedJson, sizeof(CompressedJson));
    for (int32 Trailing = 0; Trailing <= 1; ++Trailing)
    {
        ConfigRange.stored_size = sizeof(CompressedJson) + Trailing;
        v3d::bytes DirectoryBytes;
        if (!v3dx::encode_directory(CompressedDirectory, v3d::archive_revision, DirectoryBytes, PortableError, true))
            return false;
        ChangedHeader.directory_size = DirectoryBytes.size();
        ChangedHeader.directory_crc = v3d::crc32(DirectoryBytes.data(), DirectoryBytes.size());
        if (!v3dx::encode_header(ChangedHeader, ChangedBytes, PortableError)) return false;
        PortableFixture.SetNum(static_cast<int32>(ChangedHeader.directory_offset));
        FMemory::Memcpy(PortableFixture.GetData(), ChangedBytes.data(), ChangedBytes.size());
        PortableFixture.Append(DirectoryBytes.data(), static_cast<int32>(DirectoryBytes.size()));
        if (!FFileHelper::SaveArrayToFile(PortableFixture, *SnapshotPath)) return false;
        auto CompressedReader = FGWorldArchiveReader::Open(SnapshotPath, Error);
        if (!CompressedReader) return false;
        const bool bDecoded = CompressedReader->ReadWorldConfig(ChangedConfig, Error);
        TestEqual(TEXT("Only an exact zlib member is accepted"), bDecoded, Trailing == 0);
        if (bDecoded) TestEqual(TEXT("Decoded JSON length"), ChangedConfig.Len(), 75);
    }

    FString RebuildPath;
    FString RebuildError;
    TestFalse(TEXT("Existing build blocks source rebuild"),
        FGWorldArchive::BuildBlocking(Root, Models, Sounds, RebuildPath, RebuildError));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityArchiveRecoveryTest,
    "V3DSimulator.Streaming.EntityCommitRecovery",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityArchiveRecoveryTest::RunTest(const FString& Parameters)
{
    (void)Parameters;
    using namespace WorldArchiveTestsPrivate;
    const FString Sandbox = MakeTestRoot(TEXT("Dat"));
    const FString Root = FPaths::Combine(Sandbox, TEXT("Worlds"), TEXT("EntityTest"));
    ON_SCOPE_EXIT
    {
        IFileManager::Get().DeleteDirectory(*Sandbox, false, true);
    };

    FString Error;
    TSharedPtr<FEntityArchiveStore, ESPMode::ThreadSafe> Store =
        FEntityArchiveStore::Open(Root, true, Error);
    TestTrue(TEXT("Create entity archive"), Store.IsValid());
    if (!Store.IsValid()) return false;

    const FWorldChunkCoordinate SourceCoordinate{2, -3, 1};
    const FWorldChunkCoordinate DestinationCoordinate{3, -3, 1};
    TestFalse(TEXT("Fresh archive directory has no source chunk"),
        Store->ContainsChunk(SourceCoordinate));
    FWorldChunkObject Object;
    Object.EntityUUID = FGuid::NewGuid();
    Object.ModelUUID = FGuid::NewGuid();
    Object.Location = FVector(123.0, -456.0, 789.0);
    Object.Rotation = FQuat(FVector::UpVector, 0.25).GetNormalized();
    Object.Scale = FVector(1.0, 2.0, 1.0);
    Object.Velocity = FVector(10.0, 20.0, 30.0);
    Object.AngularVelocity = FVector(0.1, 0.2, 0.3);
    Object.GravityField.bEnabled = true;
    Object.GravityField.RadiusCm = 250000;
    Object.GravityField.StrengthCmPerSecondSquared = 321;
    Object.GravityField.Priority = 7;
    Object.GravityField.LocalCenter = FVector(1,2,3);

    TArray<FWorldChunkObject> Objects;
    Objects.Add(Object);
    TestTrue(TEXT("Commit entity chunk"),
        Store->SaveChunk(SourceCoordinate, Objects).IsSuccess());
    TestTrue(TEXT("Committed source chunk is present in the directory"),
        Store->ContainsChunk(SourceCoordinate));
    const int64 Reservation = Store->EstimateChunkLoadBytes(SourceCoordinate);
    TestTrue(TEXT("Entity reservation includes encoded and decoded storage"),
        Reservation > static_cast<int64>(sizeof(FWorldChunkObject)));
    TArray<FWorldChunkObject> AdmittedObjects;
    TestFalse(TEXT("Insufficient reservation rejects before decoding"),
        Store->LoadChunk(SourceCoordinate, AdmittedObjects, Error, Reservation - 1));
    TestTrue(TEXT("Rejected payload has no decoded rows"), AdmittedObjects.IsEmpty());
    TestTrue(TEXT("Exact reservation can read its immutable cell"),
        Store->LoadChunk(SourceCoordinate, AdmittedObjects, Error, Reservation));
    TestEqual(TEXT("Admitted payload preserves entity count"), AdmittedObjects.Num(), 1);
    FWorldChunkObject SecondObject = Object;
    SecondObject.EntityUUID = FGuid::NewGuid();
    Objects.Add(SecondObject);
    TestTrue(TEXT("Publish a larger cell after an admission snapshot"),
        Store->SaveChunk(SourceCoordinate, Objects).IsSuccess());
    TestFalse(TEXT("Concurrent cell growth cannot exceed old reservation"),
        Store->LoadChunk(SourceCoordinate, AdmittedObjects, Error, Reservation));
    Objects.Pop();
    TestTrue(TEXT("Restore single-entity recovery fixture"),
        Store->SaveChunk(SourceCoordinate, Objects).IsSuccess());

    FWorldRuntimeState State;
    State.WorldTime = 42.0f;
    State.SelectedPlayer = TEXT("Player");
    TestTrue(TEXT("Commit runtime state"), Store->SaveRuntimeState(State).IsSuccess());
    TArray<FWorldChunkCoordinate> GravityChunks;
    Store->GetGravitySourceChunks(GravityChunks);
    TestTrue(TEXT("Gravity source index survives a state-only commit"), GravityChunks.Contains(SourceCoordinate));

    // Publish both halves of a boundary move under one footer. Recovery must never expose the
    // object in both coordinates or in neither coordinate.
    FWorldChunkObject MovedObject = Object;
    MovedObject.Location.X += UWorldObjectStreamingSubsystem::ChunkSizeCentimeters;
    TMap<FWorldChunkCoordinate, TArray<FWorldChunkObject>> MovedChunks;
    MovedChunks.Add(SourceCoordinate, TArray<FWorldChunkObject>());
    MovedChunks.Add(DestinationCoordinate, TArray<FWorldChunkObject>{MovedObject});
    TMap<FWorldChunkCoordinate, uint64> WriteOrders;
    WriteOrders.Add(SourceCoordinate, Store->ReserveChunkWrite(SourceCoordinate));
    WriteOrders.Add(DestinationCoordinate, Store->ReserveChunkWrite(DestinationCoordinate));
    TestTrue(TEXT("Commit atomic boundary batch"),
        Store->SaveChunks(MovedChunks, WriteOrders).IsSuccess());
    TestTrue(TEXT("Committed empty source row remains distinguishable from a missing chunk"),
        Store->ContainsChunk(SourceCoordinate));
    TestTrue(TEXT("Committed destination chunk is present in the directory"),
        Store->ContainsChunk(DestinationCoordinate));

    const FString EntityPath = Store->GetPath();
    Store.Reset();

    // Simulate a process interruption after an append began but before its footer was durable.
    const TArray<uint8> TornTail{0x47, 0x43, 0x4f, 0x4d, 0x01, 0x02, 0x03};
    TestTrue(TEXT("Append torn tail"), FFileHelper::SaveArrayToFile(
        TornTail, *EntityPath, &IFileManager::Get(), FILEWRITE_Append));

    Store = FEntityArchiveStore::Open(Root, false, Error);
    if (Store.IsValid())
    {
        Store->GetGravitySourceChunks(GravityChunks);
        TestFalse(TEXT("Old gravity source chunk unpinned after crossing"), GravityChunks.Contains(SourceCoordinate));
        TestTrue(TEXT("New gravity source chunk pinned after reopen"), GravityChunks.Contains(DestinationCoordinate));
        TArray<FWorldChunkObject> Reloaded;
        if (TestTrue(TEXT("Reload gravity-bearing placement"), Store->LoadChunk(DestinationCoordinate, Reloaded, Error))
            && TestEqual(TEXT("One placement restored"), Reloaded.Num(), 1))
            TestTrue(TEXT("Per-object gravity settings round-trip"), Reloaded[0].GravityField == Object.GravityField);
    }

    TestTrue(TEXT("Recover preceding commit footer"), Store.IsValid());
    if (!Store.IsValid()) return false;

    TArray<FWorldChunkObject> SourceObjects;
    TestTrue(TEXT("Range-read recovered source chunk"),
        Store->LoadChunk(SourceCoordinate, SourceObjects, Error));
    TestEqual(TEXT("Recovered source is empty"), SourceObjects.Num(), 0);

    TArray<FWorldChunkObject> DestinationObjects;
    TestTrue(TEXT("Range-read recovered destination chunk"),
        Store->LoadChunk(DestinationCoordinate, DestinationObjects, Error));
    TestEqual(TEXT("Recovered destination object count"), DestinationObjects.Num(), 1);
    if (DestinationObjects.Num() == 1)
    {
        TestTrue(TEXT("Recovered entity UUID"),
            DestinationObjects[0].EntityUUID == MovedObject.EntityUUID);
        TestTrue(TEXT("Recovered model UUID"),
            DestinationObjects[0].ModelUUID == MovedObject.ModelUUID);
        TestTrue(TEXT("Recovered location"),
            DestinationObjects[0].Location.Equals(MovedObject.Location));
        TestTrue(TEXT("Recovered velocity"),
            DestinationObjects[0].Velocity.Equals(MovedObject.Velocity));
    }

    FWorldRuntimeState LoadedState;
    bool bMissing = true;
    TestTrue(TEXT("Range-read recovered runtime state"),
        Store->LoadRuntimeState(LoadedState, bMissing, Error));
    TestFalse(TEXT("Runtime state is present"), bMissing);
    TestEqual(TEXT("Runtime time round-trips"), LoadedState.WorldTime, State.WorldTime);
    return true;
}
#endif
