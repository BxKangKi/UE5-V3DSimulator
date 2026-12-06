// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#include "System/ProjectWorkspace.h"

#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Simulator/AssetDefinitionTypes.h"
#include "System/JsonMetadata.h"
#include "System/SafeFileIO.h"
#include "System/SimulatorPaths.h"

bool V3DSimulatorProjectWorkspace::NormalizeProjectName(const FString& Input, FString& OutSafeName)
{
    OutSafeName = Input.TrimStartAndEnd();
    return !OutSafeName.IsEmpty()
        && OutSafeName != TEXT(".") && OutSafeName != TEXT("..")
        && FPaths::GetCleanFilename(OutSafeName) == OutSafeName
        && !OutSafeName.Contains(TEXT("/")) && !OutSafeName.Contains(TEXT("\\"))
        && !OutSafeName.Contains(TEXT(":"));
}

FString V3DSimulatorProjectWorkspace::ProjectsRoot()
{
    return V3DSimulatorPaths::ProjectsRoot();
}

FString V3DSimulatorProjectWorkspace::ProjectRoot(const FString& ProjectName)
{
    FString SafeName;
    return NormalizeProjectName(ProjectName, SafeName)
        ? FPaths::Combine(ProjectsRoot(), SafeName) : FString();
}

FString V3DSimulatorProjectWorkspace::ProjectResourcesRoot(const FString& ProjectName)
{
    const FString Root = ProjectRoot(ProjectName);
    return Root.IsEmpty() ? FString() : FPaths::Combine(Root, TEXT("resources"));
}

FString V3DSimulatorProjectWorkspace::ConfigPath(const FString& ProjectName)
{
    const FString Root = ProjectRoot(ProjectName);
    return Root.IsEmpty() ? FString() : FPaths::Combine(Root, TEXT("project.json"));
}

FString V3DSimulatorProjectWorkspace::AssetArchivePath(const FString& ProjectName)
{
    FString SafeName;
    return NormalizeProjectName(ProjectName, SafeName)
        ? FPaths::Combine(V3DSimulatorPaths::ModulesRoot(), SafeName + TEXT(".v3dx"))
        : FString();
}

bool V3DSimulatorProjectWorkspace::EnsureWorkspaceRoots()
{
    IFileManager& Files = IFileManager::Get();
    const FString Projects = ProjectsRoot();
    const FString Archives = V3DSimulatorPaths::WorldsRoot();
    const FString Modules = V3DSimulatorPaths::ModulesRoot();
    const FString Data = V3DSimulatorPaths::DataRoot();
    const FString Cache = V3DSimulatorPaths::CacheRoot();
    return !Projects.IsEmpty() && !Archives.IsEmpty() && !Modules.IsEmpty() && !Data.IsEmpty() && !Cache.IsEmpty()
        && Files.MakeDirectory(*Projects, true)
        && Files.MakeDirectory(*Archives, true)
        && Files.MakeDirectory(*Modules, true)
        && Files.MakeDirectory(*Data, true)
        && Files.MakeDirectory(*Cache, true);
}

bool V3DSimulatorProjectWorkspace::EnsureProjectDirectories(const FString& ProjectName)
{
    if (!EnsureWorkspaceRoots()) return false;
    const FString Root = ProjectRoot(ProjectName);
    const FString Resources = ProjectResourcesRoot(ProjectName);
    if (Root.IsEmpty() || Resources.IsEmpty()) return false;
    IFileManager& Files = IFileManager::Get();
    return Files.MakeDirectory(*Root, true)
        && Files.MakeDirectory(*Resources, true)
        && Files.MakeDirectory(*FPaths::Combine(Root, TEXT("configs")), true)
        && Files.MakeDirectory(*FPaths::Combine(Root, TEXT("scripts")), true);
}

FString V3DSimulatorProjectWorkspace::WorldArchivePath(const FString& ProjectName)
{
    FString SafeName;
    return NormalizeProjectName(ProjectName, SafeName)
        ? FPaths::Combine(V3DSimulatorPaths::WorldsRoot(), SafeName + TEXT(".v3dx")) : FString();
}

