// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file DynamicActor.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Model/DynamicActor.h"
#include "System/WorldObjectStreamingSubsystem.h"
#include "Script/V3DScriptSubsystem.h"
#include "System/V3DRuntimePolicy.h"
#include "Model/V3DNodeHierarchy.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "CollisionQueryParams.h"
#include "CollisionShape.h"
#include "Misc/ScopeLock.h"
#include "World/BuoyancyComponent.h"
#include "Gravity/GravityFieldComponent.h"

#include "Components/BoxComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMesh.h"
#include "Engine/GameInstance.h"
#include "glTFRuntimeAsset.h"
#include "Materials/MaterialInterface.h"
#include "Model/InstancedEntitySubsystem.h"
#include "Model/V3DMaterialOverrideUtils.h"
#include "Net/UnrealNetwork.h"
#include "Simulator/NodeTokenLibrary.h"
#include "Simulator/RuntimeModelResolver.h"
#include "Setting/GameSettings.h"
#include "System/GameManagerSubSystem.h"
#include "System/MultiplayerWorldSubSystem.h"
#include "System/SafeFileIO.h"
#include "System/V3DRuntimeSafety.h"
#include "System/WorldBakedModelAsset.h"

namespace
{
    constexpr int32 MaxRuntimeDynamicNodeCount = 500000;

    static FVector MakeSafeOriginCenteredBoxExtent(const FBox& Bounds)
    {
        if (!Bounds.IsValid)
        {
            return FVector(1.0f);
        }

        return FVector(
            FMath::Max(1.0f, FMath::Max(FMath::Abs(Bounds.Min.X), FMath::Abs(Bounds.Max.X))),
            FMath::Max(1.0f, FMath::Max(FMath::Abs(Bounds.Min.Y), FMath::Abs(Bounds.Max.Y))),
            FMath::Max(1.0f, FMath::Max(FMath::Abs(Bounds.Min.Z), FMath::Abs(Bounds.Max.Z))));
    }

    static bool ReadTransformObject(const TSharedPtr<FJsonObject>& Object, FTransform& OutTransform)
    {
        if (!Object.IsValid())
        {
            return false;
        }

        double X = OutTransform.GetLocation().X;
        double Y = OutTransform.GetLocation().Y;
        double Z = OutTransform.GetLocation().Z;
        double Pitch = OutTransform.Rotator().Pitch;
        double Yaw = OutTransform.Rotator().Yaw;
        double Roll = OutTransform.Rotator().Roll;
        double ScaleX = OutTransform.GetScale3D().X;
        double ScaleY = OutTransform.GetScale3D().Y;
        double ScaleZ = OutTransform.GetScale3D().Z;
        double UniformScale = ScaleX;

        Object->TryGetNumberField(TEXT("X"), X);
        Object->TryGetNumberField(TEXT("Y"), Y);
        Object->TryGetNumberField(TEXT("Z"), Z);
        Object->TryGetNumberField(TEXT("Pitch"), Pitch);
        Object->TryGetNumberField(TEXT("Yaw"), Yaw);
        Object->TryGetNumberField(TEXT("Roll"), Roll);
        if (Object->TryGetNumberField(TEXT("Scale"), UniformScale))
        {
            ScaleX = UniformScale;
            ScaleY = UniformScale;
            ScaleZ = UniformScale;
        }
        Object->TryGetNumberField(TEXT("ScaleX"), ScaleX);
        Object->TryGetNumberField(TEXT("ScaleY"), ScaleY);
        Object->TryGetNumberField(TEXT("ScaleZ"), ScaleZ);

        OutTransform = FTransform(FRotator(Pitch, Yaw, Roll), FVector(X, Y, Z), FVector(ScaleX, ScaleY, ScaleZ));
        return !OutTransform.ContainsNaN();
    }


    static FglTFRuntimeStaticMeshConfig MakeDynamicMeshConfig(
        ADynamicActor* Actor,
        UInstancedEntitySubsystem* InstancedEntities)
    {
        FglTFRuntimeStaticMeshConfig MeshConfig;
        MeshConfig.Outer = InstancedEntities ? InstancedEntities->GetRuntimeMeshOuter() : Actor;
        MeshConfig.CacheMode = EglTFRuntimeCacheMode::ReadWrite;
        MeshConfig.MaterialsConfig.CacheMode = EglTFRuntimeCacheMode::ReadWrite;
        MeshConfig.MaterialsConfig.bGeneratesMipMaps = false;
        const int32 TextureDimensionLimit = UGameSettings::ResolveMaxTextureResolution(Actor);
        MeshConfig.MaterialsConfig.ImagesConfig.MaxWidth = TextureDimensionLimit;
        MeshConfig.MaterialsConfig.ImagesConfig.MaxHeight = TextureDimensionLimit;
        MeshConfig.MaterialsConfig.ImagesConfig.bCompressMips = false;
        MeshConfig.MaterialsConfig.ImagesConfig.bStreaming = false;
        MeshConfig.MaterialsConfig.bLoadMipMaps = false;
        MeshConfig.MaterialsConfig.SpecularFactor = 0.5f;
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
        MeshConfig.bBuildNavCollision = false;
        MeshConfig.CollisionComplexity = ECollisionTraceFlag::CTF_UseDefault;
        return MeshConfig;
    }


}

ADynamicActor::ADynamicActor()
{
    GravityField = CreateDefaultSubobject<UGravityFieldComponent>(TEXT("GravityField"));
    PrimaryActorTick.bCanEverTick = false;
    bReplicates = true;
    SetReplicateMovement(true);
    SetNetUpdateFrequency(10.0f);
    SetMinNetUpdateFrequency(2.0f);

    Root = CreateDefaultSubobject<UBoxComponent>(TEXT("PhysicsProxy"));
    SetRootComponent(Root);
    Root->InitBoxExtent(FVector(50.0f));
    Root->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    Root->SetGenerateOverlapEvents(false);
    Root->SetSimulatePhysics(false);
}

