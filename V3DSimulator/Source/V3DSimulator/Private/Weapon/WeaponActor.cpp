// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file WeaponActor.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Weapon/WeaponActor.h"
#include "Character/CharacterController.h"
#include "World/V3DEffectSubsystem.h"
#include "World/WorldEnvironmentSubsystem.h"
#include "System/V3DSoundPlayback.h"
#include "Setting/GameSettings.h"
#include "Components/AudioComponent.h"
#include "Sound/SoundWaveProcedural.h"
#include "System/V3DRuntimePolicy.h"
#include "System/WorldSurfaceSubsystem.h"
#include "Gravity/GravityFieldComponent.h"
#include "System/V3DSimulatorGameInstance.h"
#include "System/V3DSimulatorAssetRegistry.h"

#include "Camera/CameraComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DrawDebugHelpers.h"
#include "Engine/DamageEvents.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Controller.h"
#include "GameFramework/Pawn.h"
#include "Kismet/GameplayStatics.h"
#include "Model/V3DMaterialOverrideUtils.h"
#include "Model/V3DNodeHierarchy.h"
#include "Simulator/RuntimeModelResolver.h"
#include "Setting/GameSettings.h"
#include "System/GameManagerSubSystem.h"
#include "System/V3DRuntimeSafety.h"
#include "System/WorldBakedModelAsset.h"
#include "System/MacroLibrary.h"
#include "System/JsonMetadata.h"
#include "System/SafeFileIO.h"
#include "Weapon/WeaponProjectileActor.h"
#include "glTFRuntimeAsset.h"
#include "glTFRuntimeParser.h"

namespace
{
    constexpr float DefaultWeaponVisualLengthCm = 140.0f;
    constexpr float DefaultWeaponVisualThicknessCm = 14.0f;
    constexpr int64 MaxWeaponConfigBytes = 16ll * 1024ll * 1024ll;
    constexpr int32 MaxRuntimeWeaponNodeCount = 500000;

    FglTFRuntimeStaticMeshConfig MakeWeaponMeshConfig(AWeaponActor* Actor)
    {
        FglTFRuntimeStaticMeshConfig MeshConfig;
        MeshConfig.Outer = Actor;
        MeshConfig.CacheMode = EglTFRuntimeCacheMode::ReadWrite;
        MeshConfig.MaterialsConfig.CacheMode = EglTFRuntimeCacheMode::ReadWrite;
        MeshConfig.MaterialsConfig.bGeneratesMipMaps = false;
        const int32 TextureDimensionLimit = UGameSettings::ResolveMaxTextureResolution(Actor);
        MeshConfig.MaterialsConfig.ImagesConfig.MaxWidth = TextureDimensionLimit;
        MeshConfig.MaterialsConfig.ImagesConfig.MaxHeight = TextureDimensionLimit;
        MeshConfig.MaterialsConfig.ImagesConfig.bCompressMips = false;
        MeshConfig.MaterialsConfig.ImagesConfig.bStreaming = false;
        MeshConfig.MaterialsConfig.bLoadMipMaps = false;
        if (UGameManagerSubSystem* GameManager = UGameManagerSubSystem::GetSubSystem(Actor))
        {
            V3DMaterialOverrideUtils::ApplyOverrides(
                GameManager->GetMaterialDefaultReferences(),
                MeshConfig.MaterialsConfig, 1);
        }
        MeshConfig.MaterialsConfig.ScalarParamsOverrides.Add(
            TEXT("FadeDistance"), v3d_runtime::material_fade_distance(true));
        MeshConfig.bAllowCPUAccess = false;
        MeshConfig.bGenerateStaticMeshDescription = false;
        MeshConfig.bBuildLumenCards = true;
        MeshConfig.bBuildSimpleCollision = false;
        MeshConfig.bBuildComplexCollision = false;
        return MeshConfig;
    }

    bool TryReadVector(const TSharedPtr<FJsonObject>& Object, const TCHAR* FieldName, FVector& Value)
    {
        if (!Object.IsValid())
        {
            return false;
        }

        const TSharedPtr<FJsonObject>* VectorObject = nullptr;
        if (Object->TryGetObjectField(FieldName, VectorObject) && VectorObject && VectorObject->IsValid())
        {
            double X = Value.X;
            double Y = Value.Y;
            double Z = Value.Z;
            (*VectorObject)->TryGetNumberField(TEXT("X"), X);
            (*VectorObject)->TryGetNumberField(TEXT("Y"), Y);
            (*VectorObject)->TryGetNumberField(TEXT("Z"), Z);
            const FVector Parsed(X, Y, Z);
            if (Parsed.ContainsNaN()) return false;
            Value = Parsed;
            return true;
        }

        return false;
    }

