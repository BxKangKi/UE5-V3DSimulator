// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#include "World/V3DEffectSubsystem.h"
#include "System/V3DSimulatorGameInstance.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/GameManagerSubSystem.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "NiagaraComponent.h"
#include "NiagaraFunctionLibrary.h"
#include "NiagaraSystem.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Modules/ModuleManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "TextureResource.h"
#include "Dom/JsonObject.h"

namespace V3DEffectPrivate
{
    static constexpr const TCHAR* DefaultVFXSystemPath = TEXT("/V3DRuntime/VFX/NS_V3D_VFX.NS_V3D_VFX");
    static constexpr const TCHAR* DefaultVFXMaterialPath = TEXT("/V3DRuntime/VFX/M_V3D_VFX.M_V3D_VFX");

    static FORCEINLINE uint64 HashMix64(uint64 Seed, uint64 Value)
    {
        Seed ^= Value + 0x9E3779B97F4A7C15ULL + (Seed << 6) + (Seed >> 2);
        return Seed;
    }

    static FORCEINLINE uint64 HashQuantizedFloat(uint64 Seed, float Value, float Scale = 1000.0f)
    {
        const int64 Quantized = FMath::IsFinite(Value)
            ? static_cast<int64>(FMath::RoundToDouble(static_cast<double>(Value) * static_cast<double>(Scale)))
            : 0LL;
        return HashMix64(Seed, static_cast<uint64>(Quantized));
    }

    static FORCEINLINE uint64 HashColor(uint64 Seed, const FLinearColor& C)
    {
        Seed = HashQuantizedFloat(Seed, C.R, 1000.0f);
        Seed = HashQuantizedFloat(Seed, C.G, 1000.0f);
        Seed = HashQuantizedFloat(Seed, C.B, 1000.0f);
        Seed = HashQuantizedFloat(Seed, C.A, 1000.0f);
        return Seed;
    }

    static UTexture2D* CreateTextureFromImageBytes(const TArray<uint8>& Bytes)
    {
        if (Bytes.IsEmpty()) return nullptr;
        IImageWrapperModule* ImgMod = FModuleManager::GetModulePtr<IImageWrapperModule>(TEXT("ImageWrapper"));
        if (!ImgMod)
        {
            ImgMod = &FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
        }
        const EImageFormat Format = ImgMod->DetectImageFormat(Bytes.GetData(), Bytes.Num());
        if (Format == EImageFormat::Invalid) return nullptr;

        TSharedPtr<IImageWrapper> Wrapper = ImgMod->CreateImageWrapper(Format);
        if (!Wrapper.IsValid() || !Wrapper->SetCompressed(Bytes.GetData(), Bytes.Num())) return nullptr;

        const int32 Width = Wrapper->GetWidth();
        const int32 Height = Wrapper->GetHeight();
        if (Width <= 0 || Height <= 0 || Width > 4096 || Height > 4096) return nullptr;

        TArray<uint8> RawBGRA;
        if (!Wrapper->GetRaw(ERGBFormat::BGRA, 8, RawBGRA)) return nullptr;

        UTexture2D* Tex = UTexture2D::CreateTransient(Width, Height, PF_B8G8R8A8);
        if (!IsValid(Tex) || !Tex->GetPlatformData() || Tex->GetPlatformData()->Mips.IsEmpty()) return nullptr;

        FTexture2DMipMap& Mip = Tex->GetPlatformData()->Mips[0];
        if (void* MipData = Mip.BulkData.Lock(LOCK_READ_WRITE))
        {
            FMemory::Memcpy(MipData, RawBGRA.GetData(), FMath::Min<int64>(RawBGRA.Num(), Mip.BulkData.GetBulkDataSize()));
            Mip.BulkData.Unlock();
        }
        Tex->SRGB = true;
        Tex->UpdateResource();
        return Tex;
    }