void ADynamicActor::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
    Super::GetLifetimeReplicatedProps(OutLifetimeProps);
    DOREPLIFETIME(ADynamicActor, ReplicatedModelReference);
    DOREPLIFETIME(ADynamicActor, ReplicatedObjectName);
}

void ADynamicActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    if (UWorld* World = GetWorld())
    {
        if (EndPlayReason == EEndPlayReason::Destroyed && World->GetNetMode() != NM_Client)
        {
            if (UWorldObjectStreamingSubsystem* Chunks = World->GetSubsystem<UWorldObjectStreamingSubsystem>();
                Chunks && Chunks->IsRunning())
            {
                Chunks->UnregisterObject(this, false);
            }
        }
        if (UV3DScriptSubsystem* ScriptSub = World->GetSubsystem<UV3DScriptSubsystem>())
        {
            ScriptSub->UnregisterActor(this);
        }
    }
    UpdateAsyncPhysicsTickRegistration(false);
    ReleaseRuntimeResources();
    Super::EndPlay(EndPlayReason);
}

void ADynamicActor::UpdateAsyncPhysicsTickRegistration(const bool bEnable)
{
    bAsyncPhysicsTickEnabled = bEnable;
    if (UWorld* World = GetWorld())
    {
        if (FPhysScene* PhysScene = World->GetPhysicsScene())
        {
            if (bEnable)
            {
                PhysScene->RegisterAsyncPhysicsTickActor(this);
            }
            else
            {
                PhysScene->UnregisterAsyncPhysicsTickActor(this);
            }
        }
    }
}

void ADynamicActor::Destroyed()
{
    UpdateAsyncPhysicsTickRegistration(false);
    {
        FScopeLock Lock(&PendingPlayerPushMutex);
        PendingPlayerPushImpulse = FVector::ZeroVector;
        bHasPendingPlayerPush = false;
    }
    ReleaseRuntimeResources();
    Super::Destroyed();
}

FVector ADynamicActor::ClampPushAgainstStaticWalls(const FVector& Impulse) const
{
    if (!IsValid(Root) || Impulse.IsNearlyZero() || Impulse.ContainsNaN())
    {
        return FVector::ZeroVector;
    }
    UWorld* World = GetWorld();
    if (!World)
    {
        return Impulse;
    }

    FVector Clamped = Impulse;
    const FVector PushDir = Clamped.GetSafeNormal();
    if (PushDir.IsNearlyZero())
    {
        return FVector::ZeroVector;
    }

    const FVector BoxExtent = Root->GetScaledBoxExtent();
    const FVector SafeExtent(
        FMath::Max(2.0, BoxExtent.X - 1.0),
        FMath::Max(2.0, BoxExtent.Y - 1.0),
        FMath::Max(2.0, BoxExtent.Z - 1.0));
    const FVector Start = Root->GetComponentLocation();
    const FQuat Rot = Root->GetComponentQuat();
    constexpr double WallProbeDistanceCm = 8.0;

    FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(DynamicActorWallBackCheck), false, this);
    QueryParams.bReturnPhysicalMaterial = false;
    FCollisionObjectQueryParams ObjParams;
    ObjParams.AddObjectTypesToQuery(ECC_WorldStatic);
    ObjParams.AddObjectTypesToQuery(ECC_WorldDynamic);

    FHitResult WallHit;
    if (World->SweepSingleByObjectType(
        WallHit,
        Start,
        Start + PushDir * WallProbeDistanceCm,
        Rot,
        ObjParams,
        FCollisionShape::MakeBox(SafeExtent),
        QueryParams))
    {
        const UPrimitiveComponent* HitComp = WallHit.GetComponent();
        // If backed by an immovable static/kinematic wall, strip the inward normal component so
        // the player can slide the object along the wall without squeezing it through the wall.
        if (IsValid(HitComp) && !HitComp->IsSimulatingPhysics())
        {
            const FVector WallNormal = WallHit.ImpactNormal.GetSafeNormal();
            const double InwardDot = FVector::DotProduct(Clamped, WallNormal);
            if (InwardDot < 0.0)
            {
                Clamped -= WallNormal * InwardDot;
            }
        }
    }

    return Clamped;
}

void ADynamicActor::QueuePlayerInteractionPush(const FVector& DesiredHorizontalVelocity, const FVector& ImpactLocation)
{
    if (!IsValid(Root) || !Root->IsSimulatingPhysics() || DesiredHorizontalVelocity.IsNearlyZero() || DesiredHorizontalVelocity.ContainsNaN())
    {
        return;
    }

    FVector SafeTargetVel = ClampPushAgainstStaticWalls(FVector(DesiredHorizontalVelocity.X, DesiredHorizontalVelocity.Y, 0.0));
    SafeTargetVel.Z = 0.0;
    if (SafeTargetVel.IsNearlyZero())
    {
        return;
    }

    constexpr double MaxPushSpeedCmS = 260.0;
    if (SafeTargetVel.SizeSquared() > MaxPushSpeedCmS * MaxPushSpeedCmS)
    {
        SafeTargetVel = SafeTargetVel.GetSafeNormal() * MaxPushSpeedCmS;
    }

    const UPhysicsSettings* PhysSettings = UPhysicsSettings::Get();
    const bool bAsyncPhysics = PhysSettings && PhysSettings->bTickPhysicsAsync;
    if (bAsyncPhysics)
    {
        UpdateAsyncPhysicsTickRegistration(true);
        const UWorld* PushWorld = GetWorld();
        const float AsyncStep = (FMath::IsFinite(PhysSettings->AsyncFixedTimeStepSize) && PhysSettings->AsyncFixedTimeStepSize > KINDA_SMALL_NUMBER)
            ? FMath::Clamp(PhysSettings->AsyncFixedTimeStepSize, 1.0f / 240.0f, 0.05f) : (1.0f / 60.0f);
        const float FrameDt = PushWorld ? FMath::Clamp(PushWorld->GetDeltaSeconds(), AsyncStep, 0.06f) : AsyncStep;
        FScopeLock Lock(&PendingPlayerPushMutex);
        // Smoothly average repeated contacts within the same frame and hold the target velocity
        // across all async physics substeps that occur before the next game tick.
        PendingPlayerPushImpulse = bHasPendingPlayerPush
            ? FMath::Lerp(PendingPlayerPushImpulse, SafeTargetVel, 0.5f)
            : SafeTargetVel;
        PendingPlayerPushLocation = ImpactLocation.ContainsNaN() ? Root->GetComponentLocation() : ImpactLocation;
        PendingPlayerPushRemainingSeconds = FMath::Clamp(FrameDt * 1.15f, AsyncStep, 0.065f);
        bHasPendingPlayerPush = true;
    }
    else
    {
        const UWorld* World = GetWorld();
        const float SafeDt = World ? FMath::Clamp(World->GetDeltaSeconds(), 0.001f, 0.05f) : (1.0f / 60.0f);
        const float BlendAlpha = 1.0f - FMath::Exp(-14.0f * SafeDt);
        const FVector CurrentV = Root->GetPhysicsLinearVelocity();
        const FVector NextXY = FMath::Lerp(FVector(CurrentV.X, CurrentV.Y, 0.0), SafeTargetVel, BlendAlpha);
        Root->SetPhysicsLinearVelocity(FVector(NextXY.X, NextXY.Y, CurrentV.Z));
    }
}