    bool TryReadTransform(const TSharedPtr<FJsonObject>& Object, const TCHAR* FieldName, FTransform& Value)
    {
        if (!Object.IsValid())
        {
            return false;
        }

        const TSharedPtr<FJsonObject>* TransformObject = nullptr;
        if (!Object->TryGetObjectField(FieldName, TransformObject) || !TransformObject || !TransformObject->IsValid())
        {
            return false;
        }

        FVector Location = Value.GetLocation();
        FVector Scale = Value.GetScale3D();
        FRotator Rotation = Value.Rotator();

        double X = Location.X;
        double Y = Location.Y;
        double Z = Location.Z;
        double Pitch = Rotation.Pitch;
        double Yaw = Rotation.Yaw;
        double Roll = Rotation.Roll;
        double ScaleX = Scale.X;
        double ScaleY = Scale.Y;
        double ScaleZ = Scale.Z;
        double UniformScale = Scale.X;

        (*TransformObject)->TryGetNumberField(TEXT("X"), X);
        (*TransformObject)->TryGetNumberField(TEXT("Y"), Y);
        (*TransformObject)->TryGetNumberField(TEXT("Z"), Z);
        (*TransformObject)->TryGetNumberField(TEXT("Pitch"), Pitch);
        (*TransformObject)->TryGetNumberField(TEXT("Yaw"), Yaw);
        (*TransformObject)->TryGetNumberField(TEXT("Roll"), Roll);
        if ((*TransformObject)->TryGetNumberField(TEXT("Scale"), UniformScale))
        {
            ScaleX = UniformScale;
            ScaleY = UniformScale;
            ScaleZ = UniformScale;
        }
        (*TransformObject)->TryGetNumberField(TEXT("ScaleX"), ScaleX);
        (*TransformObject)->TryGetNumberField(TEXT("ScaleY"), ScaleY);
        (*TransformObject)->TryGetNumberField(TEXT("ScaleZ"), ScaleZ);

        const FTransform Parsed(FRotator(Pitch, Yaw, Roll), FVector(X, Y, Z), FVector(ScaleX, ScaleY, ScaleZ));
        if (Parsed.ContainsNaN()) return false;
        Value = Parsed;
        return true;
    }

}

AWeaponActor::AWeaponActor()
{
    GravityField = CreateDefaultSubobject<UGravityFieldComponent>(TEXT("GravityField"));
    PrimaryActorTick.bCanEverTick = false;
    bReplicates = true;
    SetReplicateMovement(true);

    Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
    SetRootComponent(Root);
    ProjectileClass = AWeaponProjectileActor::StaticClass();
}

void AWeaponActor::ResolveProjectileClass()
{
    UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    if (!IsValid(Registry))
    {
        if (!ProjectileClass)
        {
            ProjectileClass = AWeaponProjectileActor::StaticClass();
        }
        return;
    }

    UClass* ResolvedProjectileClass = Registry->WeaponProjectileActorClass.IsNull()
        ? nullptr : Registry->WeaponProjectileActorClass.LoadSynchronous();
    if (FV3DRuntimeSafety::IsInstantiableClass(ResolvedProjectileClass, AWeaponProjectileActor::StaticClass()))
    {
        ProjectileClass = ResolvedProjectileClass;
    }
    else if (!ProjectileClass)
    {
        ProjectileClass = AWeaponProjectileActor::StaticClass();
    }
}

void AWeaponActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    ReleaseRuntimeResources();
    Super::EndPlay(EndPlayReason);
}

void AWeaponActor::Destroyed()
{
    ReleaseRuntimeResources();
    Super::Destroyed();
}

bool AWeaponActor::EquipFromModel(const FString& InModelReference, USceneComponent* AttachTarget)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("AWeaponActor::EquipFromModel must run on the game thread")))
    {
        return false;
    }

    // This actor can be reused when the toolbar selection changes. Release the prior baked facade
    // before assigning a new one; otherwise its manifest and weak dependency cache survive until a
    // later GC cycle even though the old weapon is no longer visible.
    ClearLoadedComponents();
    BakedAsset = nullptr;
    Config = FWeaponConfig();
    FResolvedRuntimeModel Model;
    FString ResolveError;
    const bool bResolved = FRuntimeModelResolver::Resolve(
        this, InModelReference, Model, ResolveError)
        && Model.Definition.ModelType == EModelDefinitionType::Dynamic
        && Model.Definition.IsWeapon();
    ModelReference = bResolved ? Model.Reference : FString();
    bRuntimeResourcesReleased = false;

    if (bResolved)
    {
        if (!LoadConfigJson(Model.DefinitionJson)) return false;
    }
    else
    {
        UE_LOG(LogTemp, Warning,
            TEXT("WeaponActor: built weapon model rejected. Reference=%s Reason=%s"),
            *InModelReference, *ResolveError);
    }

    const bool bLoadedVisual = bResolved && LoadWeaponMesh(Model);
    if (!bLoadedVisual && !CreateDefaultBoxMesh())
    {
        return false;
    }

    AttachToTarget(AttachTarget);
    return true;
}

bool AWeaponActor::EquipDefault(USceneComponent* AttachTarget)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("AWeaponActor::EquipDefault must run on the game thread")))
    {
        return false;
    }

    Config = FWeaponConfig();
    ModelReference.Reset();
    bRuntimeResourcesReleased = false;
    if (!CreateDefaultBoxMesh())
    {
        return false;
    }

    AttachToTarget(AttachTarget);
    return true;
}