    static bool TryFindProjectImageFile(const FString& RefOrUuid, FString& OutFilePath)
    {
        OutFilePath.Reset();
        FString Clean = RefOrUuid.TrimStartAndEnd();
        if (Clean.IsEmpty()) return false;
        if (Clean.StartsWith(TEXT("v3d://image/"), ESearchCase::IgnoreCase))
        {
            Clean.RightChopInline(12);
        }

        if (FPaths::FileExists(Clean))
        {
            OutFilePath = Clean;
            return true;
        }

        const FString ProjectsRoot = UGameManagerSubSystem::GetProjectsRootPath();
        if (ProjectsRoot.IsEmpty() || !FPaths::DirectoryExists(ProjectsRoot)) return false;

        const FString DirectPath = FPaths::Combine(ProjectsRoot, Clean);
        if (FPaths::FileExists(DirectPath))
        {
            OutFilePath = DirectPath;
            return true;
        }

        TArray<FString> JsonFiles;
        IFileManager::Get().FindFilesRecursive(JsonFiles, *ProjectsRoot, TEXT("*.json"), true, false);
        static const TCHAR* ImageExts[] = { TEXT(".png"), TEXT(".jpg"), TEXT(".jpeg"), TEXT(".bmp"), TEXT(".tga") };

        for (const FString& JsonFile : JsonFiles)
        {
            FString JsonText;
            if (!FFileHelper::LoadFileToString(JsonText, *JsonFile)) continue;
            if (!JsonText.Contains(Clean, ESearchCase::IgnoreCase)) continue;

            const FString BaseNoExt = FPaths::ChangeExtension(JsonFile, TEXT(""));
            for (const TCHAR* Ext : ImageExts)
            {
                const FString Candidate = BaseNoExt + Ext;
                if (FPaths::FileExists(Candidate))
                {
                    OutFilePath = Candidate;
                    return true;
                }
            }
        }
        return false;
    }

    static bool TryReadJsonColor(const TSharedPtr<FJsonObject>& Obj, const TCHAR* FieldName, FLinearColor& OutColor)
    {
        const TArray<TSharedPtr<FJsonValue>>* ColorArr = nullptr;
        if (Obj->TryGetArrayField(FieldName, ColorArr) && ColorArr && ColorArr->Num() >= 3)
        {
            const float R = static_cast<float>((*ColorArr)[0]->AsNumber());
            const float G = static_cast<float>((*ColorArr)[1]->AsNumber());
            const float B = static_cast<float>((*ColorArr)[2]->AsNumber());
            const float A = ColorArr->Num() >= 4 ? static_cast<float>((*ColorArr)[3]->AsNumber()) : 1.0f;
            OutColor = FLinearColor(R, G, B, A);
            return true;
        }

        const TSharedPtr<FJsonObject>* ColorObj = nullptr;
        if (Obj->TryGetObjectField(FieldName, ColorObj) && ColorObj && ColorObj->IsValid())
        {
            double R = 1.0, G = 1.0, B = 1.0, A = 1.0;
            (*ColorObj)->TryGetNumberField(TEXT("R"), R);
            (*ColorObj)->TryGetNumberField(TEXT("G"), G);
            (*ColorObj)->TryGetNumberField(TEXT("B"), B);
            (*ColorObj)->TryGetNumberField(TEXT("A"), A);
            OutColor = FLinearColor(static_cast<float>(R), static_cast<float>(G), static_cast<float>(B), static_cast<float>(A));
            return true;
        }
        return false;
    }

    static bool TryReadJsonVector(const TSharedPtr<FJsonObject>& Obj, const TCHAR* FieldName, FVector& OutVec)
    {
        const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
        if (Obj->TryGetArrayField(FieldName, Arr) && Arr && Arr->Num() >= 3)
        {
            OutVec = FVector((*Arr)[0]->AsNumber(), (*Arr)[1]->AsNumber(), (*Arr)[2]->AsNumber());
            return true;
        }
        const TSharedPtr<FJsonObject>* VecObj = nullptr;
        if (Obj->TryGetObjectField(FieldName, VecObj) && VecObj && VecObj->IsValid())
        {
            double X = 0.0, Y = 0.0, Z = 0.0;
            (*VecObj)->TryGetNumberField(TEXT("X"), X);
            (*VecObj)->TryGetNumberField(TEXT("Y"), Y);
            (*VecObj)->TryGetNumberField(TEXT("Z"), Z);
            OutVec = FVector(X, Y, Z);
            return true;
        }
        return false;
    }
}

UV3DEffectSubsystem* UV3DEffectSubsystem::Get(const UObject* WorldContextObject)
{
    UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
    return IsValid(World) ? World->GetSubsystem<UV3DEffectSubsystem>() : nullptr;
}