void ADynamicActor::AsyncPhysicsTickActor(float DeltaTime, float SimTime)
{
    Super::AsyncPhysicsTickActor(DeltaTime, SimTime);

    const float SafeDt = FMath::Clamp(DeltaTime, 0.001f, 0.05f);
    FVector TargetHorizontalVel = FVector::ZeroVector;
    FVector QueuedLocation = FVector::ZeroVector;
    {
        FScopeLock Lock(&PendingPlayerPushMutex);
        if (!bHasPendingPlayerPush)
        {
            return;
        }
        TargetHorizontalVel = PendingPlayerPushImpulse;
        QueuedLocation = PendingPlayerPushLocation;
        PendingPlayerPushRemainingSeconds -= SafeDt;
        if (PendingPlayerPushRemainingSeconds <= 0.0f)
        {
            PendingPlayerPushImpulse = FVector::ZeroVector;
            PendingPlayerPushRemainingSeconds = 0.0f;
            bHasPendingPlayerPush = false;
        }
    }

    if (!IsValid(Root) || !Root->IsSimulatingPhysics() || TargetHorizontalVel.IsNearlyZero() || TargetHorizontalVel.ContainsNaN())
    {
        return;
    }

    FBodyInstance* BodyInst = Root->GetBodyInstance();
    if (!BodyInst || !BodyInst->IsValidBodyInstance())
    {
        return;
    }

    if (const FPhysicsActorHandle& ActorHandle = BodyInst->GetPhysicsActor(); ActorHandle != nullptr)
    {
        if (Chaos::FRigidBodyHandle_Internal* Handle = ActorHandle->GetPhysicsThreadAPI())
        {
            const double BlendAlpha = 1.0 - FMath::Exp(-14.0 * static_cast<double>(SafeDt));
            const FVector CurrentV = Handle->V();
            const FVector CurrentXY(CurrentV.X, CurrentV.Y, 0.0);
            const FVector NextXY = FMath::Lerp(CurrentXY, TargetHorizontalVel, BlendAlpha);
            // Preserve vertical velocity untouched so horizontal pushing never lifts or sinks the entity.
            Handle->SetV(FVector(NextXY.X, NextXY.Y, CurrentV.Z));
            // Dampen unwanted spin while the player is steadily pushing so the box glides cleanly.
            const FVector CurrentW = Handle->W();
            Handle->SetW(FVector(CurrentW.X * 0.85, CurrentW.Y * 0.85, FMath::Clamp(CurrentW.Z * 0.9, -2.5, 2.5)));
        }
    }
}

void ADynamicActor::SetRenderOnlyMode(bool bInRenderOnlyMode)
{
    bRenderOnlyMode = bInRenderOnlyMode;
    ApplyConfigToPhysicsProxy();
}

void ADynamicActor::SetPreviewMaterialOverride(UMaterialInterface* InMaterial)
{
    PreviewMaterialOverride = InMaterial;
    for (UStaticMeshComponent* PreviewComp : LocalPreviewMeshComponents)
    {
        if (!IsValid(PreviewComp)) continue;
        if (IsValid(PreviewMaterialOverride))
        {
            const int32 NumMats = FMath::Max(1, PreviewComp->GetNumMaterials());
            for (int32 MatIdx = 0; MatIdx < NumMats; ++MatIdx)
            {
                PreviewComp->SetMaterial(MatIdx, PreviewMaterialOverride);
            }
        }
    }
}