bool AWeaponActor::LoadConfigJson(const FString& DefinitionJson)
{
    FSafeJsonLimits Limits;
    Limits.MaxFileBytes = MaxWeaponConfigBytes;
    Limits.MaxDepth = 32;
    Limits.MaxValues = 100000;
    Limits.MaxContainerEntries = 50000;
    Limits.MaxStringCharacters = 1024 * 1024;
    Limits.bAllowBackupRecovery = false;

    const FSafeJsonLoadResult LoadResult = FSafeFileIO::ParseJsonText(
        DefinitionJson, TEXT(".v3d weapon definition"), Limits);
    if (!LoadResult.IsSuccess())
    {
        UE_LOG(LogTemp, Warning,
            TEXT("WeaponActor: embedded definition JSON was not loaded. Reason=%s"),
            *LoadResult.Error);
        return false;
    }

    const TSharedPtr<FJsonObject>& RootObject = LoadResult.JsonObject;
    if (!V3DSimulatorJsonMetadata::IsSupportedVersion(RootObject))
    {
        return false;
    }

    FGravityFieldSettings FieldSettings;
    FString FieldError;
    if (!FGravityFieldSettings::ReadJson(RootObject, FieldSettings, FieldError)) return false;
    GravityField->ApplyModelSettings(FieldSettings);

    Config.Version = V3DSimulatorJsonMetadata::SchemaVersion;

    FString SocketName;
    const bool bHasDirectSocket = RootObject->TryGetStringField(TEXT("AttachSocketName"), SocketName) && !SocketName.IsEmpty();
    if (bHasDirectSocket)
    {
        Config.AttachSocketName = FName(SocketName);
    }

    const bool bHasDirectHold = TryReadTransform(RootObject, TEXT("HoldTransform"), Config.HoldTransform);
    const TSharedPtr<FJsonObject>* InteractionObj = nullptr;
    if ((!bHasDirectSocket || !bHasDirectHold) && RootObject->TryGetObjectField(TEXT("EquipmentInteraction"), InteractionObj)
        && InteractionObj && InteractionObj->IsValid())
    {
        const TSharedPtr<FJsonObject>* GripObj = nullptr;
        if ((*InteractionObj)->TryGetObjectField(TEXT("RightGrip"), GripObj) && GripObj && GripObj->IsValid())
        {
            FString GripSocket;
            if (!bHasDirectSocket && (*GripObj)->TryGetStringField(TEXT("CharacterSocket"), GripSocket) && !GripSocket.IsEmpty())
            {
                Config.AttachSocketName = FName(GripSocket);
            }
            if (!bHasDirectHold)
            {
                TryReadTransform(*GripObj, TEXT("AttachmentOffset"), Config.HoldTransform);
            }
        }
    }
    TryReadTransform(RootObject, TEXT("RightHandIK"), Config.RightHandIK);
    TryReadTransform(RootObject, TEXT("LeftHandIK"), Config.LeftHandIK);
    TryReadVector(RootObject, TEXT("MuzzleOffset"), Config.MuzzleOffset);

    RootObject->TryGetNumberField(TEXT("Range"), Config.Range);
    RootObject->TryGetNumberField(TEXT("Damage"), Config.Damage);
    RootObject->TryGetNumberField(TEXT("ImpactImpulse"), Config.ImpactImpulse);
    RootObject->TryGetNumberField(TEXT("FireInterval"), Config.FireInterval);
    RootObject->TryGetNumberField(TEXT("TraceRadius"), Config.TraceRadius);
    RootObject->TryGetNumberField(TEXT("ProjectileSpeed"), Config.ProjectileSpeed);
    RootObject->TryGetNumberField(TEXT("ProjectileLifeSeconds"), Config.ProjectileLifeSeconds);
    RootObject->TryGetBoolField(TEXT("bRequiresAim"), Config.bRequiresAim);
    RootObject->TryGetBoolField(TEXT("bProjectile"), Config.bProjectile);

    Config.Range = FMath::IsFinite(Config.Range) ? FMath::Clamp(Config.Range, 1.0f, 100000000.0f) : 20000.0f;
    Config.Damage = FMath::IsFinite(Config.Damage) ? FMath::Clamp(Config.Damage, 0.0f, 10000000.0f) : 20.0f;
    Config.ImpactImpulse = FMath::IsFinite(Config.ImpactImpulse) ? FMath::Clamp(Config.ImpactImpulse, 0.0f, 1000000000.0f) : 24000.0f;
    Config.FireInterval = FMath::IsFinite(Config.FireInterval) ? FMath::Clamp(Config.FireInterval, 0.01f, 3600.0f) : 0.12f;
    Config.TraceRadius = FMath::IsFinite(Config.TraceRadius) ? FMath::Clamp(Config.TraceRadius, 0.0f, 100000.0f) : 0.0f;
    Config.ProjectileSpeed = FMath::IsFinite(Config.ProjectileSpeed) ? FMath::Clamp(Config.ProjectileSpeed, 100.0f, 10000000.0f) : 6500.0f;
    Config.ProjectileLifeSeconds = FMath::IsFinite(Config.ProjectileLifeSeconds) ? FMath::Clamp(Config.ProjectileLifeSeconds, 0.1f, 3600.0f) : 5.0f;

    RootObject->TryGetStringField(TEXT("FireSound"), Config.FireSound);
    Config.FireSound.TrimStartAndEndInline();

    RootObject->TryGetNumberField(TEXT("TracerThickness"), Config.TracerThickness);
    RootObject->TryGetNumberField(TEXT("TracerDuration"), Config.TracerDuration);
    Config.TracerThickness = FMath::IsFinite(Config.TracerThickness) ? FMath::Clamp(Config.TracerThickness, 0.05f, 10.0f) : 0.35f;
    Config.TracerDuration = FMath::IsFinite(Config.TracerDuration) ? FMath::Clamp(Config.TracerDuration, 0.01f, 2.0f) : 0.055f;

    const TArray<TSharedPtr<FJsonValue>>* TracerColorArr = nullptr;
    if (RootObject->TryGetArrayField(TEXT("TracerColor"), TracerColorArr) && TracerColorArr && TracerColorArr->Num() >= 3)
    {
        Config.TracerColor = FLinearColor(
            static_cast<float>((*TracerColorArr)[0]->AsNumber()),
            static_cast<float>((*TracerColorArr)[1]->AsNumber()),
            static_cast<float>((*TracerColorArr)[2]->AsNumber()),
            TracerColorArr->Num() >= 4 ? static_cast<float>((*TracerColorArr)[3]->AsNumber()) : 1.0f);
    }

    Config.bHasMuzzleEffect = false;
    Config.MuzzleEffect = FV3DEffectSpawnRequest();
    Config.MuzzleEffect.Shape = 1.0f;
    Config.MuzzleEffect.Size = 14.0f;
    Config.MuzzleEffect.Duration = 0.08f;
    Config.MuzzleEffect.Count = 8;
    Config.MuzzleEffect.Color = FLinearColor(1.0f, 0.92f, 0.72f, 1.0f);
    Config.MuzzleEffect.Emissive = 8.0f;
    Config.MuzzleEffect.Opacity = 0.95f;
    Config.MuzzleEffect.Softness = 1.8f;
    Config.MuzzleEffect.Speed = 280.0f;
    Config.MuzzleEffect.Spread = 28.0f;
    Config.MuzzleEffect.Drag = 2.5f;
    const TSharedPtr<FJsonObject>* MuzzleObj = nullptr;
    if (RootObject->TryGetObjectField(TEXT("MuzzleEffect"), MuzzleObj) && MuzzleObj && MuzzleObj->IsValid())
    {
        Config.bHasMuzzleEffect = UV3DEffectSubsystem::ParseEffectJson(*MuzzleObj, Config.MuzzleEffect);
    }

    Config.bHasImpactEffect = false;
    Config.ImpactEffect = FV3DEffectSpawnRequest();
    Config.ImpactEffect.Shape = 1.0f;
    Config.ImpactEffect.Size = 9.0f;
    Config.ImpactEffect.Duration = 0.25f;
    Config.ImpactEffect.Count = 14;
    Config.ImpactEffect.Color = FLinearColor(1.0f, 0.85f, 0.45f, 1.0f);
    Config.ImpactEffect.Emissive = 6.0f;
    Config.ImpactEffect.Opacity = 0.95f;
    Config.ImpactEffect.Softness = 2.2f;
    Config.ImpactEffect.Speed = 360.0f;
    Config.ImpactEffect.Gravity = -680.0f;
    Config.ImpactEffect.Spread = 65.0f;
    Config.ImpactEffect.Drag = 1.2f;
    const TSharedPtr<FJsonObject>* ImpactObj = nullptr;
    if (RootObject->TryGetObjectField(TEXT("ImpactEffect"), ImpactObj) && ImpactObj && ImpactObj->IsValid())
    {
        Config.bHasImpactEffect = UV3DEffectSubsystem::ParseEffectJson(*ImpactObj, Config.ImpactEffect);
    }
    return true;
}