void UV3DEffectSubsystem::Deinitialize()
{
    StopAllEffects();
    SystemCache.Empty();
    MaterialCache.Empty();
    DynamicMaterialCache.Empty();
    TextureCache.Empty();
    ImagePathCache.Empty();
    NextEffectId = 1;
    Super::Deinitialize();
}

float UV3DEffectSubsystem::ParseShapeModeString(const FString& ShapeName)
{
    const FString Clean = ShapeName.TrimStartAndEnd();
    if (Clean.Equals(TEXT("flare"), ESearchCase::IgnoreCase)
        || Clean.Equals(TEXT("spark"), ESearchCase::IgnoreCase)
        || Clean.Equals(TEXT("star"), ESearchCase::IgnoreCase))
    {
        return 1.0f;
    }
    if (Clean.Equals(TEXT("ring"), ESearchCase::IgnoreCase)
        || Clean.Equals(TEXT("shockwave"), ESearchCase::IgnoreCase))
    {
        return 2.0f;
    }
    if (Clean.Equals(TEXT("disc"), ESearchCase::IgnoreCase)
        || Clean.Equals(TEXT("hard"), ESearchCase::IgnoreCase)
        || Clean.Equals(TEXT("droplet"), ESearchCase::IgnoreCase))
    {
        return 3.0f;
    }
    return 0.0f;
}