void ADynamicActor::BuildLocalPreviewMeshes(const TArray<FInstancedEntityMeshPart>& MeshParts)
{
    for (UStaticMeshComponent* OldComp : LocalPreviewMeshComponents)
    {
        if (IsValid(OldComp))
        {
            OldComp->DestroyComponent();
        }
    }
    LocalPreviewMeshComponents.Reset();

    if (!IsValid(Root)) return;
    LocalPreviewMeshComponents.Reserve(MeshParts.Num());
    for (int32 Index = 0; Index < MeshParts.Num(); ++Index)
    {
        const FInstancedEntityMeshPart& Part = MeshParts[Index];
        if (!IsValid(Part.Mesh)) continue;
        UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(
            this,
            MakeUniqueObjectName(this, UStaticMeshComponent::StaticClass(), TEXT("PlacementPreviewMesh")));
        if (!IsValid(Comp)) continue;
        Comp->SetupAttachment(Root);
        Comp->SetRelativeTransform(Part.LocalTransform);
        Comp->SetStaticMesh(Part.Mesh);
        Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Comp->SetCollisionResponseToAllChannels(ECR_Ignore);
        Comp->SetGenerateOverlapEvents(false);
        Comp->SetCastShadow(false);
        Comp->SetReceivesDecals(false);
        Comp->SetCanEverAffectNavigation(false);
        Comp->SetRenderCustomDepth(true);
        if (IsValid(PreviewMaterialOverride))
        {
            const int32 NumMats = FMath::Max(1, Comp->GetNumMaterials());
            for (int32 MatIdx = 0; MatIdx < NumMats; ++MatIdx)
            {
                Comp->SetMaterial(MatIdx, PreviewMaterialOverride);
            }
        }
        Comp->RegisterComponent();
        LocalPreviewMeshComponents.Add(Comp);
    }
}

void ADynamicActor::OnRep_DynamicReplicationData()
{
    if (ReplicatedModelReference.IsEmpty())
    {
        ClearLoadedComponents();
        return;
    }

    SetRenderOnlyMode(UMultiplayerWorldSubSystem::ShouldUseClientRenderOnlyStreaming(this));
    LoadDynamic(ReplicatedModelReference, ReplicatedObjectName);
}

void ADynamicActor::ReleaseRuntimeResources()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("ADynamicActor runtime release must run on the game thread"))
        || bRuntimeResourcesReleased)
    {
        return;
    }
    bRuntimeResourcesReleased = true;

    ClearLoadedComponents();
}

void ADynamicActor::ClearLoadedComponents()
{
    ++AsyncMeshLoadGeneration;
    PendingAsyncMeshLoads = 0;
    bAsyncMeshLoadFailed = false;
    bResumingAsyncMeshLoad = false;
    bDispatchingAsyncMeshPreload = false;
    PendingAsyncModelReference.Reset();
    PendingAsyncObjectName.Reset();
    if (InstancedRegistrationId != INDEX_NONE)
    {
        if (UInstancedEntitySubsystem* InstancedEntities = UInstancedEntitySubsystem::Get(this))
        {
            InstancedEntities->UnregisterEntity(InstancedRegistrationId);
        }
        InstancedRegistrationId = INDEX_NONE;
    }

    for (UStaticMeshComponent* PreviewComp : LocalPreviewMeshComponents)
    {
        if (IsValid(PreviewComp))
        {
            PreviewComp->DestroyComponent();
        }
    }
    LocalPreviewMeshComponents.Reset();

    MeshCache.Empty();
    LoadedLocalBounds.Init();
    bLoaded = false;
    ModelReference.Reset();
    ObjectName.Reset();
    BaseName.Reset();
    Config = FDynamicActorConfig();
    if (HasAuthority())
    {
        ReplicatedModelReference.Reset();
        ReplicatedObjectName.Reset();
    }

    BakedAsset = nullptr;

    if (IsValid(Root))
    {
        Root->SetSimulatePhysics(false);
        Root->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Root->SetGenerateOverlapEvents(false);
    }
}

bool ADynamicActor::LoadConfigJson(const FString& DefinitionJson)
{
    Config = FDynamicActorConfig();
    constexpr int64 MaxDynamicConfigBytes = 16ll * 1024ll * 1024ll;
    FSafeJsonLimits Limits;
    Limits.MaxFileBytes = MaxDynamicConfigBytes;
    Limits.bAllowBackupRecovery = false;
    const FSafeJsonLoadResult Parsed = FSafeFileIO::ParseJsonText(
        DefinitionJson, TEXT(".v3d Dynamic definition"), Limits);
    const TSharedPtr<FJsonObject> RootObject = Parsed.JsonObject;
    if (!Parsed.IsSuccess() || !RootObject.IsValid())
    {
        return false;
    }

    FGravityFieldSettings FieldSettings;
    FString FieldError;
    if (!FGravityFieldSettings::ReadJson(RootObject, FieldSettings, FieldError)) return false;
    GravityField->ApplyModelSettings(FieldSettings);

    RootObject->TryGetStringField(TEXT("DisplayName"), Config.DisplayName);
    if (Config.DisplayName.IsEmpty())
    {
        RootObject->TryGetStringField(TEXT("Name"), Config.DisplayName);
    }

    RootObject->TryGetBoolField(TEXT("EnableCollision"), Config.bEnableCollision);
    RootObject->TryGetBoolField(TEXT("SimulatePhysics"), Config.bSimulatePhysics);
    Config.bEnableBuoyancy = true;
    RootObject->TryGetBoolField(TEXT("EnableBuoyancy"), Config.bEnableBuoyancy);
    double LoadedMassKg = Config.MassKg;
    if (RootObject->TryGetNumberField(TEXT("MassKg"), LoadedMassKg)
        && FMath::IsFinite(LoadedMassKg))
    {
        Config.MassKg = FMath::Clamp(static_cast<float>(LoadedMassKg), 0.0f, 1000000000.0f);
    }
    RootObject->TryGetStringField(TEXT("CollisionProfile"), Config.CollisionProfileName);

    const TSharedPtr<FJsonObject>* TransformObject = nullptr;
    if (RootObject->TryGetObjectField(TEXT("Transform"), TransformObject) && TransformObject && TransformObject->IsValid())
    {
        Config.bOverrideLocalTransform = ReadTransformObject(*TransformObject, Config.LocalTransform);
    }

    return true;
}