void AWeaponActor::ReleaseRuntimeResources()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("AWeaponActor runtime release must run on the game thread"))
        || bRuntimeResourcesReleased)
    {
        return;
    }
    bRuntimeResourcesReleased = true;

    ClearLoadedComponents();
    BakedAsset = nullptr;
}

void AWeaponActor::ClearLoadedComponents()
{
    ++AsyncMeshLoadGeneration;
    PendingAsyncMeshLoads = 0;
    bAsyncMeshLoadFailed = false;
    bResumingAsyncMeshLoad = false;
    bDispatchingAsyncMeshPreload = false;
    PendingAsyncModelReference.Reset();
    TSet<UStaticMesh*> MeshesToRelease;

    for (UStaticMeshComponent* Component : MeshComponents)
    {
        if (IsValid(Component))
        {
            if (UStaticMesh* Mesh = Component->GetStaticMesh())
            {
                MeshesToRelease.Add(Mesh);
            }
            Component->SetStaticMesh(nullptr);
            RemoveInstanceComponent(Component);
            Component->UnregisterComponent();
            Component->DestroyComponent();
        }
    }

    for (const TPair<int32, TObjectPtr<UStaticMesh>>& Pair : MeshCache)
    {
        if (UStaticMesh* Mesh = Pair.Value.Get())
        {
            MeshesToRelease.Add(Mesh);
        }
    }

    for (UStaticMesh* Mesh : MeshesToRelease)
    {
        if (IsValid(Mesh) && !Mesh->IsAsset())
        {
            Mesh->ClearFlags(RF_Public | RF_Standalone);
        }
    }

    MeshComponents.Empty();
    MeshCache.Empty();
}