bool UV3DEffectSubsystem::ParseEffectJson(const TSharedPtr<FJsonObject>& Obj, FV3DEffectSpawnRequest& OutRequest)
{
    if (!Obj.IsValid()) return false;

    FString StrVal;
    if (Obj->TryGetStringField(TEXT("System"), StrVal) && !StrVal.IsEmpty())
    {
        OutRequest.SystemPath = StrVal.TrimStartAndEnd();
    }
    if (Obj->TryGetStringField(TEXT("Material"), StrVal) && !StrVal.IsEmpty())
    {
        OutRequest.MaterialPath = StrVal.TrimStartAndEnd();
    }
    if (Obj->TryGetStringField(TEXT("Texture"), StrVal))
    {
        OutRequest.TextureRef = StrVal.TrimStartAndEnd();
    }

    double NumVal = 0.0;
    if (Obj->TryGetNumberField(TEXT("Size"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.Size = FMath::Clamp(static_cast<float>(NumVal), 0.5f, 2000.0f);
    }
    if (Obj->TryGetNumberField(TEXT("SizeEnd"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.SizeEnd = FMath::Clamp(static_cast<float>(NumVal), 0.0f, 4000.0f);
    }
    if (Obj->TryGetNumberField(TEXT("Duration"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.Duration = FMath::Clamp(static_cast<float>(NumVal), 0.02f, 60.0f);
    }
    if (Obj->TryGetNumberField(TEXT("Count"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.Count = FMath::Clamp(FMath::RoundToInt(NumVal), 0, 2000);
    }
    if (Obj->TryGetNumberField(TEXT("SpawnRate"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.SpawnRate = FMath::Clamp(static_cast<float>(NumVal), 0.0f, 2000.0f);
    }
    if (Obj->TryGetNumberField(TEXT("SpawnRadius"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.SpawnRadius = FMath::Clamp(static_cast<float>(NumVal), 0.0f, 5000.0f);
    }
    if (Obj->TryGetNumberField(TEXT("Speed"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.Speed = FMath::Clamp(static_cast<float>(NumVal), 0.0f, 10000.0f);
    }
    if (Obj->TryGetNumberField(TEXT("Gravity"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.Gravity = FMath::Clamp(static_cast<float>(NumVal), -5000.0f, 5000.0f);
    }
    if (Obj->TryGetNumberField(TEXT("Scale"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.Scale = FMath::Clamp(static_cast<float>(NumVal), 0.05f, 50.0f);
    }
    if (Obj->TryGetNumberField(TEXT("Spread"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.Spread = FMath::Clamp(static_cast<float>(NumVal), 0.0f, 180.0f);
    }
    if (Obj->TryGetNumberField(TEXT("Drag"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.Drag = FMath::Clamp(static_cast<float>(NumVal), 0.0f, 50.0f);
    }
    if (Obj->TryGetNumberField(TEXT("RotationRate"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.RotationRate = FMath::Clamp(static_cast<float>(NumVal), -1440.0f, 1440.0f);
    }
    bool bLoopVal = false;
    if (Obj->TryGetBoolField(TEXT("Loop"), bLoopVal))
    {
        OutRequest.bLoop = bLoopVal;
    }
    if (Obj->TryGetNumberField(TEXT("Emissive"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.Emissive = FMath::Clamp(static_cast<float>(NumVal), 0.0f, 100.0f);
    }
    if (Obj->TryGetNumberField(TEXT("Opacity"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.Opacity = FMath::Clamp(static_cast<float>(NumVal), 0.0f, 1.0f);
    }
    if (Obj->TryGetNumberField(TEXT("Softness"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.Softness = FMath::Clamp(static_cast<float>(NumVal), 0.1f, 16.0f);
    }
    if (Obj->TryGetNumberField(TEXT("Shape"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.Shape = FMath::Clamp(static_cast<float>(NumVal), 0.0f, 3.0f);
    }
    else if (Obj->TryGetStringField(TEXT("Shape"), StrVal) && !StrVal.IsEmpty())
    {
        OutRequest.Shape = ParseShapeModeString(StrVal);
    }
    if (Obj->TryGetNumberField(TEXT("DepthFade"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.DepthFade = FMath::Clamp(static_cast<float>(NumVal), 0.0f, 500.0f);
    }
    if (Obj->TryGetNumberField(TEXT("ScrollU"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.ScrollU = FMath::Clamp(static_cast<float>(NumVal), -20.0f, 20.0f);
    }
    if (Obj->TryGetNumberField(TEXT("ScrollV"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.ScrollV = FMath::Clamp(static_cast<float>(NumVal), -20.0f, 20.0f);
    }
    if (Obj->TryGetNumberField(TEXT("UVScaleU"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.UVScaleU = FMath::Clamp(static_cast<float>(NumVal), 0.05f, 32.0f);
    }
    if (Obj->TryGetNumberField(TEXT("UVScaleV"), NumVal) && FMath::IsFinite(NumVal))
    {
        OutRequest.UVScaleV = FMath::Clamp(static_cast<float>(NumVal), 0.05f, 32.0f);
    }

    V3DEffectPrivate::TryReadJsonVector(Obj, TEXT("Velocity"), OutRequest.Velocity);
    V3DEffectPrivate::TryReadJsonColor(Obj, TEXT("Color"), OutRequest.Color);
    if (V3DEffectPrivate::TryReadJsonColor(Obj, TEXT("ColorEnd"), OutRequest.ColorEnd))
    {
        OutRequest.bHasColorEnd = true;
    }

    const TSharedPtr<FJsonObject>* ScalarsObj = nullptr;
    if (Obj->TryGetObjectField(TEXT("Scalars"), ScalarsObj) && ScalarsObj && ScalarsObj->IsValid())
    {
        for (const auto& Pair : (*ScalarsObj)->Values)
        {
            double Val = 0.0;
            if (Pair.Value.IsValid() && Pair.Value->TryGetNumber(Val) && FMath::IsFinite(Val))
            {
                OutRequest.ScalarParams.Add(FName(*Pair.Key), static_cast<float>(Val));
            }
        }
    }

    const TSharedPtr<FJsonObject>* VectorsObj = nullptr;
    if (Obj->TryGetObjectField(TEXT("Vectors"), VectorsObj) && VectorsObj && VectorsObj->IsValid())
    {
        for (const auto& Pair : (*VectorsObj)->Values)
        {
            FLinearColor VecColor = FLinearColor::White;
            if (V3DEffectPrivate::TryReadJsonColor(*VectorsObj, *Pair.Key, VecColor))
            {
                OutRequest.VectorParams.Add(FName(*Pair.Key), VecColor);
            }
        }
    }

    return true;
}

UNiagaraSystem* UV3DEffectSubsystem::ResolveNiagaraSystem(const FString& OverridePath)
{
    const FString Key = OverridePath.TrimStartAndEnd();
    if (const TObjectPtr<UNiagaraSystem>* Cached = SystemCache.Find(Key))
    {
        if (IsValid(Cached->Get())) return Cached->Get();
    }

    UNiagaraSystem* Loaded = nullptr;
    if (!Key.IsEmpty())
    {
        Loaded = LoadObject<UNiagaraSystem>(nullptr, *Key);
    }
    else
    {
        if (const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
        {
            Loaded = Registry->ResolveVFXSystem();
        }
        if (!IsValid(Loaded))
        {
            Loaded = LoadObject<UNiagaraSystem>(nullptr, V3DEffectPrivate::DefaultVFXSystemPath);
        }
    }

    if (IsValid(Loaded))
    {
        SystemCache.Add(Key, Loaded);
    }
    return Loaded;
}

UMaterialInterface* UV3DEffectSubsystem::ResolveBaseMaterial(const FString& OverridePath)
{
    const FString Key = OverridePath.TrimStartAndEnd();
    if (const TObjectPtr<UMaterialInterface>* Cached = MaterialCache.Find(Key))
    {
        if (IsValid(Cached->Get())) return Cached->Get();
    }

    UMaterialInterface* Loaded = nullptr;
    if (!Key.IsEmpty())
    {
        Loaded = LoadObject<UMaterialInterface>(nullptr, *Key);
    }
    else
    {
        if (const UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
        {
            Loaded = Registry->ResolveVFXMaterial();
        }
        if (!IsValid(Loaded))
        {
            Loaded = LoadObject<UMaterialInterface>(nullptr, V3DEffectPrivate::DefaultVFXMaterialPath);
        }
    }

    if (IsValid(Loaded))
    {
        MaterialCache.Add(Key, Loaded);
    }
    return Loaded;
}

UMaterialInstanceDynamic* UV3DEffectSubsystem::ResolveDynamicMaterial(
    UMaterialInterface* BaseMaterial,
    UTexture2D* Texture,
    const FV3DEffectSpawnRequest& Request)
{
    if (!IsValid(BaseMaterial)) return nullptr;

    uint64 Hash = 1469598103934665603ULL;
    Hash = V3DEffectPrivate::HashMix64(Hash, reinterpret_cast<uintptr_t>(BaseMaterial));
    Hash = V3DEffectPrivate::HashMix64(Hash, reinterpret_cast<uintptr_t>(Texture));
    Hash = V3DEffectPrivate::HashColor(Hash, Request.Color);
    Hash = V3DEffectPrivate::HashQuantizedFloat(Hash, Request.Emissive);
    Hash = V3DEffectPrivate::HashQuantizedFloat(Hash, Request.Opacity);
    Hash = V3DEffectPrivate::HashQuantizedFloat(Hash, Request.Softness);
    Hash = V3DEffectPrivate::HashQuantizedFloat(Hash, Request.Shape);
    Hash = V3DEffectPrivate::HashQuantizedFloat(Hash, Request.DepthFade);
    Hash = V3DEffectPrivate::HashQuantizedFloat(Hash, Request.ScrollU);
    Hash = V3DEffectPrivate::HashQuantizedFloat(Hash, Request.ScrollV);
    Hash = V3DEffectPrivate::HashQuantizedFloat(Hash, Request.UVScaleU);
    Hash = V3DEffectPrivate::HashQuantizedFloat(Hash, Request.UVScaleV);

    uint64 CustomHash = 0;
    for (const auto& Pair : Request.ScalarParams)
    {
        uint64 EntryHash = GetTypeHash(Pair.Key);
        EntryHash = V3DEffectPrivate::HashQuantizedFloat(EntryHash, Pair.Value);
        CustomHash ^= EntryHash;
    }
    for (const auto& Pair : Request.VectorParams)
    {
        uint64 EntryHash = GetTypeHash(Pair.Key);
        EntryHash = V3DEffectPrivate::HashColor(EntryHash, Pair.Value);
        CustomHash ^= EntryHash;
    }
    Hash = V3DEffectPrivate::HashMix64(Hash, CustomHash);

    if (const TObjectPtr<UMaterialInstanceDynamic>* Cached = DynamicMaterialCache.Find(Hash))
    {
        if (IsValid(Cached->Get())) return Cached->Get();
    }

    UMaterialInstanceDynamic* MID = UMaterialInstanceDynamic::Create(BaseMaterial, this);
    if (!IsValid(MID)) return nullptr;

    MID->SetVectorParameterValue(TEXT("TintColor"), Request.Color);
    MID->SetScalarParameterValue(TEXT("EmissiveIntensity"), FMath::Clamp(Request.Emissive, 0.0f, 100.0f));
    MID->SetScalarParameterValue(TEXT("Opacity"), FMath::Clamp(Request.Opacity, 0.0f, 1.0f));
    MID->SetScalarParameterValue(TEXT("Softness"), FMath::Clamp(Request.Softness, 0.1f, 16.0f));
    MID->SetScalarParameterValue(TEXT("ShapeMode"), FMath::Clamp(Request.Shape, 0.0f, 3.0f));
    MID->SetScalarParameterValue(TEXT("DepthFadeDistance"), FMath::Clamp(Request.DepthFade, 0.0f, 500.0f));
    MID->SetScalarParameterValue(TEXT("ScrollSpeedU"), FMath::Clamp(Request.ScrollU, -20.0f, 20.0f));
    MID->SetScalarParameterValue(TEXT("ScrollSpeedV"), FMath::Clamp(Request.ScrollV, -20.0f, 20.0f));
    MID->SetScalarParameterValue(TEXT("UVScaleU"), FMath::Clamp(Request.UVScaleU, 0.05f, 32.0f));
    MID->SetScalarParameterValue(TEXT("UVScaleV"), FMath::Clamp(Request.UVScaleV, 0.05f, 32.0f));
    MID->SetScalarParameterValue(TEXT("UseTexture"), IsValid(Texture) ? 1.0f : 0.0f);
    if (IsValid(Texture))
    {
        MID->SetTextureParameterValue(TEXT("BaseTexture"), Texture);
    }

    for (const auto& Pair : Request.ScalarParams)
    {
        if (!Pair.Key.IsNone() && FMath::IsFinite(Pair.Value))
        {
            MID->SetScalarParameterValue(Pair.Key, Pair.Value);
        }
    }
    for (const auto& Pair : Request.VectorParams)
    {
        if (!Pair.Key.IsNone())
        {
            MID->SetVectorParameterValue(Pair.Key, Pair.Value);
        }
    }

    if (DynamicMaterialCache.Num() >= MaxCachedDynamicMaterials)
    {
        DynamicMaterialCache.Reset();
    }
    DynamicMaterialCache.Add(Hash, MID);
    return MID;
}

UTexture2D* UV3DEffectSubsystem::ResolveEffectTexture(const FString& TextureRef)
{
    const FString Key = TextureRef.TrimStartAndEnd();
    if (Key.IsEmpty()) return nullptr;

    if (const TObjectPtr<UTexture2D>* Cached = TextureCache.Find(Key))
    {
        if (IsValid(Cached->Get())) return Cached->Get();
    }

    UTexture2D* Loaded = nullptr;
    if (Key.StartsWith(TEXT("/Game/")) || Key.StartsWith(TEXT("/Engine/")) || Key.StartsWith(TEXT("/V3DRuntime/")))
    {
        Loaded = LoadObject<UTexture2D>(nullptr, *Key);
    }
    else
    {
        FString FilePath;
        if (const FString* CachedPath = ImagePathCache.Find(Key))
        {
            FilePath = *CachedPath;
        }
        else
        {
            if (V3DEffectPrivate::TryFindProjectImageFile(Key, FilePath))
            {
                ImagePathCache.Add(Key, FilePath);
            }
            else
            {
                ImagePathCache.Add(Key, FString());
            }
        }

        if (!FilePath.IsEmpty())
        {
            TArray<uint8> Bytes;
            if (FFileHelper::LoadFileToArray(Bytes, *FilePath))
            {
                Loaded = V3DEffectPrivate::CreateTextureFromImageBytes(Bytes);
            }
        }
    }

    if (IsValid(Loaded))
    {
        if (TextureCache.Num() >= MaxCachedTextures)
        {
            TextureCache.Reset();
        }
        TextureCache.Add(Key, Loaded);
    }
    return Loaded;
}

void UV3DEffectSubsystem::ApplyRequestToComponent(UNiagaraComponent* Comp, const FV3DEffectSpawnRequest& Request)
{
    if (!IsValid(Comp)) return;

    const float SafeSize = FMath::Clamp(Request.Size, 0.5f, 2000.0f);
    const float SafeSizeEnd = Request.SizeEnd >= 0.0f ? FMath::Clamp(Request.SizeEnd, 0.0f, 4000.0f) : SafeSize;
    const float SafeScale = FMath::IsFinite(Request.Scale) ? FMath::Clamp(Request.Scale, 0.05f, 50.0f) : 1.0f;
    const FLinearColor EndColor = Request.bHasColorEnd ? Request.ColorEnd : Request.Color;

    UTexture2D* Tex = Request.TextureRef.IsEmpty() ? nullptr : ResolveEffectTexture(Request.TextureRef);
    if (UMaterialInterface* BaseMat = ResolveBaseMaterial(Request.MaterialPath))
    {
        if (UMaterialInstanceDynamic* MID = ResolveDynamicMaterial(BaseMat, Tex, Request))
        {
            Comp->SetVariableMaterial(TEXT("User.VFXMaterial"), MID);
        }
    }

    Comp->SetVariableFloat(TEXT("User.SpriteSize"), SafeSize);
    Comp->SetVariableFloat(TEXT("User.EndSpriteSize"), SafeSizeEnd);
    Comp->SetVariableFloat(TEXT("User.Lifetime"), FMath::Clamp(Request.Duration, 0.02f, 60.0f));
    Comp->SetVariableInt(TEXT("User.SpawnCount"), FMath::Clamp(Request.Count, 0, 2000));
    Comp->SetVariableFloat(TEXT("User.SpawnRate"), FMath::Clamp(Request.SpawnRate, 0.0f, 2000.0f));
    Comp->SetVariableFloat(TEXT("User.SpawnRadius"), FMath::Clamp(Request.SpawnRadius, 0.0f, 5000.0f));
    Comp->SetVariableLinearColor(TEXT("User.Color"), Request.Color);
    Comp->SetVariableLinearColor(TEXT("User.ColorEnd"), EndColor);
    Comp->SetVariableVec3(TEXT("User.Velocity"), Request.Velocity.ContainsNaN() ? FVector::ZeroVector : Request.Velocity);
    Comp->SetVariableFloat(TEXT("User.Speed"), FMath::Clamp(Request.Speed, 0.0f, 10000.0f));
    Comp->SetVariableFloat(TEXT("User.Gravity"), FMath::Clamp(Request.Gravity, -5000.0f, 5000.0f));
    Comp->SetVariableFloat(TEXT("User.Scale"), SafeScale);
    Comp->SetVariableFloat(TEXT("User.SpreadAngle"), FMath::Clamp(Request.Spread, 0.0f, 180.0f));
    Comp->SetVariableFloat(TEXT("User.Drag"), FMath::Clamp(Request.Drag, 0.0f, 50.0f));
    Comp->SetVariableFloat(TEXT("User.RotationRate"), FMath::Clamp(Request.RotationRate, -1440.0f, 1440.0f));
    Comp->SetVariableFloat(TEXT("User.Loop"), Request.bLoop ? 1.0f : 0.0f);
    Comp->SetVariableFloat(TEXT("User.Emissive"), FMath::Clamp(Request.Emissive, 0.0f, 100.0f));
    Comp->SetVariableFloat(TEXT("User.Opacity"), FMath::Clamp(Request.Opacity, 0.0f, 1.0f));
    Comp->SetVariableFloat(TEXT("User.Softness"), FMath::Clamp(Request.Softness, 0.1f, 16.0f));
    Comp->SetVariableFloat(TEXT("User.ShapeMode"), FMath::Clamp(Request.Shape, 0.0f, 3.0f));

    if (IsValid(Tex))
    {
        UNiagaraFunctionLibrary::SetTextureObject(Comp, TEXT("User.ParticleTexture"), Tex);
    }

    // GPUCompute Sim requires explicit fixed bounds so particles are never culled prematurely.
    const float MaxParticleSize = FMath::Max(SafeSize, SafeSizeEnd);
    const float TravelExtent = FMath::Clamp(Request.Speed, 0.0f, 10000.0f) * FMath::Clamp(Request.Duration, 0.02f, 60.0f);
    const float VelocityExtent = Request.Velocity.ContainsNaN() ? 0.0f : static_cast<float>(Request.Velocity.Size()) * FMath::Clamp(Request.Duration, 0.02f, 60.0f);
    const float BoundExtent = FMath::Clamp(
        (FMath::Max3(Request.SpawnRadius + MaxParticleSize * 2.0f, TravelExtent, VelocityExtent) + 250.0f) * SafeScale,
        300.0f,
        10000.0f);
    Comp->SetSystemFixedBounds(FBox(FVector(-BoundExtent), FVector(BoundExtent)));
}

void UV3DEffectSubsystem::PruneFinishedEffects()
{
    ActiveEffects.RemoveAll([](const FActiveEffectEntry& Entry)
    {
        const UNiagaraComponent* Comp = Entry.Component.Get();
        return !IsValid(Comp) || Comp->IsComplete() || !Comp->IsActive();
    });
}

int32 UV3DEffectSubsystem::SpawnEffect(const FV3DEffectSpawnRequest& Request)
{
    UWorld* World = GetWorld();
    if (!IsValid(World) || World->GetNetMode() == NM_DedicatedServer) return 0;
    if (Request.Location.ContainsNaN()) return 0;

    UNiagaraSystem* System = ResolveNiagaraSystem(Request.SystemPath);
    if (!IsValid(System)) return 0;

    PruneFinishedEffects();
    while (ActiveEffects.Num() >= MaxActiveEffects)
    {
        if (UNiagaraComponent* Oldest = ActiveEffects[0].Component.Get())
        {
            Oldest->DeactivateImmediate();
        }
        ActiveEffects.RemoveAt(0);
    }

    const float SafeScale = FMath::IsFinite(Request.Scale) ? FMath::Clamp(Request.Scale, 0.05f, 50.0f) : 1.0f;
    UNiagaraComponent* Comp = UNiagaraFunctionLibrary::SpawnSystemAtLocation(
        World,
        System,
        Request.Location,
        Request.Rotation,
        FVector(SafeScale),
        !Request.bLoop,
        true,
        Request.bLoop ? ENCPoolMethod::None : ENCPoolMethod::AutoRelease,
        true);
    if (!IsValid(Comp)) return 0;

    ApplyRequestToComponent(Comp, Request);

    const int32 HandleId = NextEffectId++;
    if (NextEffectId <= 0) NextEffectId = 1;
    ActiveEffects.Add({ HandleId, Comp });
    return HandleId;
}

bool UV3DEffectSubsystem::UpdateEffect(
    int32 EffectId,
    const FV3DEffectSpawnRequest& Request,
    bool bUpdateLocation,
    bool bUpdateRotation)
{
    if (EffectId <= 0) return false;
    PruneFinishedEffects();
    for (const FActiveEffectEntry& Entry : ActiveEffects)
    {
        if (Entry.Id != EffectId) continue;
        UNiagaraComponent* Comp = Entry.Component.Get();
        if (!IsValid(Comp)) return false;

        if (bUpdateLocation && !Request.Location.ContainsNaN())
        {
            Comp->SetWorldLocation(Request.Location);
        }
        if (bUpdateRotation)
        {
            Comp->SetWorldRotation(Request.Rotation);
        }
        const float SafeScale = FMath::IsFinite(Request.Scale) ? FMath::Clamp(Request.Scale, 0.05f, 50.0f) : 1.0f;
        Comp->SetWorldScale3D(FVector(SafeScale));
        ApplyRequestToComponent(Comp, Request);
        return true;
    }
    return false;
}

bool UV3DEffectSubsystem::StopEffect(int32 EffectId, bool bImmediate)
{
    if (EffectId <= 0) return false;
    for (int32 i = ActiveEffects.Num() - 1; i >= 0; --i)
    {
        if (ActiveEffects[i].Id != EffectId) continue;
        if (UNiagaraComponent* Comp = ActiveEffects[i].Component.Get())
        {
            if (bImmediate)
            {
                Comp->DeactivateImmediate();
                Comp->DestroyComponent();
            }
            else
            {
                Comp->Deactivate();
                Comp->SetAutoDestroy(true);
            }
        }
        ActiveEffects.RemoveAtSwap(i);
        return true;
    }
    return false;
}

bool UV3DEffectSubsystem::IsEffectActive(int32 EffectId)
{
    if (EffectId <= 0) return false;
    PruneFinishedEffects();
    for (const FActiveEffectEntry& Entry : ActiveEffects)
    {
        if (Entry.Id == EffectId)
        {
            const UNiagaraComponent* Comp = Entry.Component.Get();
            return IsValid(Comp) && Comp->IsActive() && !Comp->IsComplete();
        }
    }
    return false;
}

void UV3DEffectSubsystem::StopAllEffects()
{
    for (const FActiveEffectEntry& Entry : ActiveEffects)
    {
        if (UNiagaraComponent* Comp = Entry.Component.Get())
        {
            Comp->DeactivateImmediate();
            Comp->DestroyComponent();
        }
    }
    ActiveEffects.Empty();
}