void ADynamicActor::ApplyConfigToPhysicsProxy()
{
    if (!IsValid(Root))
    {
        return;
    }

    const bool bEnablePhysicsCollision = bLoaded && !bRenderOnlyMode && Config.bEnableCollision;
    if (!bEnablePhysicsCollision || !Config.bSimulatePhysics)
    {
        UpdateAsyncPhysicsTickRegistration(false);
        {
            FScopeLock Lock(&PendingPlayerPushMutex);
            PendingPlayerPushImpulse = FVector::ZeroVector;
            bHasPendingPlayerPush = false;
        }
        if (Root->IsSimulatingPhysics())
        {
            Root->SetSimulatePhysics(false);
        }
    }

    const FName CollisionProfileName = Config.CollisionProfileName.IsEmpty()
        ? FName(TEXT("BlockAll"))
        : FName(*Config.CollisionProfileName);
    Root->SetCollisionProfileName(CollisionProfileName);
    Root->SetCollisionEnabled(bEnablePhysicsCollision ? ECollisionEnabled::QueryAndPhysics : ECollisionEnabled::NoCollision);
    Root->SetGenerateOverlapEvents(bEnablePhysicsCollision);
    if (bEnablePhysicsCollision && Config.bSimulatePhysics)
    {
        if (!Root->IsSimulatingPhysics())
        {
            Root->SetSimulatePhysics(true);
        }

        if (FMath::IsFinite(Config.MassKg) && Config.MassKg > 0.0f)
        {
            // Keep Chaos rigid-body mass strictly >= 0.25 kg so inverse inertia never overflows.
            Root->SetMassOverrideInKg(NAME_None, FMath::Clamp(Config.MassKg, 0.25f, 100000.0f), true);
        }
        else
        {
            Root->SetMassOverrideInKg(NAME_None, 0.0f, false);
        }
        const UPhysicsSettings* PhysSettings = UPhysicsSettings::Get();
        const bool bAsyncPhysics = PhysSettings && PhysSettings->bTickPhysicsAsync;
        UpdateAsyncPhysicsTickRegistration(bAsyncPhysics);

        Root->CanCharacterStepUpOn = ECB_Yes;
        Root->SetUseCCD(true);
        Root->SetLinearDamping(FMath::Max(Root->GetLinearDamping(), 0.25f));
        Root->SetAngularDamping(FMath::Max(Root->GetAngularDamping(), 0.60f));
        if (FBodyInstance* RootBody = Root->GetBodyInstance(); RootBody && RootBody->IsValidBodyInstance())
        {
            // Prevent depenetration spikes from ejecting or floor-tunneling a player-mounted actor.
            RootBody->SetMaxDepenetrationVelocity(bAsyncPhysics ? 120.0f : 180.0f);
            RootBody->PositionSolverIterationCount = FMath::Max<uint8>(RootBody->PositionSolverIterationCount, 10);
            RootBody->VelocitySolverIterationCount = FMath::Max<uint8>(RootBody->VelocitySolverIterationCount, 6);
        }

        if (Config.bEnableBuoyancy)
        {
            if (!IsValid(BuoyancyComponent))
            {
                BuoyancyComponent = NewObject<UBuoyancyComponent>(this, TEXT("DynamicBuoyancy"));
                if (IsValid(BuoyancyComponent))
                {
                    AddInstanceComponent(BuoyancyComponent);
                    BuoyancyComponent->SetTargetComponentName(Root->GetFName());
                    BuoyancyComponent->RegisterComponent();
                }
            }
            if (IsValid(BuoyancyComponent))
            {
                BuoyancyComponent->RebuildSamplePoints();
            }
        }
        else if (IsValid(BuoyancyComponent))
        {
            RemoveInstanceComponent(BuoyancyComponent);
            BuoyancyComponent->UnregisterComponent();
            BuoyancyComponent->DestroyComponent();
            BuoyancyComponent = nullptr;
        }
    }
    else if (IsValid(BuoyancyComponent))
    {
        RemoveInstanceComponent(BuoyancyComponent);
        BuoyancyComponent->UnregisterComponent();
        BuoyancyComponent->DestroyComponent();
        BuoyancyComponent = nullptr;
    }
}

UStaticMesh* ADynamicActor::LoadMeshByIndex(int32 MeshIndex)
{
    if (!IsValid(BakedAsset) || MeshIndex < 0 || MeshIndex >= BakedAsset->GetNumMeshes())
    {
        return nullptr;
    }

    if (TObjectPtr<UStaticMesh>* Existing = MeshCache.Find(MeshIndex))
    {
        return Existing->Get();
    }

    UInstancedEntitySubsystem* InstancedEntities = UInstancedEntitySubsystem::Get(this);
    if (InstancedEntities)
    {
        if (UStaticMesh* SharedMesh = InstancedEntities->FindSharedMesh(ModelReference, MeshIndex))
        {
            MeshCache.Add(MeshIndex, SharedMesh);
            return SharedMesh;
        }
    }

    // Production loading is preload-only. Falling back to the synchronous facade here would
    // rebuild a complete mesh on the game thread and reintroduce the exact spawn hitch the async
    // preload pipeline is designed to remove. A miss means preload coverage/lifetime is broken;
    // fail the assembly instead of freezing the frame.
    UE_LOG(LogTemp, Error,
        TEXT("DynamicActor: preloaded mesh cache miss; refusing synchronous fallback. Model=%s Mesh=%d"),
        *ModelReference, MeshIndex);
    return nullptr;
}