UStaticMesh* AWeaponActor::LoadMeshByIndex(int32 MeshIndex)
{
    if (!IsValid(BakedAsset) || MeshIndex < 0 || MeshIndex >= BakedAsset->GetNumMeshes())
    {
        return nullptr;
    }

    if (TObjectPtr<UStaticMesh>* Existing = MeshCache.Find(MeshIndex))
    {
        return Existing->Get();
    }

    // Never hide an async-preload coverage bug behind a synchronous RuntimeLOD build. The latter
    // can stall the game thread for an entire mesh, so a cache miss is treated as an assembly error.
    UE_LOG(LogTemp, Error,
        TEXT("WeaponActor: preloaded mesh cache miss; refusing synchronous fallback. Model=%s Mesh=%d"),
        *ModelReference, MeshIndex);
    return nullptr;
}

bool AWeaponActor::BeginAsyncMeshPreload()
{
    check(IsInGameThread());
    if (!IsValid(BakedAsset)) return false;

    TSet<int32> UniqueMeshIndices;
    const int32 MeshCount = BakedAsset->GetNumMeshes();
    for (const FglTFRuntimeNode& Node : BakedAsset->GetNodes())
    {
        if (Node.MeshIndex >= 0 && Node.MeshIndex < MeshCount) UniqueMeshIndices.Add(Node.MeshIndex);
    }
    TArray<int32> MissingMeshIndices;
    for (const int32 MeshIndex : UniqueMeshIndices)
    {
        if (TObjectPtr<UStaticMesh>* Existing = MeshCache.Find(MeshIndex); Existing && IsValid(Existing->Get())) continue;
        MissingMeshIndices.Add(MeshIndex);
    }
    if (MissingMeshIndices.IsEmpty()) return false;

    const uint64 Generation = ++AsyncMeshLoadGeneration;
    PendingAsyncMeshLoads = MissingMeshIndices.Num();
    bAsyncMeshLoadFailed = false;
    bDispatchingAsyncMeshPreload = true;
    PendingAsyncModelReference = ModelReference;
    const FglTFRuntimeStaticMeshConfig MeshConfig = MakeWeaponMeshConfig(this);
    TWeakObjectPtr<AWeaponActor> WeakThis(this);
    for (const int32 MeshIndex : MissingMeshIndices)
    {
        BakedAsset->LoadStaticMeshAsyncNative(
            MeshIndex,
            [WeakThis, Generation, MeshIndex](UStaticMesh* Mesh)
            {
                if (AWeaponActor* Self = WeakThis.Get())
                {
                    Self->HandleAsyncMeshPreloadResult(Generation, MeshIndex, Mesh);
                }
            },
            MeshConfig);
    }
    bDispatchingAsyncMeshPreload = false;
    if (PendingAsyncMeshLoads == 0) FinishAsyncMeshPreload(Generation);
    return true;
}

void AWeaponActor::HandleAsyncMeshPreloadResult(
    const uint64 Generation, const int32 MeshIndex, UStaticMesh* Mesh)
{
    check(IsInGameThread());
    if (Generation != AsyncMeshLoadGeneration || PendingAsyncMeshLoads <= 0) return;
    if (IsValid(Mesh)) MeshCache.Add(MeshIndex, Mesh);
    else bAsyncMeshLoadFailed = true;
    --PendingAsyncMeshLoads;
    if (PendingAsyncMeshLoads == 0 && !bDispatchingAsyncMeshPreload) FinishAsyncMeshPreload(Generation);
}

void AWeaponActor::FinishAsyncMeshPreload(const uint64 Generation)
{
    check(IsInGameThread());
    if (Generation != AsyncMeshLoadGeneration || PendingAsyncMeshLoads != 0) return;
    if (bAsyncMeshLoadFailed)
    {
        UE_LOG(LogTemp, Warning, TEXT("WeaponActor: asynchronous mesh preload failed: %s"), *PendingAsyncModelReference);
        CreateDefaultBoxMesh();
        return;
    }

    FResolvedRuntimeModel Model;
    FString ResolveError;
    if (!FRuntimeModelResolver::Resolve(this, PendingAsyncModelReference, Model, ResolveError))
    {
        UE_LOG(LogTemp, Warning, TEXT("WeaponActor: async-preloaded model no longer resolves: %s"), *ResolveError);
        CreateDefaultBoxMesh();
        return;
    }

    bResumingAsyncMeshLoad = true;
    const bool bFinished = LoadWeaponMesh(Model);
    bResumingAsyncMeshLoad = false;
    if (!bFinished) CreateDefaultBoxMesh();
    ApplyStowedVisibility();
}