void V3DSimulatorProjectWorkspace::InvalidateBuiltArtifacts(const FString& ProjectName)
{
    IFileManager& Files = IFileManager::Get();
    const FString Asset = AssetArchivePath(ProjectName);
    const FString World = WorldArchivePath(ProjectName);
    FString SafeName;
    const FString PureWorld = NormalizeProjectName(ProjectName, SafeName)
        ? FPaths::Combine(V3DSimulatorPaths::WorldsRoot(), SafeName + TEXT(".v3d")) : FString();
    if (!Asset.IsEmpty()) Files.Delete(*Asset, false, true, true);
    if (!World.IsEmpty()) Files.Delete(*World, false, true, true);
    if (!PureWorld.IsEmpty()) Files.Delete(*PureWorld, false, true, true);
}

bool V3DSimulatorProjectWorkspace::ResolveProjectImageBytes(
    const FString& ProjectRoot,
    const FString& ImageSelector,
    TArray<uint8>& OutBytes)
{
    OutBytes.Reset();
    const FString CleanSelector = ImageSelector.TrimStartAndEnd();
    if (ProjectRoot.IsEmpty() || CleanSelector.IsEmpty())
    {
        return false;
    }

    constexpr int64 MaxIconFileBytes = 16ll * 1024ll * 1024ll;
    IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
    auto TryLoadBounded = [&](const FString& FilePath) -> bool
    {
        if (FilePath.IsEmpty() || !PlatformFile.FileExists(*FilePath))
        {
            return false;
        }
        const int64 Size = PlatformFile.FileSize(*FilePath);
        if (Size <= 0 || Size > MaxIconFileBytes)
        {
            return false;
        }
        return FFileHelper::LoadFileToArray(OutBytes, *FilePath) && !OutBytes.IsEmpty();
    };

    const FString ResourcesRoot = FPaths::Combine(ProjectRoot, TEXT("resources"));

    // 1. Direct relative path under ProjectRoot or ProjectRoot/resources/
    if (V3DSimulatorAssetTypes::IsImageExtension(CleanSelector))
    {
        const FString RelFromProject = FPaths::Combine(ProjectRoot, CleanSelector);
        if (TryLoadBounded(RelFromProject)) return true;
        const FString RelFromResources = FPaths::Combine(ResourcesRoot, CleanSelector);
        if (TryLoadBounded(RelFromResources)) return true;
    }

    if (!PlatformFile.DirectoryExists(*ResourcesRoot))
    {
        return false;
    }

    FGuid TargetGuid;
    const bool bHasGuid = FGuid::Parse(CleanSelector, TargetGuid) && TargetGuid.IsValid();

    // Build a quick stem -> image file map across resources/ so UUID/Name lookup is a single pass.
    TArray<FString> ResourceFiles;
    IFileManager::Get().FindFilesRecursive(ResourceFiles, *ResourcesRoot, TEXT("*"), true, false);
    TMap<FString, FString> StemToImagePath;
    TArray<FString> JsonFiles;
    for (const FString& FilePath : ResourceFiles)
    {
        const FString Ext = FPaths::GetExtension(FilePath).ToLower();
        if (Ext == TEXT("json"))
        {
            JsonFiles.Add(FilePath);
        }
        else if (V3DSimulatorAssetTypes::IsImageExtension(Ext))
        {
            const FString StemKey = FPaths::ChangeExtension(FilePath, TEXT("")).ToLower();
            if (!StemToImagePath.Contains(StemKey))
            {
                StemToImagePath.Add(StemKey, FilePath);
            }
        }
    }

    for (const FString& JsonPath : JsonFiles)
    {
        const FString StemKey = FPaths::ChangeExtension(JsonPath, TEXT("")).ToLower();
        const FString* SiblingImage = StemToImagePath.Find(StemKey);
        if (!SiblingImage)
        {
            continue;
        }
        const FSafeJsonLoadResult Loaded = FSafeFileIO::LoadJsonBlocking(JsonPath);
        if (!Loaded.IsSuccess() || !Loaded.JsonObject.IsValid())
        {
            continue;
        }
        FString UuidStr;
        FGuid DocGuid;
        const bool bDocHasGuid = Loaded.JsonObject->TryGetStringField(V3DSimulatorJsonMetadata::UUID, UuidStr)
            && FGuid::Parse(UuidStr.TrimStartAndEnd(), DocGuid) && DocGuid.IsValid();
        bool bMatched = (bHasGuid && bDocHasGuid && DocGuid == TargetGuid);
        if (!bMatched)
        {
            FString NameStr;
            FString DisplayNameStr;
            Loaded.JsonObject->TryGetStringField(V3DSimulatorJsonMetadata::Name, NameStr);
            Loaded.JsonObject->TryGetStringField(V3DSimulatorJsonMetadata::DisplayName, DisplayNameStr);
            const FString BaseName = FPaths::GetBaseFilename(*SiblingImage);
            bMatched = NameStr.TrimStartAndEnd().Equals(CleanSelector, ESearchCase::IgnoreCase)
                || DisplayNameStr.TrimStartAndEnd().Equals(CleanSelector, ESearchCase::IgnoreCase)
                || BaseName.Equals(CleanSelector, ESearchCase::IgnoreCase);
        }
        if (bMatched && TryLoadBounded(*SiblingImage))
        {
            return true;
        }
    }

    // Fallback: match image base filename directly even if sibling JSON has not been generated yet.
    for (const TPair<FString, FString>& Pair : StemToImagePath)
    {
        if (FPaths::GetBaseFilename(Pair.Value).Equals(CleanSelector, ESearchCase::IgnoreCase)
            && TryLoadBounded(Pair.Value))
        {
            return true;
        }
    }
    return false;
}