bool ADynamicActor::BeginAsyncMeshPreload()
{
    check(IsInGameThread());
    if (!IsValid(BakedAsset)) return false;

    UInstancedEntitySubsystem* InstancedEntities = UInstancedEntitySubsystem::Get(this);
    const int32 MeshCount = BakedAsset->GetNumMeshes();
    const TArray<FglTFRuntimeNode>& AllNodes = BakedAsset->GetNodes();

    // Group authored ;LOD0..;LOD3 siblings by base name so dynamic models assemble multi-LOD
    // UStaticMeshes instead of spawning separate overlapping LOD1/2/3 components.
    struct FDynamicLodSlots { int32 Slots[4] = { INDEX_NONE, INDEX_NONE, INDEX_NONE, INDEX_NONE }; };
    TMap<FName, FDynamicLodSlots> LodSlotsByBase;
    TSet<int32> UniquePrimaryMeshIndices;
    for (const FglTFRuntimeNode& Node : AllNodes)
    {
        if (Node.MeshIndex < 0 || Node.MeshIndex >= MeshCount) continue;
        const FSimulatorParsedNodeName Parsed = USimulatorNodeTokenLibrary::ParseNodeName(Node.Name);
        const FName BaseKey(*Parsed.BaseName.TrimStartAndEnd());
        int32 LodRank = 0;
        if (Parsed.HasEffectiveToken(TEXT("LOD1"))) LodRank = 1;
        else if (Parsed.HasEffectiveToken(TEXT("LOD2"))) LodRank = 2;
        else if (Parsed.HasEffectiveToken(TEXT("LOD3"))) LodRank = 3;

        if (!BaseKey.IsNone())
        {
            FDynamicLodSlots& Group = LodSlotsByBase.FindOrAdd(BaseKey);
            if (Group.Slots[LodRank] == INDEX_NONE) Group.Slots[LodRank] = Node.MeshIndex;
        }
        if (LodRank == 0)
        {
            UniquePrimaryMeshIndices.Add(Node.MeshIndex);
        }
    }
    // Map each primary LOD0 mesh index to its full ordered LOD chain [LOD0, LOD1, LOD2, LOD3].
    TMap<int32, TArray<int32>> LodChainByPrimaryMesh;
    for (const TPair<FName, FDynamicLodSlots>& Pair : LodSlotsByBase)
    {
        const FDynamicLodSlots& Group = Pair.Value;
        int32 PrimaryIdx = Group.Slots[0];
        if (PrimaryIdx == INDEX_NONE)
        {
            for (int32 r = 1; r < 4; ++r)
            {
                if (Group.Slots[r] != INDEX_NONE) { PrimaryIdx = Group.Slots[r]; break; }
            }
            if (PrimaryIdx != INDEX_NONE) UniquePrimaryMeshIndices.Add(PrimaryIdx);
        }
        if (PrimaryIdx == INDEX_NONE) continue;
        TArray<int32>& Chain = LodChainByPrimaryMesh.FindOrAdd(PrimaryIdx);
        if (Chain.IsEmpty())
        {
            for (int32 r = 0; r < 4; ++r)
            {
                if (Group.Slots[r] != INDEX_NONE) Chain.AddUnique(Group.Slots[r]);
            }
        }
    }

    TArray<int32> MissingMeshIndices;
    MissingMeshIndices.Reserve(UniquePrimaryMeshIndices.Num());
    for (const int32 MeshIndex : UniquePrimaryMeshIndices)
    {
        if (TObjectPtr<UStaticMesh>* Existing = MeshCache.Find(MeshIndex); Existing && IsValid(Existing->Get()))
        {
            continue;
        }
        if (InstancedEntities)
        {
            if (UStaticMesh* Shared = InstancedEntities->FindSharedMesh(ModelReference, MeshIndex))
            {
                MeshCache.Add(MeshIndex, Shared);
                continue;
            }
        }
        MissingMeshIndices.Add(MeshIndex);
    }

    if (MissingMeshIndices.IsEmpty()) return false;

    const uint64 Generation = ++AsyncMeshLoadGeneration;
    PendingAsyncMeshLoads = MissingMeshIndices.Num();
    bAsyncMeshLoadFailed = false;
    bDispatchingAsyncMeshPreload = true;
    PendingAsyncModelReference = ModelReference;
    PendingAsyncObjectName = ObjectName;
    // A resident mesh may invoke its completion inline. Disable physics before dispatch so
    // returning to the outer LoadDynamic call cannot undo a completed registration.
    bLoaded = false;
    ApplyConfigToPhysicsProxy();
    if (Generation != AsyncMeshLoadGeneration || !IsValid(BakedAsset)) return true;
    const FglTFRuntimeStaticMeshConfig BaseMeshConfig = MakeDynamicMeshConfig(this, InstancedEntities);
    TWeakObjectPtr<ADynamicActor> WeakThis(this);

    // Submit every independent range/RuntimeLOD request immediately. The archive preparation work
    // can overlap on workers; independent RuntimeLOD finalizers then run through the bounded-parallel glTFRuntime gate.
    for (const int32 MeshIndex : MissingMeshIndices)
    {
        if (Generation != AsyncMeshLoadGeneration || !IsValid(BakedAsset)) return true;
        const TArray<int32>* LodChain = LodChainByPrimaryMesh.Find(MeshIndex);
        if (LodChain && LodChain->Num() > 1)
        {
            FglTFRuntimeStaticMeshConfig LodConfig = BaseMeshConfig;
            const int32 N = LodChain->Num();
            LodConfig.LODScreenSize.Add(0, 1.0f);
            if (N == 2)
            {
                LodConfig.LODScreenSize.Add(1, 0.25f);
            }
            else if (N == 3)
            {
                LodConfig.LODScreenSize.Add(1, 0.45f);
                LodConfig.LODScreenSize.Add(2, 0.16f);
            }
            else
            {
                LodConfig.LODScreenSize.Add(1, 0.50f);
                LodConfig.LODScreenSize.Add(2, 0.22f);
                LodConfig.LODScreenSize.Add(3, 0.10f);
            }
            BakedAsset->LoadStaticMeshLODsAsyncNative(
                *LodChain,
                [WeakThis, Generation, MeshIndex](UStaticMesh* Mesh)
                {
                    if (ADynamicActor* Self = WeakThis.Get())
                    {
                        Self->HandleAsyncMeshPreloadResult(Generation, MeshIndex, Mesh);
                    }
                },
                LodConfig);
        }
        else
        {
            BakedAsset->LoadStaticMeshAsyncNative(
                MeshIndex,
                [WeakThis, Generation, MeshIndex](UStaticMesh* Mesh)
                {
                    if (ADynamicActor* Self = WeakThis.Get())
                    {
                        Self->HandleAsyncMeshPreloadResult(Generation, MeshIndex, Mesh);
                    }
                },
                BaseMeshConfig);
        }
    }
    if (Generation != AsyncMeshLoadGeneration) return true;
    bDispatchingAsyncMeshPreload = false;
    if (PendingAsyncMeshLoads == 0) FinishAsyncMeshPreload(Generation);
    return true;
}