bool AWeaponActor::LoadWeaponMesh(const FResolvedRuntimeModel& Model)
{
    const bool bResumeAsyncAssembly = bResumingAsyncMeshLoad
        && IsValid(BakedAsset)
        && Model.Reference == ModelReference;
    if (!bResumeAsyncAssembly)
    {
        ClearLoadedComponents();
    }

    FString LoadError;
    if (!bResumeAsyncAssembly)
    {
        BakedAsset = FRuntimeModelResolver::LoadAssetSynchronously(Model, LoadError);
        if (!IsValid(BakedAsset))
        {
            UE_LOG(LogTemp, Warning, TEXT("WeaponActor: archive model load failed: %s"), *LoadError);
            return false;
        }
    }

    int32 ComponentIndex = 0;
    // The facade remains strongly referenced throughout assembly, so a const view is safe and
    // prevents one full node-table copy per equipped weapon.
    const TArray<FglTFRuntimeNode>& Nodes = BakedAsset->GetNodes();
    if (Nodes.Num() > MaxRuntimeWeaponNodeCount)
    {
        UE_LOG(LogTemp, Warning, TEXT("WeaponActor: baked node count exceeds the runtime safety limit. Path=%s Nodes=%d"),
            *ModelReference, Nodes.Num());
        // The caller may install the lightweight default visual after this failure. Do not mark the
        // whole actor as permanently released here, otherwise EndPlay would skip that fallback's cleanup.
        return false;
    }
    const int32 MeshCount = BakedAsset->GetNumMeshes();
    if (!bResumeAsyncAssembly && BeginAsyncMeshPreload())
    {
        // EquipFromModel can attach the actor immediately; visual components arrive when the
        // worker-prepared meshes have crossed the serialized finalization gate.
        return true;
    }
    const FV3DNodeHierarchy Hierarchy(Nodes);
    for (const FglTFRuntimeNode& Node : Nodes)
    {
        FTransform ModelTransform;
        if (Node.MeshIndex < 0 || Node.MeshIndex >= MeshCount
            || !Hierarchy.TryGetModelTransform(Node, ModelTransform))
        {
            continue;
        }

        UStaticMesh* Mesh = LoadMeshByIndex(Node.MeshIndex);
        if (!IsValid(Mesh))
        {
            continue;
        }

        UStaticMeshComponent* MeshComponent = NewObject<UStaticMeshComponent>(this, *FString::Printf(TEXT("WeaponMesh_%d"), ComponentIndex++));
        AddInstanceComponent(MeshComponent);
        MeshComponent->SetMobility(EComponentMobility::Movable);
        MeshComponent->SetupAttachment(Root);
        MeshComponent->SetStaticMesh(Mesh);
        MeshComponent->SetReceivesDecals(false);
        if (auto* Surfaces = UWorldSurfaceSubsystem::Get(this)) Surfaces->ApplyToMesh(MeshComponent);
        MeshComponent->SetRelativeTransform(ModelTransform);
        MeshComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        MeshComponent->SetGenerateOverlapEvents(false);
        MeshComponent->RegisterComponent();
        MeshComponents.Add(MeshComponent);
    }
    return MeshComponents.Num() > 0;
}

bool AWeaponActor::CreateDefaultBoxMesh()
{
    ClearLoadedComponents();
    BakedAsset = nullptr;
    // Every fallback, including a failed asynchronous equip, uses the same registry default.
    if (!IsValid(DefaultWeaponMesh))
    {
        const auto* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
        if (IsValid(Registry) && !Registry->DefaultWeaponMesh.IsNull())
            DefaultWeaponMesh = Registry->DefaultWeaponMesh.LoadSynchronous();
    }
    if (!IsValid(DefaultWeaponMesh))
    {
        UE_LOG(LogTemp, Warning,
            TEXT("WeaponActor cannot create its default visual because DefaultWeaponMesh is not assigned."));
        return false;
    }

    UStaticMeshComponent* MeshComponent = NewObject<UStaticMeshComponent>(this, TEXT("DefaultWeaponBox"));
    AddInstanceComponent(MeshComponent);
    MeshComponent->SetMobility(EComponentMobility::Movable);
    MeshComponent->SetupAttachment(Root);
    MeshComponent->SetStaticMesh(DefaultWeaponMesh);
    MeshComponent->SetReceivesDecals(false);
    if (auto* Surfaces = UWorldSurfaceSubsystem::Get(this)) Surfaces->ApplyToMesh(MeshComponent);
    MeshComponent->SetRelativeLocation(FVector(DefaultWeaponVisualLengthCm * 0.5f, 0.0f, 0.0f));
    MeshComponent->SetRelativeScale3D(FVector(
        DefaultWeaponVisualLengthCm / 100.0f,
        DefaultWeaponVisualThicknessCm / 100.0f,
        DefaultWeaponVisualThicknessCm / 100.0f));
    MeshComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    MeshComponent->SetGenerateOverlapEvents(false);
    MeshComponent->RegisterComponent();
    MeshComponents.Add(MeshComponent);
    return true;
}