bool V3DSimulatorProjectWorkspace::NormalizeIconToPngBytes(
    const TArray<uint8>& InputBytes,
    TArray<uint8>& OutPngBytes,
    const int32 MaxDimension)
{
    OutPngBytes.Reset();
    if (InputBytes.IsEmpty())
    {
        return false;
    }

    IImageWrapperModule& ImageWrapperModule = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
    EImageFormat SourceFormat = ImageWrapperModule.DetectImageFormat(InputBytes.GetData(), InputBytes.Num());
    if (SourceFormat == EImageFormat::Invalid)
    {
        SourceFormat = EImageFormat::PNG;
    }
    const TSharedPtr<IImageWrapper> Decoder = ImageWrapperModule.CreateImageWrapper(SourceFormat);
    if (!Decoder.IsValid() || !Decoder->SetCompressed(InputBytes.GetData(), InputBytes.Num()))
    {
        return false;
    }

    const int32 SrcW = Decoder->GetWidth();
    const int32 SrcH = Decoder->GetHeight();
    if (SrcW <= 0 || SrcH <= 0 || SrcW > 8192 || SrcH > 8192)
    {
        return false;
    }

    const int32 SafeMaxDim = FMath::Clamp(MaxDimension, 32, 1024);
    if (SourceFormat == EImageFormat::PNG && SrcW <= SafeMaxDim && SrcH <= SafeMaxDim && InputBytes.Num() <= 512 * 1024)
    {
        OutPngBytes = InputBytes;
        return true;
    }

    TArray64<uint8> RawBGRA;
    if (!Decoder->GetRaw(ERGBFormat::BGRA, 8, RawBGRA))
    {
        return false;
    }
    const int64 ExpectedSrcBytes = static_cast<int64>(SrcW) * static_cast<int64>(SrcH) * 4ll;
    if (RawBGRA.Num() < ExpectedSrcBytes)
    {
        return false;
    }

    int32 DstW = SrcW;
    int32 DstH = SrcH;
    TArray64<uint8> ScaledBGRA;
    const uint8* EncodePixels = RawBGRA.GetData();
    int64 EncodeSize = ExpectedSrcBytes;

    if (SrcW > SafeMaxDim || SrcH > SafeMaxDim)
    {
        const double Scale = static_cast<double>(SafeMaxDim) / static_cast<double>(FMath::Max(SrcW, SrcH));
        DstW = FMath::Max(1, FMath::RoundToInt(static_cast<double>(SrcW) * Scale));
        DstH = FMath::Max(1, FMath::RoundToInt(static_cast<double>(SrcH) * Scale));
        EncodeSize = static_cast<int64>(DstW) * static_cast<int64>(DstH) * 4ll;
        ScaledBGRA.SetNumUninitialized(EncodeSize);
        uint8* DstPtr = ScaledBGRA.GetData();
        const uint8* SrcPtr = RawBGRA.GetData();
        const double RatioX = static_cast<double>(SrcW) / static_cast<double>(DstW);
        const double RatioY = static_cast<double>(SrcH) / static_cast<double>(DstH);

        for (int32 Y = 0; Y < DstH; ++Y)
        {
            const double SrcYf = (static_cast<double>(Y) + 0.5) * RatioY - 0.5;
            const int32 Y0 = FMath::Clamp(FMath::FloorToInt(SrcYf), 0, SrcH - 1);
            const int32 Y1 = FMath::Clamp(Y0 + 1, 0, SrcH - 1);
            const double Fy = FMath::Clamp(SrcYf - static_cast<double>(Y0), 0.0, 1.0);
            for (int32 X = 0; X < DstW; ++X)
            {
                const double SrcXf = (static_cast<double>(X) + 0.5) * RatioX - 0.5;
                const int32 X0 = FMath::Clamp(FMath::FloorToInt(SrcXf), 0, SrcW - 1);
                const int32 X1 = FMath::Clamp(X0 + 1, 0, SrcW - 1);
                const double Fx = FMath::Clamp(SrcXf - static_cast<double>(X0), 0.0, 1.0);

                const uint8* P00 = SrcPtr + (static_cast<int64>(Y0) * SrcW + X0) * 4ll;
                const uint8* P10 = SrcPtr + (static_cast<int64>(Y0) * SrcW + X1) * 4ll;
                const uint8* P01 = SrcPtr + (static_cast<int64>(Y1) * SrcW + X0) * 4ll;
                const uint8* P11 = SrcPtr + (static_cast<int64>(Y1) * SrcW + X1) * 4ll;
                uint8* OutPx = DstPtr + (static_cast<int64>(Y) * DstW + X) * 4ll;
                for (int32 C = 0; C < 4; ++C)
                {
                    const double Top = static_cast<double>(P00[C]) * (1.0 - Fx) + static_cast<double>(P10[C]) * Fx;
                    const double Bot = static_cast<double>(P01[C]) * (1.0 - Fx) + static_cast<double>(P11[C]) * Fx;
                    OutPx[C] = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Top * (1.0 - Fy) + Bot * Fy), 0, 255));
                }
            }
        }
        EncodePixels = ScaledBGRA.GetData();
    }

    const TSharedPtr<IImageWrapper> Encoder = ImageWrapperModule.CreateImageWrapper(EImageFormat::PNG);
    if (!Encoder.IsValid() || !Encoder->SetRaw(EncodePixels, EncodeSize, DstW, DstH, ERGBFormat::BGRA, 8))
    {
        return false;
    }
    const TArray64<uint8> Compressed = Encoder->GetCompressed();
    if (Compressed.IsEmpty() || Compressed.Num() > 2ll * 1024ll * 1024ll)
    {
        return false;
    }
    OutPngBytes.SetNumUninitialized(static_cast<int32>(Compressed.Num()));
    FMemory::Memcpy(OutPngBytes.GetData(), Compressed.GetData(), static_cast<SIZE_T>(Compressed.Num()));
    return true;
}