void ADynamicActor::HandleAsyncMeshPreloadResult(
    const uint64 Generation, const int32 MeshIndex, UStaticMesh* Mesh)
{
    check(IsInGameThread());
    if (Generation != AsyncMeshLoadGeneration || PendingAsyncMeshLoads <= 0) return;
    if (IsValid(Mesh)) MeshCache.Add(MeshIndex, Mesh);
    else bAsyncMeshLoadFailed = true;
    --PendingAsyncMeshLoads;
    if (PendingAsyncMeshLoads == 0 && !bDispatchingAsyncMeshPreload)
    {
        FinishAsyncMeshPreload(Generation);
    }
}

void ADynamicActor::FinishAsyncMeshPreload(const uint64 Generation)
{
    check(IsInGameThread());
    if (Generation != AsyncMeshLoadGeneration || PendingAsyncMeshLoads != 0) return;

    if (bAsyncMeshLoadFailed)
    {
        UE_LOG(LogTemp, Warning, TEXT("DynamicActor: asynchronous mesh preload failed: %s"), *PendingAsyncModelReference);
        MeshCache.Empty();
        BakedAsset = nullptr;
        ApplyConfigToPhysicsProxy();
        return;
    }

    const FString ResumeReference = PendingAsyncModelReference;
    const FString ResumeObjectName = PendingAsyncObjectName;
    bResumingAsyncMeshLoad = true;
    const bool bFinished = LoadDynamic(ResumeReference, ResumeObjectName);
    bResumingAsyncMeshLoad = false;
    if (!bFinished)
    {
        UE_LOG(LogTemp, Warning, TEXT("DynamicActor: async-preloaded model failed during final assembly: %s"), *ResumeReference);
    }
}