void AWeaponActor::AttachToTarget(USceneComponent* AttachTarget)
{
    if (!IsValid(AttachTarget))
    {
        return;
    }

    if (USkeletalMeshComponent* SkeletalTarget = Cast<USkeletalMeshComponent>(AttachTarget))
    {
        AttachToComponent(SkeletalTarget, FAttachmentTransformRules::SnapToTargetNotIncludingScale, Config.AttachSocketName);
    }
    else
    {
        AttachToComponent(AttachTarget, FAttachmentTransformRules::SnapToTargetNotIncludingScale);
    }

    SetActorRelativeTransform(Config.HoldTransform);
    ApplyStowedVisibility();
}

void AWeaponActor::ApplyStowedVisibility()
{
    SetActorHiddenInGame(bTemporarilyStowed);
    for (TObjectPtr<UStaticMeshComponent>& Comp : MeshComponents)
    {
        if (IsValid(Comp))
        {
            Comp->SetVisibility(!bTemporarilyStowed, true);
        }
    }
}

void AWeaponActor::SetTemporarilyStowed(const bool bStowed)
{
    if (bTemporarilyStowed == bStowed)
    {
        return;
    }
    bTemporarilyStowed = bStowed;
    if (bTemporarilyStowed)
    {
        LastFireTime = -1000.0;
    }
    ApplyStowedVisibility();
}

FVector AWeaponActor::GetMuzzleWorldLocation() const
{
    return GetActorTransform().TransformPosition(Config.MuzzleOffset);
}

FTransform AWeaponActor::GetRightHandIKWorldTransform() const
{
    return Config.RightHandIK * GetActorTransform();
}

FTransform AWeaponActor::GetLeftHandIKWorldTransform() const
{
    return Config.LeftHandIK * GetActorTransform();
}

void AWeaponActor::Fire(AController* InstigatorController)
{
    UWorld* World = GetWorld();
    if (!World || !IsValid(InstigatorController) || bTemporarilyStowed)
    {
        return;
    }

    ACharacterController* Character = Cast<ACharacterController>(InstigatorController->GetPawn());
    if (IsValid(Character) && !Character->CanUseEquippedWeapon())
    {
        return;
    }

    const double Now = World->GetTimeSeconds();
    if (Now - LastFireTime < Config.FireInterval)
    {
        return;
    }
    LastFireTime = Now;

    const FVector MuzzleLocation = GetMuzzleWorldLocation();
    const bool bIsAiming = IsValid(Character) && Character->IsAiming();

    FVector ViewLocation = MuzzleLocation;
    FVector ShotDirection = FVector::ZeroVector;
    if (bIsAiming)
    {
        FRotator ViewRotation = GetActorRotation();
        InstigatorController->GetPlayerViewPoint(ViewLocation, ViewRotation);
        ShotDirection = ViewRotation.Vector().GetSafeNormal();
    }
    else if (APawn* InstigatorPawn = InstigatorController->GetPawn())
    {
        // When not aiming, fire strictly along the direction the character is currently facing.
        ShotDirection = InstigatorPawn->GetActorForwardVector().GetSafeNormal();
    }
    else
    {
        ShotDirection = GetActorForwardVector().GetSafeNormal();
    }

    if (ShotDirection.IsNearlyZero())
    {
        return;
    }

    PlayFireSoundAtLocation(World, MuzzleLocation);
    if (UV3DEffectSubsystem* Effects = UV3DEffectSubsystem::Get(World))
    {
        FV3DEffectSpawnRequest MuzzleReq = Config.MuzzleEffect;
        MuzzleReq.Location = MuzzleLocation;
        MuzzleReq.Rotation = ShotDirection.Rotation();
        Effects->SpawnEffect(MuzzleReq);
    }

    if (Config.bProjectile)
    {
        ResolveProjectileClass();
        UClass* SpawnClass = ProjectileClass ? ProjectileClass.Get() : AWeaponProjectileActor::StaticClass();
        FActorSpawnParameters Params;
        Params.Owner = this;
        Params.Instigator = InstigatorController->GetPawn();
        Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

        AWeaponProjectileActor* Projectile = World->SpawnActor<AWeaponProjectileActor>(SpawnClass, MuzzleLocation, ShotDirection.Rotation(), Params);
        if (IsValid(Projectile))
        {
            Projectile->InitProjectile(InstigatorController, Config.Damage, Config.ImpactImpulse, Config.ProjectileLifeSeconds, ShotDirection * Config.ProjectileSpeed);
        }
        return;
    }

    const FVector End = ViewLocation + ShotDirection * Config.Range;

    FCollisionQueryParams Params(SCENE_QUERY_STAT(WeaponFireTrace), true, this);
    Params.bReturnPhysicalMaterial = true;
    if (APawn* Pawn = InstigatorController->GetPawn())
    {
        Params.AddIgnoredActor(Pawn);
    }
    Params.AddIgnoredActor(this);

    FHitResult Hit;
    if (Config.TraceRadius > KINDA_SMALL_NUMBER)
    {
        World->SweepSingleByChannel(Hit, ViewLocation, End, FQuat::Identity, ECC_Visibility, FCollisionShape::MakeSphere(Config.TraceRadius), Params);
    }
    else
    {
        World->LineTraceSingleByChannel(Hit, ViewLocation, End, ECC_Visibility, Params);
    }

    const FVector TraceEnd = Hit.bBlockingHit ? Hit.ImpactPoint : End;
#if ENABLE_DRAW_DEBUG
    DrawDebugLine(World, MuzzleLocation, TraceEnd, Config.TracerColor.ToFColor(true), false, Config.TracerDuration, 0, Config.TracerThickness);
#endif

    if (!Hit.bBlockingHit)
    {
        return;
    }

    if (UV3DEffectSubsystem* Effects = UV3DEffectSubsystem::Get(World))
    {
        FV3DEffectSpawnRequest ImpactReq = Config.ImpactEffect;
        ImpactReq.Location = Hit.ImpactPoint;
        ImpactReq.Rotation = Hit.ImpactNormal.Rotation();
        Effects->SpawnEffect(ImpactReq);
    }

    if (AActor* HitActor = Hit.GetActor())
    {
        UGameplayStatics::ApplyPointDamage(HitActor, Config.Damage, ShotDirection, Hit, InstigatorController, this, nullptr);
    }

    if (UPrimitiveComponent* HitComponent = Hit.GetComponent())
    {
        if (HitComponent->IsSimulatingPhysics() && FMath::IsFinite(Config.ImpactImpulse) && Config.ImpactImpulse > 0.0f)
        {
            const FVector SafeImpulse = (ShotDirection.GetSafeNormal() * Config.ImpactImpulse).GetClampedToMaxSize(2.5e6);
            if (!SafeImpulse.ContainsNaN() && !Hit.ImpactPoint.ContainsNaN() && !SafeImpulse.IsNearlyZero())
            {
                HitComponent->AddImpulseAtLocation(SafeImpulse, Hit.ImpactPoint, Hit.BoneName);
            }
        }
    }
}

void AWeaponActor::PlayFireSoundAtLocation(UWorld* World, const FVector& Location)
{
    if (!IsValid(World) || World->GetNetMode() == NM_DedicatedServer || Config.FireSound.IsEmpty())
    {
        return;
    }
    const float SfxVol = UGameSettings::ResolveEffectiveVolume(this, EAudioVolumeCategory::Sfx);
    if (SfxVol <= 0.001f)
    {
        return;
    }

    auto PlayDecodedPcm = [this, World, Location, SfxVol](const FV3DPcmPtr& Pcm)
    {
        if (!Pcm.IsValid() || !Pcm->IsValid() || !IsValid(World)) return;
        USoundWaveProcedural* Wave = V3DSoundPlayback::CreatePcm(this, Pcm, false);
        if (!IsValid(Wave)) return;
        const float Pitch = FMath::FRandRange(0.96f, 1.04f);
        UAudioComponent* Audio = UGameplayStatics::SpawnSoundAtLocation(
            World, Wave, Location, FRotator::ZeroRotator, 0.92f * SfxVol, Pitch);
        if (IsValid(Audio))
        {
            if (auto* Env = World->GetSubsystem<UWorldEnvironmentSubsystem>())
            {
                Env->ApplySpatialAudio(Audio);
            }
            V3DSoundPlayback::StopOneShot(this, Audio, Wave->Duration + 0.08f, Pitch);
        }
    };

    if (CachedFireSoundPcm.IsValid() && CachedFireSoundPcm->IsValid())
    {
        PlayDecodedPcm(CachedFireSoundPcm);
        return;
    }

    if (bFireSoundLoading) return;
    if (URuntimeSoundSubsystem* SoundSub = URuntimeSoundSubsystem::Get(World))
    {
        bFireSoundLoading = true;
        TWeakObjectPtr<AWeaponActor> WeakSelf(this);
        SoundSub->LoadPcmAsync(Config.FireSound, [WeakSelf, Location](FV3DPcmPtr Pcm, const FString&)
        {
            AWeaponActor* Self = WeakSelf.Get();
            if (!IsValid(Self)) return;
            Self->bFireSoundLoading = false;
            if (Pcm.IsValid() && Pcm->IsValid())
            {
                Self->CachedFireSoundPcm = Pcm;
                if (UWorld* W = Self->GetWorld())
                {
                    Self->PlayFireSoundAtLocation(W, Location);
                }
            }
        });
    }
}