bool ADynamicActor::LoadDynamic(const FString& InModelReference, const FString& InObjectName)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("ADynamicActor::LoadDynamic must run on the game thread")))
    {
        return false;
    }

    FResolvedRuntimeModel Model;
    FString ResolveError;
    if (!FRuntimeModelResolver::Resolve(this, InModelReference, Model, ResolveError)
        || Model.Definition.ModelType != EModelDefinitionType::Dynamic
        || Model.Definition.IsVehicle()
        || Model.Definition.IsWeapon())
    {
        UE_LOG(LogTemp, Warning,
            TEXT("DynamicActor: built model rejected. Reference=%s Reason=%s"),
            *InModelReference, *ResolveError);
        return false;
    }

    const bool bResumeAsyncAssembly = bResumingAsyncMeshLoad
        && IsValid(BakedAsset)
        && Model.Reference == ModelReference;
    if (!bResumeAsyncAssembly)
    {
        ClearLoadedComponents();
    }
    ModelReference = Model.Reference;
    bRuntimeResourcesReleased = false;
    BaseName = Model.Definition.Name;
    ObjectName = InObjectName.IsEmpty() ? BaseName : InObjectName;
    if (!LoadConfigJson(Model.DefinitionJson)) return false;

    UInstancedEntitySubsystem* InstancedEntities = UInstancedEntitySubsystem::Get(this);
    if (!InstancedEntities)
    {
        UE_LOG(LogTemp, Warning, TEXT("DynamicActor: instanced entity subsystem is unavailable."));
        ClearLoadedComponents();
        return false;
    }

    FInstancedEntityRegistrationOptions RegistrationOptions;
    RegistrationOptions.bDynamic = Config.bSimulatePhysics && !bRenderOnlyMode;
    RegistrationOptions.bEnableNearCameraFade = true;
    RegistrationOptions.bAllowPhysicsDistanceDeactivation = RegistrationOptions.bDynamic;
    RegistrationOptions.bStoreAsEntityTemplate = true;
    // Always apply critically-damped visual spring interpolation on dynamic entities so pushing
    // and physics motion stay silky-smooth regardless of Async Physics or render/physics FPS ratio.
    RegistrationOptions.InterpolationSpeed = 15.0f;

    // Configure the per-entity physics proxy before registration so the distance manager captures
    // the real collision/simulation state that must be restored after far-distance suspension.
    bLoaded = true;
    ApplyConfigToPhysicsProxy();

    const bool bUseLocalPreview = IsValid(PreviewMaterialOverride);
    FBox TemplateBounds(ForceInit);
    if (bUseLocalPreview && !bResumeAsyncAssembly)
    {
        TArray<FInstancedEntityMeshPart> TemplateParts;
        if (InstancedEntities->TryGetEntityTemplateMeshParts(ModelReference, TemplateParts, TemplateBounds))
        {
            LoadedLocalBounds = TemplateBounds;
            if (LoadedLocalBounds.IsValid)
            {
                Root->SetBoxExtent(MakeSafeOriginCenteredBoxExtent(LoadedLocalBounds), true);
            }
            BuildLocalPreviewMeshes(TemplateParts);
            bLoaded = LocalPreviewMeshComponents.Num() > 0;
            ApplyConfigToPhysicsProxy();
            return bLoaded;
        }
    }

    InstancedRegistrationId = (bResumeAsyncAssembly || bUseLocalPreview) ? INDEX_NONE : InstancedEntities->RegisterEntityFromEntityTemplate(
        ModelReference,
        this,
        Root,
        RegistrationOptions,
        TemplateBounds);
    if (InstancedRegistrationId != INDEX_NONE)
    {
        LoadedLocalBounds = TemplateBounds;
        if (LoadedLocalBounds.IsValid)
        {
            Root->SetBoxExtent(MakeSafeOriginCenteredBoxExtent(LoadedLocalBounds), true);
        }
        ApplyConfigToPhysicsProxy();

        if (HasAuthority())
        {
            ReplicatedModelReference = ModelReference;
            ReplicatedObjectName = ObjectName;
            ForceNetUpdate();
        }
        return true;
    }

    FString LoadError;
    if (!bResumeAsyncAssembly)
    {
        BakedAsset = FRuntimeModelResolver::LoadAssetSynchronously(Model, LoadError);
        if (!IsValid(BakedAsset))
        {
            const FString FailedPath = ModelReference;
            UE_LOG(LogTemp, Warning, TEXT("DynamicActor: failed to load %s: %s"),
                *FailedPath, *LoadError);
            ClearLoadedComponents();
            return false;
        }
    }

    // The facade owns this immutable baked node table for the duration of this load. Referencing it
    // avoids duplicating a potentially large hierarchy for every streamed Dynamic instance.
    const TArray<FglTFRuntimeNode>& Nodes = BakedAsset->GetNodes();
    if (Nodes.Num() > MaxRuntimeDynamicNodeCount)
    {
        UE_LOG(LogTemp, Warning, TEXT("DynamicActor: glTF node count exceeds the runtime safety limit. Path=%s Nodes=%d"),
            *ModelReference, Nodes.Num());
        ClearLoadedComponents();
        return false;
    }

    if (!bResumeAsyncAssembly && BeginAsyncMeshPreload())
    {
        // The actor is accepted immediately but collision/physics stay disabled until every mesh
        // has completed its worker build and the final shared-render registration succeeds.
        return true;
    }

    const int32 MeshCount = BakedAsset->GetNumMeshes();
    const FV3DNodeHierarchy Hierarchy(Nodes);
    const int32 CommonRoot = Hierarchy.FindCommonMeshRoot(MeshCount);
    TArray<FInstancedEntityMeshPart> MeshParts;
    FBox LocalBounds(ForceInit);
    TSet<FName> BasesWithPrimaryLod;
    for (const FglTFRuntimeNode& Node : Nodes)
    {
        if (Node.MeshIndex < 0 || Node.MeshIndex >= MeshCount) continue;
        const FSimulatorParsedNodeName Parsed = USimulatorNodeTokenLibrary::ParseNodeName(Node.Name);
        if (!Parsed.HasEffectiveToken(TEXT("LOD1")) && !Parsed.HasEffectiveToken(TEXT("LOD2"))
            && !Parsed.HasEffectiveToken(TEXT("LOD3")))
        {
            const FName BaseKey(*Parsed.BaseName.TrimStartAndEnd());
            if (!BaseKey.IsNone()) BasesWithPrimaryLod.Add(BaseKey);
        }
    }
    for (const FglTFRuntimeNode& Node : Nodes)
    {
        if (Node.MeshIndex < 0 || Node.MeshIndex >= MeshCount || Node.Transform.ContainsNaN())
        {
            continue;
        }
        const FSimulatorParsedNodeName Parsed = USimulatorNodeTokenLibrary::ParseNodeName(Node.Name);
        if ((Parsed.HasEffectiveToken(TEXT("LOD1")) || Parsed.HasEffectiveToken(TEXT("LOD2"))
            || Parsed.HasEffectiveToken(TEXT("LOD3")))
            && BasesWithPrimaryLod.Contains(FName(*Parsed.BaseName.TrimStartAndEnd())))
        {
            continue;
        }

        UStaticMesh* Mesh = LoadMeshByIndex(Node.MeshIndex);
        if (!IsValid(Mesh))
        {
            continue;
        }

        FTransform PartTransform;
        if (!Hierarchy.TryGetModelTransform(Node, PartTransform, CommonRoot)) continue;
        if (Config.bOverrideLocalTransform)
        {
            PartTransform = PartTransform * Config.LocalTransform;
        }
        if (PartTransform.ContainsNaN())
        {
            continue;
        }

        FInstancedEntityMeshPart& Part = MeshParts.AddDefaulted_GetRef();
        Part.MeshKey = Node.MeshIndex;
        Part.Mesh = Mesh;
        Part.LocalTransform = PartTransform;

        const FBox MeshBounds = Mesh->GetBoundingBox();
        if (MeshBounds.IsValid) LocalBounds += MeshBounds.TransformBy(PartTransform);
    }

    if (MeshParts.Num() == 0)
    {
        UE_LOG(LogTemp, Warning, TEXT("DynamicActor: no renderable mesh nodes were found: %s"), *ModelReference);
        ClearLoadedComponents();
        return false;
    }

    if (LocalBounds.IsValid)
    {
        Root->SetBoxExtent(MakeSafeOriginCenteredBoxExtent(LocalBounds), true);
    }

    if (bUseLocalPreview)
    {
        BuildLocalPreviewMeshes(MeshParts);
        bLoaded = LocalPreviewMeshComponents.Num() > 0;
        LoadedLocalBounds = LocalBounds;
    }
    else
    {
        InstancedRegistrationId = InstancedEntities->RegisterEntity(
            ModelReference,
            this,
            Root,
            MeshParts,
            RegistrationOptions,
            LocalBounds);
        bLoaded = InstancedRegistrationId != INDEX_NONE;
        LoadedLocalBounds = LocalBounds;
    }

    // The shared ISM actor now owns the generated meshes. The baked facade and per-entity cache can
    // be released, allowing unused metadata and streamed dependencies to leave memory.
    MeshCache.Empty();
    BakedAsset = nullptr;

    if (!bLoaded)
    {
        ClearLoadedComponents();
        return false;
    }

    ApplyConfigToPhysicsProxy();
    if (HasAuthority())
    {
        ReplicatedModelReference = ModelReference;
        ReplicatedObjectName = ObjectName;
        ForceNetUpdate();
    }
    return true;
}
