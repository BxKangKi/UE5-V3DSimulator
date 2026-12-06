// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file VehiclePawn.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Vehicle/VehiclePawn.h"
#include "System/V3DAINavigationSubsystem.h"
#include "System/WorldObjectStreamingSubsystem.h"
#include "System/V3DRuntimePolicy.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "Vehicle/V3DVehicleSuspensionPolicy.h"
#include "Gravity/GravityFieldComponent.h"
#include "Gravity/GravityFieldSubsystem.h"
#include "Simulator/NodeTokenLibrary.h"
#include "Camera/CameraComponent.h"
#include "CollisionShape.h"
#include "Character/CharacterComponent.h"
#include "Character/CharacterController.h"
#include "Character/PlayerCharacterController.h"
#include "Components/BoxComponent.h"
#include "GameFramework/Character.h"
#include "Components/CapsuleComponent.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/PlayerController.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Engine/GameInstance.h"
#include "GameFramework/SpringArmComponent.h"
#include "Interface/WaterInteract.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "glTFRuntimeAsset.h"
#include "glTFRuntimeParser.h"
#include "Materials/MaterialInterface.h"
#include "HAL/PlatformTime.h"
#include "Components/LocalLightComponent.h"
#include "Components/RectLightComponent.h"
#include "Components/SpotLightComponent.h"
#include "Model/DynamicPointLightComponent.h"
#include "Model/InstancedEntitySubsystem.h"
#include "Model/V3DNodeHierarchy.h"
#include "Model/ModelData.h"
#include "Model/V3DMaterialOverrideUtils.h"
#include "Simulator/RuntimeModelResolver.h"
#include "Setting/GameSettings.h"
#include "System/GameManagerSubSystem.h"
#include "System/PhysicsHelper.h"
#include "System/SafeFileIO.h"
#include "System/MultiplayerWorldSubSystem.h"
#include "System/V3DRuntimeSafety.h"
#include "System/WorldBakedModelAsset.h"
#include "Net/UnrealNetwork.h"
#include "Vehicle/VehicleSubSystem.h"
#include "World/RailTrackSubsystem.h"
#include "World/BuoyancyComponent.h"
#include "World/WaterActor.h"
#include "Components/AudioComponent.h"
#include "Sound/SoundWaveProcedural.h"
#include "System/RuntimeSoundSubsystem.h"
#include "System/V3DSoundPlayback.h"
#include "World/WorldEnvironmentSubsystem.h"

static bool IsVehicleWheelTaggedName(const FString& Name)
{
    // Project-wide reserved directives are valid only as semicolon-delimited tokens.
    // Legacy aliases such as wheel_, tyre_, _wheel_, and the old ;WHEL typo are intentionally
    // not accepted because they can classify ordinary model names as semantic nodes.
    return USimulatorNodeTokenLibrary::HasEffectiveToken(Name, FName(TEXT("WHEEL")));
}

struct FVehicleWheelVisual
{
    int32 NodeIndex = INDEX_NONE;
    int32 MeshIndex = INDEX_NONE;
    FTransform Transform = FTransform::Identity;
    FVector Center = FVector::ZeroVector;
    float GroundRadius = 1.0f;
    int32 AxleOrder = 0;
};

namespace
{
    constexpr float LoadedWheelGroundContactBuffer = 0.05f;
    constexpr float LoadedVisualBodyGroundClearance = 1.0f;
    constexpr float LoadedPhysicsBodyGroundClearance = 2.0f;
    constexpr float VehiclePhysicsMaxCatchUpSeconds = 1.0f;
    constexpr int32 VehiclePhysicsHardMaxSubsteps = 64;
    constexpr float VehicleTuningMaxForce = 5000000.0f;
    constexpr int32 MaxRuntimeVehicleNodeCount = 500000;
    constexpr float VehicleTuningMaxTorque = 2000000.0f;
    constexpr float VehicleTuningMaxSpeed = 12000.0f;
    constexpr float VehicleTuningMaxGrip = 10.0f;
    constexpr float VehicleWheelHeightOffsetLimit = 200.0f;
    constexpr float VehicleLowSpeedSlopeDampingMaxSpeed = 700.0f;
    constexpr float VehicleLowSpeedSlopeDampingRate = 1.65f;
    constexpr float VehicleLowSpeedSlopeDampingMaxAlpha = 0.22f;

    static FORCEINLINE float ComputeVehicleAeroSpeedAlpha(const float Speed, const float MinimumSpeed)
    {
        // Aerodynamic downforce is speed dependent. Keeping the force at zero near
        // rest prevents idle cars from buzzing on the suspension or ground contacts.
        const float StartSpeed = FMath::Max(1.0f, MinimumSpeed);
        if (Speed <= StartSpeed)
        {
            return 0.0f;
        }

        const float FullSpeed = FMath::Max(StartSpeed + 1.0f, StartSpeed * 2.25f);
        const float Alpha = FMath::Clamp((Speed - StartSpeed) / (FullSpeed - StartSpeed), 0.0f, 1.0f);
        return Alpha * Alpha * (3.0f - 2.0f * Alpha);
    }

    static FBox TransformVehicleBounds(const FBox& LocalBounds, const FTransform& Transform)
    {
        FBox Result(ForceInit);
        if (!LocalBounds.IsValid)
        {
            return Result;
        }

        const FVector Min = LocalBounds.Min;
        const FVector Max = LocalBounds.Max;
        const FVector Corners[8] =
        {
            FVector(Min.X, Min.Y, Min.Z),
            FVector(Min.X, Min.Y, Max.Z),
            FVector(Min.X, Max.Y, Min.Z),
            FVector(Min.X, Max.Y, Max.Z),
            FVector(Max.X, Min.Y, Min.Z),
            FVector(Max.X, Min.Y, Max.Z),
            FVector(Max.X, Max.Y, Min.Z),
            FVector(Max.X, Max.Y, Max.Z)
        };

        for (const FVector& Corner : Corners)
        {
            Result += Transform.TransformPosition(Corner);
        }
        return Result;
    }

    static FglTFRuntimeStaticMeshConfig MakeVehicleMeshConfig(
        AVehiclePawn* Vehicle,
        UInstancedEntitySubsystem* InstancedEntities)
    {
        FglTFRuntimeStaticMeshConfig MeshConfig;
        MeshConfig.Outer = InstancedEntities ? InstancedEntities->GetRuntimeMeshOuter() : Vehicle;
        MeshConfig.CacheMode = EglTFRuntimeCacheMode::ReadWrite;
        MeshConfig.MaterialsConfig.CacheMode = EglTFRuntimeCacheMode::ReadWrite;
        MeshConfig.MaterialsConfig.bGeneratesMipMaps = false;
        const int32 TextureDimensionLimit = UGameSettings::ResolveMaxTextureResolution(Vehicle);
        MeshConfig.MaterialsConfig.ImagesConfig.MaxWidth = TextureDimensionLimit;
        MeshConfig.MaterialsConfig.ImagesConfig.MaxHeight = TextureDimensionLimit;
        MeshConfig.MaterialsConfig.ImagesConfig.bCompressMips = false;
        MeshConfig.MaterialsConfig.ImagesConfig.bStreaming = false;
        MeshConfig.MaterialsConfig.bLoadMipMaps = false;
        MeshConfig.MaterialsConfig.SpecularFactor = 0.5f;
        if (UGameManagerSubSystem* GameManager = UGameManagerSubSystem::GetSubSystem(Vehicle))
        {
            V3DMaterialOverrideUtils::ApplyOverrides(
                GameManager->GetMaterialDefaultReferences(),
                MeshConfig.MaterialsConfig, 1);
        }
        // Unoccupied vehicles preserve solid camera collision without fading; near-camera fade
        // is enabled dynamically when a player takes control of the vehicle.
        MeshConfig.MaterialsConfig.ScalarParamsOverrides.Add(
            TEXT("FadeDistance"), v3d_runtime::material_fade_distance(false));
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

static void GetVehicleExitPawnCapsuleSize(const APawn* PawnToExit, float& OutRadius, float& OutHalfHeight)
{
    OutRadius = 34.0f;
    OutHalfHeight = 88.0f;

    if (const ACharacter* CharacterToExit = Cast<ACharacter>(PawnToExit))
    {
        if (const UCapsuleComponent* Capsule = CharacterToExit->GetCapsuleComponent())
        {
            OutRadius = FMath::Max(1.0f, Capsule->GetScaledCapsuleRadius());
            OutHalfHeight = FMath::Max(OutRadius + 1.0f, Capsule->GetScaledCapsuleHalfHeight());
        }
        return;
    }

    if (IsValid(PawnToExit))
    {
        const FBox PawnBounds = PawnToExit->GetComponentsBoundingBox(true);
        if (PawnBounds.IsValid)
        {
            const FVector Extent = PawnBounds.GetExtent();
            OutRadius = FMath::Max(20.0f, FMath::Max(Extent.X, Extent.Y));
            OutHalfHeight = FMath::Max(OutRadius + 1.0f, Extent.Z);
        }
    }
}

static bool IsVehicleExitLocationInWater(const UObject* WorldContextObject, const FVector& ActorLocation, float CapsuleHalfHeight, float& OutWaterLevel)
{
    float DetectedWaterLevel = OutWaterLevel;
    const float SafeHalfHeight = FMath::Max(1.0f, CapsuleHalfHeight);

    // Probe both the actor origin and the capsule bottom. The origin is useful for deep water,
    // while the bottom catches shallow water where the center may sit slightly above the surface.
    const bool bInWater = AWaterActor::FindWaterLevelAtLocation(WorldContextObject, ActorLocation, DetectedWaterLevel)
        || AWaterActor::FindWaterLevelAtLocation(WorldContextObject, ActorLocation - FVector::UpVector * SafeHalfHeight, DetectedWaterLevel);

    if (bInWater)
    {
        OutWaterLevel = DetectedWaterLevel;
    }
    return bInWater;
}


static void ApplyVehicleWaterExitState(APawn* RestoredPawn, float WaterLevel)
{
    if (!IsValid(RestoredPawn))
    {
        return;
    }

    // Directly refresh the water interaction because the pawn was hidden and collision-disabled
    // while seated in the vehicle, so overlap events can be stale or missing on the exit frame.
    if (IWaterInteract* WaterInteract = Cast<IWaterInteract>(RestoredPawn))
    {
        WaterInteract->EnterWater(WaterLevel);
    }

    if (ACharacter* Character = Cast<ACharacter>(RestoredPawn))
    {
        if (UCharacterMovementComponent* Movement = Character->GetCharacterMovement())
        {
            Movement->StopMovementImmediately();
            Movement->SetMovementMode(MOVE_Swimming);
        }
    }
}

AVehiclePawn::AVehiclePawn()
{
    GravityField = CreateDefaultSubobject<UGravityFieldComponent>(TEXT("GravityField"));
    PrimaryActorTick.bCanEverTick = false;
    PrimaryActorTick.TickGroup = TG_PrePhysics;
    bReplicates = true;
    SetReplicateMovement(true);
    SetNetUpdateFrequency(30.0f);
    SetMinNetUpdateFrequency(10.0f);
    bAsyncPhysicsTickEnabled = false;

    // Always use the force-based wheel simulation by default. The old deterministic ground solver

    // Default to a realistic passenger-car mass. ApplyVehicleBodyPhysicsSettings() pushes this value
    // into the Chaos body so acceleration, suspension support, and tire loads are all based on ~1 ton.
    VehicleMassKg = 1000.0f;

    Body = CreateDefaultSubobject<UBoxComponent>(TEXT("PhysicsBody"));
    SetRootComponent(Body);
    Body->InitBoxExtent(BodyExtent);
    Body->SetCollisionProfileName(TEXT("Vehicle"));
    Body->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
    Body->SetCollisionResponseToChannel(ECC_WorldStatic, ECR_Block);
    Body->SetCollisionResponseToChannel(ECC_WorldDynamic, ECR_Block);
    Body->SetCollisionResponseToChannel(ECC_Visibility, ECR_Block);
    Body->SetCollisionResponseToChannel(ECC_Camera, ECR_Block);

    // SetMassOverrideInKg() and related body updates query physical materials internally.
    // They must not run while Unreal is constructing the native class default object for Cook.
    if (!HasAnyFlags(RF_ClassDefaultObject))
    {
        ApplyVehicleBodyPhysicsSettings();
        Body->SetUseCCD(true);
    }

    LowFrictionPhysicalMaterial = CreateDefaultSubobject<UPhysicalMaterial>(TEXT("VehicleLowFrictionMaterial"));
    if (LowFrictionPhysicalMaterial)
    {
        LowFrictionPhysicalMaterial->Friction = 0.06f;
        LowFrictionPhysicalMaterial->StaticFriction = 0.06f;
        LowFrictionPhysicalMaterial->bOverrideFrictionCombineMode = true;
        LowFrictionPhysicalMaterial->FrictionCombineMode = EFrictionCombineMode::Min;
        LowFrictionPhysicalMaterial->Restitution = 0.0f;
        if (!HasAnyFlags(RF_ClassDefaultObject))
        {
            Body->SetPhysMaterialOverride(LowFrictionPhysicalMaterial);
        }
    }

    BuoyancyComponent = CreateDefaultSubobject<UBuoyancyComponent>(TEXT("Buoyancy"));

    bUseControllerRotationPitch = false;
    bUseControllerRotationYaw = false;
    bUseControllerRotationRoll = false;

    SpringArm = CreateDefaultSubobject<USpringArmComponent>(TEXT("VehicleSpringArm"));
    SpringArm->SetupAttachment(Body);
    SpringArm->PrimaryComponentTick.TickGroup = TG_PostPhysics;
    SpringArm->AddTickPrerequisiteComponent(Body);
    SpringArm->TargetArmLength = TargetCameraArmLength;
    SpringArm->SocketOffset = TargetCameraSocketOffset;
    SpringArm->SetRelativeRotation(FRotator(-12.0f, 0.0f, 0.0f));
    SpringArm->bUsePawnControlRotation = true;
    SpringArm->bInheritPitch = true;
    SpringArm->bInheritYaw = true;
    SpringArm->bInheritRoll = false;
    SpringArm->bEnableCameraLag = true;
    SpringArm->CameraLagSpeed = 28.0f;
    SpringArm->CameraLagMaxDistance = 42.0f;
    SpringArm->bUseCameraLagSubstepping = true;
    SpringArm->CameraLagMaxTimeStep = 1.0f / 120.0f;
    // Keep camera rotation lag disabled so fast orbit spins never stall or reverse at +/-180 deg.
    SpringArm->bEnableCameraRotationLag = false;

    Camera = CreateDefaultSubobject<UCameraComponent>(TEXT("VehicleCamera"));
    Camera->SetupAttachment(SpringArm, USpringArmComponent::SocketName);
    Camera->bUsePawnControlRotation = false;

}

void AVehiclePawn::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
    Super::GetLifetimeReplicatedProps(OutLifetimeProps);
    DOREPLIFETIME(AVehiclePawn, ReplicatedModelReference);
    DOREPLIFETIME(AVehiclePawn, ReplicatedObjectName);
}

void AVehiclePawn::OnRep_VehicleModelReplicationData()
{
    if (ReplicatedModelReference.IsEmpty())
    {
        ClearLoadedVehicleModel();
        return;
    }

    LoadVehicleModel(ReplicatedModelReference, ReplicatedObjectName);
}

void AVehiclePawn::BeginPlay()
{
    Super::BeginPlay();
    ForEachComponent<UPrimitiveComponent>(false, [](UPrimitiveComponent* Comp)
    {
        if (IsValid(Comp)) Comp->SetReceivesDecals(false);
    });
    // The runtime vehicle is tuned as an approximately one-ton car. Force the mass here so
    // older serialized/placed instances cannot keep an unintended lightweight value.
    VehicleMassKg = 1000.0f;
    bAsyncPhysicsTickEnabled = false;
    Body->InitBoxExtent(BodyExtent);
    Body->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
    Body->SetCollisionResponseToChannel(ECC_WorldStatic, ECR_Block);
    Body->SetCollisionResponseToChannel(ECC_WorldDynamic, ECR_Block);
    Body->SetCollisionResponseToChannel(ECC_Visibility, ECR_Block);
    Body->SetCollisionResponseToChannel(ECC_Camera, IsOccupied() ? ECR_Ignore : ECR_Block);
    if (VehicleType == EModelVehicleType::Train)
    {
        Body->SetSimulatePhysics(false);
        Body->SetEnableGravity(false);
    }
    else
    {
        ApplyVehicleBodyPhysicsSettings();
        Body->SetUseCCD(true);
    }
    if (LowFrictionPhysicalMaterial)
    {
        Body->SetPhysMaterialOverride(LowFrictionPhysicalMaterial);
    }
    const bool bClientRenderOnlyVehicle = UMultiplayerWorldSubSystem::ShouldUseClientRenderOnlyStreaming(this) && !HasAuthority();
    if (bClientRenderOnlyVehicle)
    {
        Body->SetSimulatePhysics(false);
        Body->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Body->SetGenerateOverlapEvents(false);
    }
    else if (bVehicleModelLoaded)
    {
        ResetVehiclePoseAboveGround();
    }
    else
    {
        DeactivateVehicleUntilModelLoaded();
    }

    WheelSpinDegrees.Init(0.0f, WheelOffsets.Num());
    WheelSpringLengths.SetNum(WheelOffsets.Num());
    WheelVisualSpringLengths.SetNum(WheelOffsets.Num());
    for (int32 WheelIndex = 0; WheelIndex < WheelOffsets.Num(); ++WheelIndex)
    {
        const float TargetSpringLength = GetTargetWheelSpringLength(WheelIndex);
        WheelSpringLengths[WheelIndex] = TargetSpringLength;
        WheelVisualSpringLengths[WheelIndex] = TargetSpringLength;
    }
    // Resolve the UWorld once so gravity initialization uses one validated context and one lookup.
    const UWorld* const World = GetWorld();
    const float InitialSupportForce = (WheelOffsets.Num() > 0 && World)
        ? FMath::Max(1.0f, VehicleMassKg) * FMath::Max(1.0f, GetGravityMagnitude()) / static_cast<float>(WheelOffsets.Num())
        : 0.0f;
    WheelSuspensionForces.Init(InitialSupportForce, WheelOffsets.Num());
    WheelLateralForces.Init(0.0f, WheelOffsets.Num());
    WheelGrounded.Init(false, WheelOffsets.Num());

    if (!bClientRenderOnlyVehicle && bVehicleModelLoaded)
    {
        if (UVehicleSubSystem* VehicleSubSystem = UVehicleSubSystem::Get(this))
        {
            VehicleSubSystem->RegisterVehicle(this);
        }
    }
}

void AVehiclePawn::SetupPlayerInputComponent(UInputComponent* PlayerInputComponent)
{
    Super::SetupPlayerInputComponent(PlayerInputComponent);
}

float AVehiclePawn::GetVehicleMassScale() const
{
    return FMath::Max(1.0f, VehicleMassKg) / 1000.0f;
}

float AVehiclePawn::GetEffectiveWheelRadius(int32 WheelIndex) const
{
    if (LoadedWheelGroundRadii.IsValidIndex(WheelIndex))
    {
        const float PerWheelRadius = LoadedWheelGroundRadii[WheelIndex];
        if (FMath::IsFinite(PerWheelRadius) && PerWheelRadius > 0.0f)
        {
            return FMath::Max(1.0f, PerWheelRadius);
        }
    }

    return FMath::Max(1.0f, RuntimeWheelRadius > 0.0f ? RuntimeWheelRadius : WheelRadius);
}

float AVehiclePawn::GetPhysicsBodyGroundClearance() const
{
    const float HalfWheelClearance = GetEffectiveWheelRadius() * FMath::Clamp(BodyGroundClearanceWheelRadiusRatio, 0.10f, 1.00f);
    const float ConfiguredClearance = LoadedWheelVisualRestBounds.IsValid
        ? LoadedPhysicsBodyGroundClearance
        : MinimumBodyGroundClearance;

    // Bound the configured clearance by the wheel-relative clearance, retaining a small
    // skid-plate gap for uneven ground.
    return FMath::Max(1.0f, FMath::Min(FMath::Max(0.0f, ConfiguredClearance), HalfWheelClearance));
}

float AVehiclePawn::GetMinimumWheelSpringLength(int32 WheelIndex) const
{
    const float SafeWheelRadius = GetEffectiveWheelRadius(WheelIndex);
    const float CompressionTravel = FMath::Clamp(MaxWheelCompressionTravel, 2.0f, 30.0f);
    const float FallbackMinimum = FMath::Max(3.0f, SafeWheelRadius * 0.30f);
    const float SafeBodyHalfHeight = FMath::Max(0.0f, BodyExtent.Z);
    const float SafeClearance = FMath::Max(0.0f, MinimumWheelBodyClearance);

    auto GetBodyClearanceMinimum = [this, SafeWheelRadius, SafeBodyHalfHeight, SafeClearance, FallbackMinimum](int32 InWheelIndex)
    {
        if (!WheelOffsets.IsValidIndex(InWheelIndex))
        {
            return FallbackMinimum;
        }

        // WheelOffsets are body-local. The chassis underside is at -BodyExtent.Z; therefore
        // a wheel mounted higher inside the wheel well still needs enough spring length to
        // keep the tire crown from crossing through the collision body.
        const float WheelMountHeightAboveBodyBottom = WheelOffsets[InWheelIndex].Z + SafeBodyHalfHeight;
        return FMath::Max(FallbackMinimum, WheelMountHeightAboveBodyBottom + SafeWheelRadius + SafeClearance);
    };

    if (WheelTargetSpringLengths.IsValidIndex(WheelIndex))
    {
        // Runtime glTF wheels already provide an authored ride pose. A single chassis box has no
        // wheel wells, so forcing the tire crown outside that box pushes the rendered wheels down
        // and creates an artificial gap below the body. Preserve the authored pose and reserve only
        // the configured upward compression stroke.
        const float AuthoredTargetLength = FMath::Max(FallbackMinimum + 1.0f, WheelTargetSpringLengths[WheelIndex]);
        return FMath::Max(FallbackMinimum, AuthoredTargetLength - CompressionTravel);
    }

    if (WheelIndex == INDEX_NONE && WheelTargetSpringLengths.Num() > 0)
    {
        float MinimumLength = FallbackMinimum;
        for (const float TargetLength : WheelTargetSpringLengths)
        {
            const float AuthoredTargetLength = FMath::Max(FallbackMinimum + 1.0f, TargetLength);
            MinimumLength = FMath::Max(MinimumLength, AuthoredTargetLength - CompressionTravel);
        }
        return MinimumLength;
    }

    if (WheelOffsets.IsValidIndex(WheelIndex))
    {
        return GetBodyClearanceMinimum(WheelIndex);
    }

    if (WheelIndex == INDEX_NONE && WheelOffsets.Num() > 0)
    {
        float MinimumLength = FallbackMinimum;
        for (int32 Index = 0; Index < WheelOffsets.Num(); ++Index)
        {
            MinimumLength = FMath::Max(MinimumLength, GetBodyClearanceMinimum(Index));
        }
        return MinimumLength;
    }

    return FallbackMinimum;
}

float AVehiclePawn::GetEffectiveSuspensionRestLength(int32 WheelIndex) const
{
    const float MinimumLength = GetMinimumWheelSpringLength(WheelIndex);
    const float CompressionTravel = FMath::Clamp(MaxWheelCompressionTravel, 2.0f, 30.0f);
    const float DroopTravel = FMath::Clamp(MaxWheelDroopTravel, 4.0f, 80.0f);

    const float SafeRideHeightOffset = FMath::Clamp(RideHeightOffset, -30.0f, 30.0f);
    if (WheelTargetSpringLengths.IsValidIndex(WheelIndex))
    {
        const float TargetLength = FMath::Max(
            MinimumLength + 1.0f,
            WheelTargetSpringLengths[WheelIndex] + SafeRideHeightOffset);
        return FMath::Max(TargetLength + DroopTravel, MinimumLength + CompressionTravel + DroopTravel);
    }

    if (WheelIndex == INDEX_NONE && WheelTargetSpringLengths.Num() > 0)
    {
        float MaxLength = FMath::Max(4.0f, SuspensionRestLength);
        for (float TargetLength : WheelTargetSpringLengths)
        {
            MaxLength = FMath::Max(MaxLength, TargetLength + SafeRideHeightOffset + DroopTravel);
        }
        return FMath::Max(MaxLength, MinimumLength + CompressionTravel + DroopTravel);
    }

    return FMath::Max(FMath::Max(4.0f, SuspensionRestLength), MinimumLength + CompressionTravel + DroopTravel);
}

float AVehiclePawn::GetTargetWheelSpringLength(int32 WheelIndex) const
{
    const float MinimumLength = GetMinimumWheelSpringLength(WheelIndex);
    const float RestLength = GetEffectiveSuspensionRestLength(WheelIndex);
    const float CompressionTravel = FMath::Clamp(MaxWheelCompressionTravel, 2.0f, 30.0f);

    const float SafeRideHeightOffset = FMath::Clamp(RideHeightOffset, -30.0f, 30.0f);
    if (WheelTargetSpringLengths.IsValidIndex(WheelIndex))
    {
        return FMath::Clamp(
            WheelTargetSpringLengths[WheelIndex] + SafeRideHeightOffset,
            MinimumLength + 1.0f,
            RestLength - 1.0f);
    }

    if (WheelIndex == INDEX_NONE && WheelTargetSpringLengths.Num() > 0)
    {
        float Sum = 0.0f;
        for (float TargetLength : WheelTargetSpringLengths)
        {
            Sum += TargetLength;
        }
        const float AverageTarget = Sum / static_cast<float>(WheelTargetSpringLengths.Num());
        return FMath::Clamp(AverageTarget + SafeRideHeightOffset, MinimumLength + 1.0f, RestLength - 1.0f);
    }

    // Fallback/default geometry: static ride point is one compression stroke above the safe
    // minimum, with a separate droop stroke below it for slopes and uneven terrain.
    const float RatioTarget = RestLength * FMath::Clamp(LoadedWheelVisualRestLengthRatio, 0.55f, 0.90f);
    const float StrokeTarget = MinimumLength + CompressionTravel;
    return FMath::Clamp(
        FMath::Max(RatioTarget, StrokeTarget) + SafeRideHeightOffset,
        MinimumLength + 1.0f,
        RestLength - 1.0f);
}

void AVehiclePawn::ApplyVehicleBodyPhysicsSettings()
{
    if (!IsValid(Body))
    {
        return;
    }

    const float SafeVehicleMassKg = FMath::IsFinite(VehicleMassKg)
        ? FMath::Clamp(VehicleMassKg, 10.0f, 500000.0f)
        : 1200.0f;
    Body->SetMassOverrideInKg(NAME_None, SafeVehicleMassKg, true);
    Body->SetSimulatePhysics(true);
    Body->SetEnableGravity(true);
    // Native damping is evaluated by the solver without another game-thread feedback loop.
    // It supplements the wheel controller; it cannot guarantee stability for every collision.
    const UPhysicsSettings* BodyPhysSettings = UPhysicsSettings::Get();
    const bool bBodyAsyncPhysics = BodyPhysSettings && BodyPhysSettings->bTickPhysicsAsync;
    Body->SetLinearDamping(bBodyAsyncPhysics ? 0.04f : 0.025f);
    Body->SetAngularDamping(bBodyAsyncPhysics ? 0.85f : 1.4f);
    // Align CoM laterally to the wheel-track centerline so asymmetric body geometry (mirrors/exhausts)
    // cannot induce a constant leftward/rightward yaw drift while driving straight.
    const float CenterOfMassZ = FMath::Clamp(-BodyExtent.Z * 0.55f, -75.0f, -18.0f);
    const float SafeTrackCenterY = FMath::IsFinite(WheelTrackCenterY) ? WheelTrackCenterY : 0.0f;
    Body->SetCenterOfMass(FVector(4.0f, SafeTrackCenterY, CenterOfMassZ), NAME_None);
    Body->SetPhysicsMaxAngularVelocityInRadians(FMath::Clamp(MaxAngularVelocityRadians, 0.5f, 20.0f), false);
    // Cap Chaos collision depenetration speed to prevent NaN AccumulatedImpulse during high-speed impacts.
    if (FBodyInstance* ChassisBody = Body->GetBodyInstance())
    {
        ChassisBody->SetMaxDepenetrationVelocity(600.0f);
    }
}


void AVehiclePawn::RunVehiclePhysicsSteps(float DeltaSeconds)
{
    if (DeltaSeconds <= 0.0f || !IsValid(Body) || !Body->IsSimulatingPhysics())
    {
        return;
    }

    // Evaluate once against the published physics state. Repeating game-thread passes would
    // reuse the same transform, whereas Chaos itself owns integration and force sub-stepping.
    // Keep the actual sample interval for the controller; force application never scales by dt.
    StepVehiclePhysics(DeltaSeconds);
}

void AVehiclePawn::StepVehiclePhysics(float DeltaSeconds)
{
    if (!FMath::IsFinite(DeltaSeconds) || DeltaSeconds <= 0.0f)
    {
        return;
    }
    const float SafeStepSeconds = FMath::Min(DeltaSeconds, VehiclePhysicsMaxCatchUpSeconds);
    if (!bSkipVehicleInputSmoothingForCurrentRun)
    {
        UpdateVehicleInputSmoothing(SafeStepSeconds);
    }
    ApplySuspensionAndDrive(SafeStepSeconds);
}


void AVehiclePawn::UpdateVehicleInputSmoothing(float DeltaSeconds)
{
    const float SafeDeltaSeconds = FMath::Clamp(DeltaSeconds, 0.0f, 0.05f);
    if (SafeDeltaSeconds <= 0.0f)
    {
        return;
    }

    const FVector BodyForward = IsValid(Body) ? Body->GetForwardVector().GetSafeNormal() : GetActorForwardVector().GetSafeNormal();
    const FVector BodyVelocity = IsValid(Body) ? Body->GetPhysicsLinearVelocity() : FVector::ZeroVector;
    const float SignedForwardSpeed = FVector::DotProduct(BodyVelocity, BodyForward);
    const float AbsForwardSpeed = FMath::Abs(SignedForwardSpeed);

    // GTA5-style responsive throttle & crisp braking: braking/reversing against travel bites immediately.
    const float ClampedThrottleTarget = FMath::Clamp(ThrottleInput, -1.0f, 1.0f);
    const bool bBrakingInput = (FMath::Abs(ClampedThrottleTarget) > 0.05f && AbsForwardSpeed > 40.0f
        && FMath::Sign(ClampedThrottleTarget) != FMath::Sign(SignedForwardSpeed))
        || (ClampedThrottleTarget * SmoothedThrottleInput < -KINDA_SMALL_NUMBER);
    const float EffectiveThrottleInterp = bBrakingInput
        ? FMath::Max(16.0f, ThrottleInputInterpSpeed * 2.0f)
        : FMath::Clamp(ThrottleInputInterpSpeed, 0.1f, 2.8f);
    SmoothedThrottleInput = FMath::FInterpTo(
        SmoothedThrottleInput,
        ClampedThrottleTarget,
        SafeDeltaSeconds,
        EffectiveThrottleInterp);
    if (FMath::Abs(ClampedThrottleTarget) < 0.005f && FMath::Abs(SmoothedThrottleInput) < 0.005f)
    {
        SmoothedThrottleInput = 0.0f;
    }

    // Realistic progressive steering wheel motion: smooth wind-up, natural caster self-centering,
    // and fluid countersteering without ever snapping abruptly.
    const float ClampedSteeringTarget = FMath::Clamp(SteeringInput, -1.0f, 1.0f);
    const float CurvedSteeringTarget = FMath::Sign(ClampedSteeringTarget)
        * FMath::Pow(FMath::Abs(ClampedSteeringTarget), FMath::Clamp(SteeringInputCurveExponent, 1.0f, 3.0f));

    const float SpeedAlpha = FMath::Clamp(AbsForwardSpeed / FMath::Max(100.0f, SteeringSpeedForFullAssist), 0.0f, 1.0f);
    const float HighSpeedDamping = FMath::Clamp(SteeringInputSpeedDamping, 0.0f, 0.60f);
    const float TurnInRateScale = FMath::Lerp(1.0f, FMath::Max(0.52f, 1.0f - HighSpeedDamping), SpeedAlpha);

    const bool bReturningTowardCenter = FMath::Abs(CurvedSteeringTarget) < FMath::Abs(SmoothedSteeringInput)
        && (FMath::IsNearlyZero(CurvedSteeringTarget, 0.001f)
            || FMath::Sign(CurvedSteeringTarget) == FMath::Sign(SmoothedSteeringInput));
    const bool bReversingDirection = CurvedSteeringTarget * SmoothedSteeringInput < -KINDA_SMALL_NUMBER;

    float SteeringRate = FMath::Max(0.1f, SteeringInputRiseRate);
    float EffectiveRateScale = TurnInRateScale;
    if (bReturningTowardCenter)
    {
        // Caster self-centering is gentler at standstill and smoothly brisker while rolling.
        SteeringRate = FMath::Max(0.1f, SteeringInputReturnRate);
        const float CasterSpeedAlpha = FMath::Clamp(AbsForwardSpeed / 900.0f, 0.0f, 1.0f);
        EffectiveRateScale = FMath::Lerp(0.68f, 1.08f, CasterSpeedAlpha);
    }
    else if (bReversingDirection)
    {
        // Smooth, responsive countersteering across center (faster than wind-up, never snapping).
        SteeringRate = FMath::Max(0.1f, SteeringInputRiseRate) * 1.35f;
        EffectiveRateScale = FMath::Lerp(1.0f, 0.78f, SpeedAlpha);
    }

    SmoothedSteeringInput = FMath::FInterpConstantTo(
        SmoothedSteeringInput,
        CurvedSteeringTarget,
        SafeDeltaSeconds,
        FMath::Max(0.1f, SteeringRate * EffectiveRateScale));
    if (FMath::Abs(ClampedSteeringTarget) < 0.005f && FMath::Abs(SmoothedSteeringInput) < 0.005f)
    {
        SmoothedSteeringInput = 0.0f;
    }
}

AVehiclePawn::FVehicleParallelControlInput AVehiclePawn::BuildParallelControlInput(float DeltaSeconds) const
{
    FVehicleParallelControlInput Input;
    Input.DeltaSeconds = DeltaSeconds;
    Input.ThrottleInput = ThrottleInput;
    Input.SteeringInput = SteeringInput;
    Input.SmoothedThrottleInput = SmoothedThrottleInput;
    Input.SmoothedSteeringInput = SmoothedSteeringInput;
    Input.ThrottleInputInterpSpeed = ThrottleInputInterpSpeed;
    Input.SteeringInputRiseRate = SteeringInputRiseRate;
    Input.SteeringInputReturnRate = SteeringInputReturnRate;
    Input.SteeringInputSpeedDamping = SteeringInputSpeedDamping;
    Input.SteeringInputCurveExponent = SteeringInputCurveExponent;
    Input.SteeringSpeedForFullAssist = SteeringSpeedForFullAssist;
    Input.BodyForward = IsValid(Body) ? Body->GetForwardVector().GetSafeNormal() : GetActorForwardVector().GetSafeNormal();
    Input.BodyVelocity = IsValid(Body) ? Body->GetPhysicsLinearVelocity() : FVector::ZeroVector;
    return Input;
}

AVehiclePawn::FVehicleParallelControlOutput AVehiclePawn::CalculateParallelControlOutput(const FVehicleParallelControlInput& Input)
{
    FVehicleParallelControlOutput Output;

    const float SafeDeltaSeconds = FMath::Clamp(Input.DeltaSeconds, 0.0f, 0.05f);
    if (SafeDeltaSeconds <= 0.0f)
    {
        return Output;
    }

    const FVector BodyForward = Input.BodyForward.GetSafeNormal();
    const float SignedForwardSpeed = FVector::DotProduct(Input.BodyVelocity, BodyForward);
    const float AbsForwardSpeed = FMath::Abs(SignedForwardSpeed);

    const float ClampedThrottleTarget = FMath::Clamp(Input.ThrottleInput, -1.0f, 1.0f);
    const bool bBrakingInput = (FMath::Abs(ClampedThrottleTarget) > 0.05f && AbsForwardSpeed > 40.0f
        && FMath::Sign(ClampedThrottleTarget) != FMath::Sign(SignedForwardSpeed))
        || (ClampedThrottleTarget * Input.SmoothedThrottleInput < -KINDA_SMALL_NUMBER);
    const float EffectiveThrottleInterp = bBrakingInput
        ? FMath::Max(16.0f, Input.ThrottleInputInterpSpeed * 2.0f)
        : FMath::Clamp(Input.ThrottleInputInterpSpeed, 0.1f, 2.8f);
    Output.SmoothedThrottleInput = FMath::FInterpTo(
        Input.SmoothedThrottleInput,
        ClampedThrottleTarget,
        SafeDeltaSeconds,
        EffectiveThrottleInterp);
    if (FMath::Abs(ClampedThrottleTarget) < 0.005f && FMath::Abs(Output.SmoothedThrottleInput) < 0.005f)
    {
        Output.SmoothedThrottleInput = 0.0f;
    }

    const float ClampedSteeringTarget = FMath::Clamp(Input.SteeringInput, -1.0f, 1.0f);
    const float CurvedSteeringTarget = FMath::Sign(ClampedSteeringTarget)
        * FMath::Pow(FMath::Abs(ClampedSteeringTarget), FMath::Clamp(Input.SteeringInputCurveExponent, 1.0f, 3.0f));

    const float SpeedAlpha = FMath::Clamp(AbsForwardSpeed / FMath::Max(100.0f, Input.SteeringSpeedForFullAssist), 0.0f, 1.0f);
    const float HighSpeedDamping = FMath::Clamp(Input.SteeringInputSpeedDamping, 0.0f, 0.60f);
    const float TurnInRateScale = FMath::Lerp(1.0f, FMath::Max(0.52f, 1.0f - HighSpeedDamping), SpeedAlpha);

    const bool bReturningTowardCenter = FMath::Abs(CurvedSteeringTarget) < FMath::Abs(Input.SmoothedSteeringInput)
        && (FMath::IsNearlyZero(CurvedSteeringTarget, 0.001f)
            || FMath::Sign(CurvedSteeringTarget) == FMath::Sign(Input.SmoothedSteeringInput));
    const bool bReversingDirection = CurvedSteeringTarget * Input.SmoothedSteeringInput < -KINDA_SMALL_NUMBER;

    float SteeringRate = FMath::Max(0.1f, Input.SteeringInputRiseRate);
    float EffectiveRateScale = TurnInRateScale;
    if (bReturningTowardCenter)
    {
        SteeringRate = FMath::Max(0.1f, Input.SteeringInputReturnRate);
        const float CasterSpeedAlpha = FMath::Clamp(AbsForwardSpeed / 900.0f, 0.0f, 1.0f);
        EffectiveRateScale = FMath::Lerp(0.68f, 1.08f, CasterSpeedAlpha);
    }
    else if (bReversingDirection)
    {
        SteeringRate = FMath::Max(0.1f, Input.SteeringInputRiseRate) * 1.35f;
        EffectiveRateScale = FMath::Lerp(1.0f, 0.78f, SpeedAlpha);
    }

    Output.SmoothedSteeringInput = FMath::FInterpConstantTo(
        Input.SmoothedSteeringInput,
        CurvedSteeringTarget,
        SafeDeltaSeconds,
        FMath::Max(0.1f, SteeringRate * EffectiveRateScale));
    if (FMath::Abs(ClampedSteeringTarget) < 0.005f && FMath::Abs(Output.SmoothedSteeringInput) < 0.005f)
    {
        Output.SmoothedSteeringInput = 0.0f;
    }
    Output.bValid = true;
    return Output;
}

void AVehiclePawn::ApplyParallelControlOutput(const FVehicleParallelControlOutput& Output)
{
    if (!Output.bValid)
    {
        return;
    }

    SmoothedThrottleInput = FMath::Clamp(Output.SmoothedThrottleInput, -1.0f, 1.0f);
    SmoothedSteeringInput = FMath::Clamp(Output.SmoothedSteeringInput, -1.0f, 1.0f);
}

void AVehiclePawn::UpdateVehicleFromSubSystem(float DeltaSeconds)
{
    if (!ShouldUpdateVehicleSimulation())
    {
        return;
    }

    if (UMultiplayerWorldSubSystem::ShouldUseClientRenderOnlyStreaming(this) && !HasAuthority())
    {
        return;
    }

    const float SafeFrameDeltaTime = FMath::IsFinite(DeltaSeconds)
        ? FMath::Clamp(DeltaSeconds, 0.0f, VehiclePhysicsMaxCatchUpSeconds) : 0.0f;
    if (SafeFrameDeltaTime <= 0.0f || !IsValid(Body))
    {
        return;
    }

    if (VehicleType == EModelVehicleType::Train)
    {
        UpdateTrainSimulation(SafeFrameDeltaTime);
        UpdateTrainWheelVisuals(SafeFrameDeltaTime);
        UpdateEngineAudioAndCameraLag(SafeFrameDeltaTime);
        return;
    }

    bAsyncPhysicsTickEnabled = false;

    {
        struct FScopedBoolOverride
        {
            bool& Flag;
            const bool PreviousValue;

            FScopedBoolOverride(bool& InFlag, const bool NewValue)
                : Flag(InFlag)
                , PreviousValue(InFlag)
            {
                Flag = NewValue;
            }

            ~FScopedBoolOverride()
            {
                Flag = PreviousValue;
            }
        } SkipInputSmoothingGuard(bSkipVehicleInputSmoothingForCurrentRun, true);

        RunVehiclePhysicsSteps(SafeFrameDeltaTime);
    }

    UpdateWheelVisuals(SafeFrameDeltaTime);
    UpdateEngineAudioAndCameraLag(SafeFrameDeltaTime);
}

bool AVehiclePawn::BuildAsyncStepSnapshot(float DeltaSeconds, FVehicleAsyncStepSnapshot& OutSnapshot)
{
    OutSnapshot = FVehicleAsyncStepSnapshot();
    if (!ShouldUpdateVehicleSimulation())
    {
        return false;
    }

    if (UMultiplayerWorldSubSystem::ShouldUseClientRenderOnlyStreaming(this) && !HasAuthority())
    {
        return false;
    }

    const float SafeFrameDeltaTime = FMath::IsFinite(DeltaSeconds)
        ? FMath::Clamp(DeltaSeconds, 0.0f, VehiclePhysicsMaxCatchUpSeconds) : 0.0f;
    if (SafeFrameDeltaTime <= 0.0f || !IsValid(Body))
    {
        return false;
    }

    if (VehicleType == EModelVehicleType::Train)
    {
        UpdateTrainSimulation(SafeFrameDeltaTime);
        UpdateTrainWheelVisuals(SafeFrameDeltaTime);
        UpdateEngineAudioAndCameraLag(SafeFrameDeltaTime);
        return false;
    }

    if (!Body->IsSimulatingPhysics())
    {
        UpdateWheelVisuals(SafeFrameDeltaTime);
        UpdateEngineAudioAndCameraLag(SafeFrameDeltaTime);
        return false;
    }

    bAsyncPhysicsTickEnabled = false;
    PendingAsyncSnapshot = FVehicleAsyncStepSnapshot();
    PendingAsyncSnapshot.PhysicsObject = Body->GetPhysicsObjectByName(NAME_None);

    {
        const bool bPrevSkipSmoothing = bSkipVehicleInputSmoothingForCurrentRun;
        const bool bPrevCaptureAsync = bCaptureAsyncSnapshotForCurrentRun;
        bSkipVehicleInputSmoothingForCurrentRun = true;
        bCaptureAsyncSnapshotForCurrentRun = (PendingAsyncSnapshot.PhysicsObject != nullptr);
        RunVehiclePhysicsSteps(SafeFrameDeltaTime);
        bCaptureAsyncSnapshotForCurrentRun = bPrevCaptureAsync;
        bSkipVehicleInputSmoothingForCurrentRun = bPrevSkipSmoothing;
    }

    UpdateWheelVisuals(SafeFrameDeltaTime);
    UpdateEngineAudioAndCameraLag(SafeFrameDeltaTime);

    if (PendingAsyncSnapshot.bValid && PendingAsyncSnapshot.PhysicsObject != nullptr)
    {
        OutSnapshot = MoveTemp(PendingAsyncSnapshot);
        PendingAsyncSnapshot = FVehicleAsyncStepSnapshot();
        return true;
    }

    PendingAsyncSnapshot = FVehicleAsyncStepSnapshot();
    return false;
}


void AVehiclePawn::SetDriveInput(float Throttle, float Steering)
{
    if (!IsOccupied() && !IsAutonomousDriving())
    {
        Throttle = 0.0f;
        Steering = 0.0f;
    }
    ThrottleInput = FMath::Clamp(Throttle, -1.0f, 1.0f);
    SteeringInput = FMath::Clamp(Steering, -1.0f, 1.0f);

    if (!HasAuthority())
    {
        ServerSetDriveInput(ThrottleInput, SteeringInput);
    }

    if (IsValid(Body) && Body->IsSimulatingPhysics() && (!FMath::IsNearlyZero(ThrottleInput, 0.01f) || !FMath::IsNearlyZero(SteeringInput, 0.01f)))
    {
        Body->WakeRigidBody();
        Body->WakeAllRigidBodies();
    }
}

void AVehiclePawn::SetThrottleInput(float Throttle)
{
    SetDriveInput(Throttle, SteeringInput);
}

void AVehiclePawn::SetSteeringInput(float Steering)
{
    SetDriveInput(ThrottleInput, Steering);
}

void AVehiclePawn::ServerSetDriveInput_Implementation(float Throttle, float Steering)
{
    if (!IsOccupied() && !IsAutonomousDriving())
    {
        Throttle = 0.0f;
        Steering = 0.0f;
    }
    ThrottleInput = FMath::Clamp(Throttle, -1.0f, 1.0f);
    SteeringInput = FMath::Clamp(Steering, -1.0f, 1.0f);

    if (IsValid(Body) && Body->IsSimulatingPhysics() && (!FMath::IsNearlyZero(ThrottleInput, 0.01f) || !FMath::IsNearlyZero(SteeringInput, 0.01f)))
    {
        Body->WakeRigidBody();
        Body->WakeAllRigidBodies();
    }
}

void AVehiclePawn::SetHandbrakeInput(bool bPressed)
{
    bHandbrakeInput = bPressed;
    if (!HasAuthority())
    {
        ServerSetHandbrakeInput(bHandbrakeInput);
    }

    if (bHandbrakeInput && IsValid(Body) && Body->IsSimulatingPhysics())
    {
        Body->WakeRigidBody();
        Body->WakeAllRigidBodies();
    }
}

void AVehiclePawn::ServerSetHandbrakeInput_Implementation(bool bPressed)
{
    bHandbrakeInput = bPressed;
    if (bHandbrakeInput && IsValid(Body) && Body->IsSimulatingPhysics())
    {
        Body->WakeRigidBody();
        Body->WakeAllRigidBodies();
    }
}

void AVehiclePawn::ClearDriveInput()
{
    ThrottleInput = 0.0f;
    SteeringInput = 0.0f;
    SmoothedThrottleInput = 0.0f;
    SmoothedSteeringInput = 0.0f;
    bHandbrakeInput = false;

    if (!HasAuthority())
    {
        ServerSetDriveInput(0.0f, 0.0f);
        ServerSetHandbrakeInput(false);
    }
}

void AVehiclePawn::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    if (EndPlayReason == EEndPlayReason::Destroyed)
    {
        if (UWorld* World = GetWorld(); World && World->GetNetMode() != NM_Client)
        {
            if (UWorldObjectStreamingSubsystem* Chunks = World->GetSubsystem<UWorldObjectStreamingSubsystem>();
                Chunks && Chunks->IsRunning())
            {
                Chunks->UnregisterObject(this, false);
            }
        }
    }
    StopEngineAudio();
    ClearVehicleLights();

    if (UVehicleSubSystem* VehicleSubSystem = UVehicleSubSystem::Get(this))
    {
        VehicleSubSystem->UnregisterVehicle(this);
    }

    ReleaseRuntimeResources();
    Super::EndPlay(EndPlayReason);
}

void AVehiclePawn::Destroyed()
{
    ReleaseRuntimeResources();
    Super::Destroyed();
}

void AVehiclePawn::ReleaseRuntimeResources()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("AVehiclePawn runtime release must run on the game thread")))
    {
        return;
    }

    ClearDriveInput();
    if (IsOccupied())
    {
        ExitVehicleInternal(true);
    }
    ClearLoadedVehicleModel();
}

void AVehiclePawn::ClearLoadedVehicleModel()
{
    // Invalidate every outstanding native callback before dropping the facade/cache. The worker
    // jobs may still finish, but stale completions can no longer resume or mutate this vehicle.
    StopEngineAudio();
    ++AsyncMeshLoadGeneration;
    PendingAsyncMeshLoads = 0;
    bAsyncMeshLoadFailed = false;
    bResumingAsyncMeshLoad = false;
    bDispatchingAsyncMeshPreload = false;
    PendingAsyncModelReference.Reset();
    PendingAsyncObjectName.Reset();

    if (UVehicleSubSystem* VehicleSubSystem = UVehicleSubSystem::Get(this))
    {
        VehicleSubSystem->UnregisterVehicle(this);
    }

    if (InstancedRenderRegistrationId != INDEX_NONE)
    {
        if (UInstancedEntitySubsystem* InstancedEntities = UInstancedEntitySubsystem::Get(this))
        {
            InstancedEntities->UnregisterEntity(InstancedRenderRegistrationId);
        }
        InstancedRenderRegistrationId = INDEX_NONE;
    }

    ClearVehicleLights();

    // Generated meshes are retained by the shared ISM actor while at least one entity uses the
    // built model member. This actor owns only a temporary load cache and can release it immediately.
    MeshCache.Empty();
    BakedAsset = nullptr;

    LoadedWheelRenderPartIndices.Empty();
    LoadedWheelBaseRotations.Empty();
    LoadedWheelBaseScales.Empty();
    LoadedWheelVisualCenterOffsets.Empty();
    LoadedWheelGroundRadii.Empty();
    WheelOffsets.Empty();
    WheelTargetSpringLengths.Empty();
    WheelSpinDegrees.Empty();
    WheelSpringLengths.Empty();
    WheelVisualSpringLengths.Empty();
    WheelSuspensionForces.Empty();
    WheelLateralForces.Empty();
    WheelGrounded.Empty();
    LoadedBodyVisualBounds.Init();
    LoadedWheelVisualRestBounds.Init();
    RuntimeWheelRadius = 0.0f;

    if (const UClass* VehicleClass = GetClass())
    {
        const AVehiclePawn* Defaults = VehicleClass->GetDefaultObject<AVehiclePawn>();
        if (Defaults && Defaults != this)
        {
            BodyExtent = Defaults->BodyExtent;
        }
    }
    if (IsValid(Body))
    {
        Body->SetBoxExtent(BodyExtent, false);
    }


    ModelReference.Reset();
    BaseName.Reset();
    ObjectName.Reset();
    bVehicleModelLoaded = false;
    ActiveRailTrackId = INDEX_NONE;
    TrainTrackDistanceCm = 0.0f;
    TrainRailDirectionSign = 1.0f;
    TrainSpeedCmPerSec = 0.0f;
    TrainFrontBogieYawDeg = 0.0f;
    TrainRearBogieYawDeg = 0.0f;
    bTrainLockedToRail = false;
    if (HasAuthority())
    {
        ReplicatedModelReference.Reset();
        ReplicatedObjectName.Reset();
    }
    DeactivateVehicleUntilModelLoaded();
}


void AVehiclePawn::ClearVehicleLights()
{
    for (TObjectPtr<ULocalLightComponent>& LightComp : LoadedLightComponents)
    {
        if (IsValid(LightComp))
        {
            LightComp->DestroyComponent();
        }
    }
    LoadedLightComponents.Empty();
}

void AVehiclePawn::SpawnVehicleLights(const TArray<FLightData>& Lights)
{
    ClearVehicleLights();
    if (!IsValid(Body) || Lights.IsEmpty())
    {
        return;
    }

    for (const FLightData& LightData : Lights)
    {
        if (LightData.Location.ContainsNaN() || LightData.Rotation.ContainsNaN())
        {
            continue;
        }
        ULocalLightComponent* SpawnedLight = nullptr;
        const float MaxDraw = FMath::Max(18000.0f, LightData.AttenuationRadius * 4.0f);
        if (LightData.Type == ELightType::Spot)
        {
            USpotLightComponent* SpotLight = NewObject<USpotLightComponent>(this);
            if (SpotLight)
            {
                SpotLight->SetSourceRadius(LightData.SourceRadius);
                SpotLight->SetSoftSourceRadius(LightData.SoftSourceRadius);
                SpotLight->SetSourceLength(LightData.Length);
                SpotLight->SetInnerConeAngle(FMath::Clamp(LightData.InnerConeAngle, 0.0f, 80.0f));
                SpotLight->SetOuterConeAngle(FMath::Clamp(FMath::Max(LightData.InnerConeAngle, LightData.OuterConeAngle), 1.0f, 80.0f));
                SpawnedLight = SpotLight;
            }
        }
        else if (LightData.Type == ELightType::Rect)
        {
            URectLightComponent* RectLight = NewObject<URectLightComponent>(this);
            if (RectLight)
            {
                RectLight->SetSourceWidth(FMath::Max(1.0f, LightData.SourceWidth));
                RectLight->SetSourceHeight(FMath::Max(1.0f, LightData.SourceHeight));
                RectLight->SetBarnDoorAngle(FMath::Clamp(LightData.BarnDoorAngle, 0.0f, 88.0f));
                RectLight->SetBarnDoorLength(FMath::Max(0.0f, LightData.BarnDoorLength));
                SpawnedLight = RectLight;
            }
        }
        else
        {
            UDynamicPointLightComponent* PointLight = NewObject<UDynamicPointLightComponent>(this);
            if (PointLight)
            {
                PointLight->SetSourceRadius(LightData.SourceRadius);
                PointLight->SetSoftSourceRadius(LightData.SoftSourceRadius);
                PointLight->SetSourceLength(LightData.Length);
                PointLight->SetLightDecalFallbackEnabled(false);
                PointLight->SetCullingDistance(MaxDraw);
                SpawnedLight = PointLight;
            }
        }
        if (!SpawnedLight)
        {
            continue;
        }
        AddInstanceComponent(SpawnedLight);
        SpawnedLight->SetMobility(EComponentMobility::Movable);
        SpawnedLight->SetupAttachment(Body);
        SpawnedLight->SetRelativeLocation(LightData.Location);
        SpawnedLight->SetRelativeRotation(LightData.Rotation);
        SpawnedLight->SetLightColor(LightData.Color);
        SpawnedLight->SetAttenuationRadius(LightData.AttenuationRadius);
        SpawnedLight->SetIntensityUnits(LightData.Unit);
        SpawnedLight->SetIntensity(LightData.Intensity);
        SpawnedLight->SetCastShadows(false);
        SpawnedLight->SetIndirectLightingIntensity(0.0f);
        SpawnedLight->bCastVolumetricShadow = false;
        SpawnedLight->bAffectTranslucentLighting = false;
        SpawnedLight->MaxDrawDistance = MaxDraw;
        SpawnedLight->MaxDistanceFadeRange = 3000.0f;
        SpawnedLight->RegisterComponent();
        LoadedLightComponents.Add(SpawnedLight);
    }
}

bool AVehiclePawn::IsWheelMeshName(const FString& Name) const
{
    const FString TrimmedName = Name.TrimStartAndEnd();
    if (TrimmedName.IsEmpty())
    {
        return false;
    }

    if (IsVehicleWheelTaggedName(TrimmedName))
    {
        return true;
    }

    auto GetBaseNameBeforeTag = [](const FString& Value)
    {
        FString Result = Value.TrimStartAndEnd();
        int32 SeparatorIndex = INDEX_NONE;
        if (Result.FindChar(TEXT(';'), SeparatorIndex) && SeparatorIndex >= 0)
        {
            Result = Result.Left(SeparatorIndex).TrimStartAndEnd();
        }
        return Result;
    };

    const FString CandidateBaseName = GetBaseNameBeforeTag(TrimmedName);
    for (const FString& ConfiguredName : WheelMeshNames)
    {
        const FString ConfiguredFullName = ConfiguredName.TrimStartAndEnd();
        if (ConfiguredFullName.IsEmpty())
        {
            continue;
        }

        const FString ConfiguredBaseName = GetBaseNameBeforeTag(ConfiguredFullName);
        if (TrimmedName.Equals(ConfiguredFullName, ESearchCase::IgnoreCase)
            || (!CandidateBaseName.IsEmpty() && CandidateBaseName.Equals(ConfiguredFullName, ESearchCase::IgnoreCase))
            || (!ConfiguredBaseName.IsEmpty() && TrimmedName.Equals(ConfiguredBaseName, ESearchCase::IgnoreCase))
            || (!CandidateBaseName.IsEmpty() && !ConfiguredBaseName.IsEmpty()
                && CandidateBaseName.Equals(ConfiguredBaseName, ESearchCase::IgnoreCase)))
        {
            return true;
        }
    }
    return false;
}

void AVehiclePawn::ResetVehicleTuningToClassDefaults()
{
    const UClass* VehicleClass = GetClass();
    const AVehiclePawn* Defaults = VehicleClass ? VehicleClass->GetDefaultObject<AVehiclePawn>() : nullptr;
    if (!Defaults || Defaults == this)
    {
        return;
    }

    // Reset only designer/player-facing driving tune values. Physical constants such as mass,
    // suspension, gravity, body collision, and center of mass remain owned by code/editor defaults.
    EngineForce = Defaults->EngineForce;
    ReverseForce = Defaults->ReverseForce;
    BrakeForce = Defaults->BrakeForce;
    bEnableAutomaticTransmission = Defaults->bEnableAutomaticTransmission;
    GearRatios = Defaults->GearRatios;
    ReverseGearRatio = Defaults->ReverseGearRatio;
    FinalDriveRatio = Defaults->FinalDriveRatio;
    IdleRPM = Defaults->IdleRPM;
    RedlineRPM = Defaults->RedlineRPM;
    UpshiftRPM = Defaults->UpshiftRPM;
    DownshiftRPM = Defaults->DownshiftRPM;
    GearShiftCooldownSeconds = Defaults->GearShiftCooldownSeconds;
    CurrentGear = 1;
    CurrentEngineRPM = IdleRPM;
    GearShiftCooldownRemaining = 0.0f;
    SteeringTorque = Defaults->SteeringTorque;
    MaxSteeringAngleDegrees = Defaults->MaxSteeringAngleDegrees;
    MinSteeringSpeedFactor = Defaults->MinSteeringSpeedFactor;
    MaxSteeringSpeedFactor = Defaults->MaxSteeringSpeedFactor;
    SteeringSpeedForFullAssist = Defaults->SteeringSpeedForFullAssist;
    SteeringYawRateAssist = Defaults->SteeringYawRateAssist;
    HighSpeedYawAssistStrength = Defaults->HighSpeedYawAssistStrength;
    HighSpeedYawAssistStartSpeed = Defaults->HighSpeedYawAssistStartSpeed;
    SteeringYawDamping = Defaults->SteeringYawDamping;
    MaxSteeringAssistTorque = Defaults->MaxSteeringAssistTorque;
    LowSpeedSteeringYawAssistSpeed = Defaults->LowSpeedSteeringYawAssistSpeed;
    FrontSteeringGripMultiplier = Defaults->FrontSteeringGripMultiplier;
    RearSteeringGripMultiplier = Defaults->RearSteeringGripMultiplier;
    HighSpeedFrontGripBoost = Defaults->HighSpeedFrontGripBoost;
    HighSpeedSteeringAuthorityScale = Defaults->HighSpeedSteeringAuthorityScale;
    LateralGrip = Defaults->LateralGrip;
    MaxLateralGripForce = Defaults->MaxLateralGripForce;
    RollingResistance = Defaults->RollingResistance;
    MaxSpeedForward = Defaults->MaxSpeedForward;
    TireLongitudinalFriction = Defaults->TireLongitudinalFriction;
    TireLateralFriction = Defaults->TireLateralFriction;
    TireCorneringStiffness = Defaults->TireCorneringStiffness;
    TireSlipReferenceSpeed = Defaults->TireSlipReferenceSpeed;
    HighSpeedLateralGripScale = Defaults->HighSpeedLateralGripScale;
    HighSpeedLateralGripSpeed = Defaults->HighSpeedLateralGripSpeed;
    SteeringLateralGripReserve = Defaults->SteeringLateralGripReserve;
    DrivenFrontTorqueShare = Defaults->DrivenFrontTorqueShare;
    EngineBrakingForce = Defaults->EngineBrakingForce;
    HighSpeedSteeringAngleDegrees = Defaults->HighSpeedSteeringAngleDegrees;
    AckermannStrength = Defaults->AckermannStrength;
    AerodynamicDragCoefficient = Defaults->AerodynamicDragCoefficient;
    MaxAerodynamicDrag = Defaults->MaxAerodynamicDrag;
    GroundedDownforceCoefficient = Defaults->GroundedDownforceCoefficient;
    MaxGroundedDownforce = Defaults->MaxGroundedDownforce;
    MinimumDownforceSpeed = Defaults->MinimumDownforceSpeed;
    FrontDownforceCoefficient = Defaults->FrontDownforceCoefficient;
    MaxFrontDownforce = Defaults->MaxFrontDownforce;
    ThrottleFrontDownforce = Defaults->ThrottleFrontDownforce;
    ThrottleInputInterpSpeed = Defaults->ThrottleInputInterpSpeed;
    SteeringInputInterpSpeed = Defaults->SteeringInputInterpSpeed;
    SteeringInputRiseRate = Defaults->SteeringInputRiseRate;
    SteeringInputReturnRate = Defaults->SteeringInputReturnRate;
    SteeringInputSpeedDamping = Defaults->SteeringInputSpeedDamping;
    SteeringInputCurveExponent = Defaults->SteeringInputCurveExponent;
    RideHeightOffset = Defaults->RideHeightOffset;
    WheelHeightOffset = Defaults->WheelHeightOffset;
    FrontWheelHeightOffset = Defaults->FrontWheelHeightOffset;
    RearWheelHeightOffset = Defaults->RearWheelHeightOffset;
    WheelHeightOffsets = Defaults->WheelHeightOffsets;
    WheelSpinDirection = FMath::IsNearlyZero(Defaults->WheelSpinDirection)
        ? -1.0f
        : (Defaults->WheelSpinDirection < 0.0f ? -1.0f : 1.0f);
    WheelMeshNames = Defaults->WheelMeshNames;
    TrainMaxSpeed = Defaults->TrainMaxSpeed;
    TrainAcceleration = Defaults->TrainAcceleration;
    TrainBrakeDeceleration = Defaults->TrainBrakeDeceleration;
    TrainCoastDeceleration = Defaults->TrainCoastDeceleration;
    TrainRailSnapDistance = Defaults->TrainRailSnapDistance;
    TrainRailHeightOffset = Defaults->TrainRailHeightOffset;
    TrainBogieWheelbase = Defaults->TrainBogieWheelbase;
    WheelGroundContactBuffer = Defaults->WheelGroundContactBuffer;
    WheelVisualGroundContactBuffer = Defaults->WheelVisualGroundContactBuffer;
    EngineSoundReference.Reset();
    EngineSoundVolume = 0.55f;
    EngineSoundPitchMin = 0.72f;
    EngineSoundPitchMax = 1.85f;
    BrakeSoundReference.Reset();
    BrakeSoundVolume = 0.72f;
}

bool AVehiclePawn::ApplyVehicleTuningJsonObject(const TSharedPtr<FJsonObject>& JsonObject)
{
    if (!JsonObject.IsValid())
    {
        return false;
    }

    const TSharedPtr<FJsonObject>* NestedObject = nullptr;
    const bool bHasTrainTuning = JsonObject->TryGetObjectField(TEXT("TrainTuning"), NestedObject)
        && NestedObject && NestedObject->IsValid();
    if (!bHasTrainTuning
        && (!JsonObject->TryGetObjectField(TEXT("VehicleTuning"), NestedObject)
            || !NestedObject || !NestedObject->IsValid())) return false;
    const TSharedPtr<FJsonObject> TuningObject = *NestedObject;

    bool bAppliedAnyField = false;
    auto ReadFloat = [TuningObject, &bAppliedAnyField](const TCHAR* Key, float& Target, float MinValue, float MaxValue) -> bool
    {
        if (!TuningObject.IsValid())
        {
            return false;
        }

        double NumberValue = 0.0;
        if (!TuningObject->TryGetNumberField(Key, NumberValue) || !FMath::IsFinite(NumberValue))
        {
            return false;
        }

        Target = static_cast<float>(FMath::Clamp(NumberValue, static_cast<double>(MinValue), static_cast<double>(MaxValue)));
        bAppliedAnyField = true;
        return true;
    };

    ReadFloat(TEXT("MaxSpeedForward"), MaxSpeedForward, 0.0f, VehicleTuningMaxSpeed);

    ReadFloat(TEXT("EngineForce"), EngineForce, 0.0f, VehicleTuningMaxForce);
    ReadFloat(TEXT("ReverseForce"), ReverseForce, 0.0f, VehicleTuningMaxForce);
    ReadFloat(TEXT("BrakeForce"), BrakeForce, 0.0f, VehicleTuningMaxForce);
    ReadFloat(TEXT("EngineBrakingForce"), EngineBrakingForce, 0.0f, VehicleTuningMaxForce);
    ReadFloat(TEXT("RollingResistance"), RollingResistance, 0.0f, 0.20f);

    ReadFloat(TEXT("MaxSteeringAngleDegrees"), MaxSteeringAngleDegrees, 1.0f, 55.0f);
    ReadFloat(TEXT("HighSpeedSteeringAngleDegrees"), HighSpeedSteeringAngleDegrees, 1.0f, 45.0f);
    ReadFloat(TEXT("SteeringYawRateAssist"), SteeringYawRateAssist, 0.0f, VehicleTuningMaxTorque);
    ReadFloat(TEXT("HighSpeedYawAssistStrength"), HighSpeedYawAssistStrength, 0.0f, VehicleTuningMaxTorque);
    ReadFloat(TEXT("HighSpeedYawAssistStartSpeed"), HighSpeedYawAssistStartSpeed, 100.0f, VehicleTuningMaxSpeed);
    ReadFloat(TEXT("SteeringYawDamping"), SteeringYawDamping, 0.0f, VehicleTuningMaxTorque);
    ReadFloat(TEXT("MaxSteeringAssistTorque"), MaxSteeringAssistTorque, 0.0f, VehicleTuningMaxTorque);
    ReadFloat(TEXT("LowSpeedSteeringYawAssistSpeed"), LowSpeedSteeringYawAssistSpeed, 0.0f, VehicleTuningMaxSpeed);
    ReadFloat(TEXT("MinSteeringSpeedFactor"), MinSteeringSpeedFactor, 0.0f, 1.0f);
    ReadFloat(TEXT("MaxSteeringSpeedFactor"), MaxSteeringSpeedFactor, 0.0f, 1.0f);
    ReadFloat(TEXT("SteeringSpeedForFullAssist"), SteeringSpeedForFullAssist, 1.0f, VehicleTuningMaxSpeed);
    ReadFloat(TEXT("AckermannStrength"), AckermannStrength, 0.0f, 1.0f);
    ReadFloat(TEXT("FrontSteeringGripMultiplier"), FrontSteeringGripMultiplier, 0.1f, VehicleTuningMaxGrip);
    ReadFloat(TEXT("RearSteeringGripMultiplier"), RearSteeringGripMultiplier, 0.1f, VehicleTuningMaxGrip);
    ReadFloat(TEXT("HighSpeedFrontGripBoost"), HighSpeedFrontGripBoost, 1.0f, 2.0f);
    ReadFloat(TEXT("HighSpeedSteeringAuthorityScale"), HighSpeedSteeringAuthorityScale, 1.0f, 2.0f);

    ReadFloat(TEXT("LateralGrip"), LateralGrip, 0.1f, VehicleTuningMaxGrip);
    ReadFloat(TEXT("TireLateralForceScale"), TireLateralForceScale, 0.0f, 1.0f);
    ReadFloat(TEXT("MaxLateralGripForce"), MaxLateralGripForce, 0.0f, VehicleTuningMaxForce);
    ReadFloat(TEXT("TireLongitudinalFriction"), TireLongitudinalFriction, 0.1f, VehicleTuningMaxGrip);
    ReadFloat(TEXT("TireLateralFriction"), TireLateralFriction, 0.1f, VehicleTuningMaxGrip);
    ReadFloat(TEXT("TireCorneringStiffness"), TireCorneringStiffness, 0.1f, 100.0f);
    ReadFloat(TEXT("TireSlipReferenceSpeed"), TireSlipReferenceSpeed, 1.0f, VehicleTuningMaxSpeed);
    ReadFloat(TEXT("HighSpeedLateralGripScale"), HighSpeedLateralGripScale, 0.1f, 1.0f);
    ReadFloat(TEXT("HighSpeedLateralGripSpeed"), HighSpeedLateralGripSpeed, 100.0f, VehicleTuningMaxSpeed);
    ReadFloat(TEXT("SteeringLateralGripReserve"), SteeringLateralGripReserve, 0.0f, 0.90f);
    ReadFloat(TEXT("DrivenFrontTorqueShare"), DrivenFrontTorqueShare, 0.0f, 1.0f);

    ReadFloat(TEXT("AerodynamicDragCoefficient"), AerodynamicDragCoefficient, 0.0f, 1.0f);
    ReadFloat(TEXT("MaxAerodynamicDrag"), MaxAerodynamicDrag, 0.0f, VehicleTuningMaxForce);
    ReadFloat(TEXT("GroundedDownforceCoefficient"), GroundedDownforceCoefficient, 0.0f, 1.0f);
    ReadFloat(TEXT("MaxGroundedDownforce"), MaxGroundedDownforce, 0.0f, VehicleTuningMaxForce);
    ReadFloat(TEXT("MinimumDownforceSpeed"), MinimumDownforceSpeed, 0.0f, VehicleTuningMaxSpeed);
    ReadFloat(TEXT("FrontDownforceCoefficient"), FrontDownforceCoefficient, 0.0f, 1.0f);
    ReadFloat(TEXT("MaxFrontDownforce"), MaxFrontDownforce, 0.0f, VehicleTuningMaxForce);
    ReadFloat(TEXT("ThrottleFrontDownforce"), ThrottleFrontDownforce, 0.0f, VehicleTuningMaxForce);

    ReadFloat(TEXT("ThrottleInputInterpSpeed"), ThrottleInputInterpSpeed, 0.1f, 60.0f);
    ReadFloat(TEXT("SteeringInputInterpSpeed"), SteeringInputInterpSpeed, 0.1f, 60.0f);
    ReadFloat(TEXT("SteeringInputRiseRate"), SteeringInputRiseRate, 0.1f, 30.0f);
    ReadFloat(TEXT("SteeringInputReturnRate"), SteeringInputReturnRate, 0.1f, 60.0f);
    ReadFloat(TEXT("SteeringInputSpeedDamping"), SteeringInputSpeedDamping, 0.0f, 1.0f);
    ReadFloat(TEXT("SteeringInputCurveExponent"), SteeringInputCurveExponent, 1.0f, 3.0f);

    ReadFloat(TEXT("RideHeightOffset"), RideHeightOffset, -30.0f, 30.0f);
    ReadFloat(TEXT("WheelHeightOffset"), WheelHeightOffset, -VehicleWheelHeightOffsetLimit, VehicleWheelHeightOffsetLimit);
    ReadFloat(TEXT("FrontWheelHeightOffset"), FrontWheelHeightOffset, -VehicleWheelHeightOffsetLimit, VehicleWheelHeightOffsetLimit);
    ReadFloat(TEXT("RearWheelHeightOffset"), RearWheelHeightOffset, -VehicleWheelHeightOffsetLimit, VehicleWheelHeightOffsetLimit);
    ReadFloat(TEXT("WheelSpinDirection"), WheelSpinDirection, -1.0f, 1.0f);
    WheelSpinDirection = FMath::IsNearlyZero(WheelSpinDirection)
        ? -1.0f
        : (WheelSpinDirection < 0.0f ? -1.0f : 1.0f);
    ReadFloat(TEXT("WheelGroundContactBuffer"), WheelGroundContactBuffer, 0.0f, 6.0f);
    ReadFloat(TEXT("WheelVisualGroundContactBuffer"), WheelVisualGroundContactBuffer, 0.0f, 6.0f);

    const TArray<TSharedPtr<FJsonValue>>* WheelHeightArray = nullptr;
    if (TuningObject->TryGetArrayField(TEXT("WheelHeightOffsets"), WheelHeightArray) && WheelHeightArray)
    {
        TArray<float> ParsedOffsets;
        ParsedOffsets.Reserve(FMath::Min(WheelHeightArray->Num(), 32));
        for (int32 Index = 0; Index < WheelHeightArray->Num() && Index < 32; ++Index)
        {
            double NumberValue = 0.0;
            if (!(*WheelHeightArray)[Index].IsValid() || !(*WheelHeightArray)[Index]->TryGetNumber(NumberValue))
            {
                UE_LOG(LogTemp, Warning, TEXT("VehiclePawn: WheelHeightOffsets[%d] is not numeric and was ignored."), Index);
                ParsedOffsets.Add(0.0f);
                continue;
            }
            ParsedOffsets.Add(FMath::Clamp(
                static_cast<float>(NumberValue),
                -VehicleWheelHeightOffsetLimit,
                VehicleWheelHeightOffsetLimit));
        }
        WheelHeightOffsets = MoveTemp(ParsedOffsets);
        bAppliedAnyField = true;
    }

    const TArray<TSharedPtr<FJsonValue>>* WheelNameArray = nullptr;
    if (TuningObject->TryGetArrayField(TEXT("WheelMeshNames"), WheelNameArray) && WheelNameArray)
    {
        TArray<FString> ParsedNames;
        ParsedNames.Reserve(FMath::Min(WheelNameArray->Num(), 32));
        for (int32 Index = 0; Index < WheelNameArray->Num() && Index < 32; ++Index)
        {
            if (!(*WheelNameArray)[Index].IsValid() || (*WheelNameArray)[Index]->Type != EJson::String)
            {
                UE_LOG(LogTemp, Warning, TEXT("VehiclePawn: WheelMeshNames[%d] is not a string and was ignored."), Index);
                continue;
            }

            FString Name = (*WheelNameArray)[Index]->AsString().TrimStartAndEnd();
            if (Name.IsEmpty() || Name.Len() > 256)
            {
                UE_LOG(LogTemp, Warning, TEXT("VehiclePawn: WheelMeshNames[%d] is empty or too long and was ignored."), Index);
                continue;
            }
            ParsedNames.AddUnique(MoveTemp(Name));
        }
        WheelMeshNames = MoveTemp(ParsedNames);
        bAppliedAnyField = true;
    }
    ReadFloat(TEXT("MaxSpeedForward"), TrainMaxSpeed, 100.0f, VehicleTuningMaxSpeed);
    ReadFloat(TEXT("Acceleration"), TrainAcceleration, 10.0f, 5000.0f);
    ReadFloat(TEXT("BrakeDeceleration"), TrainBrakeDeceleration, 10.0f, 8000.0f);
    ReadFloat(TEXT("CoastDeceleration"), TrainCoastDeceleration, 0.0f, 2000.0f);
    ReadFloat(TEXT("RailSnapDistance"), TrainRailSnapDistance, 50.0f, 5000.0f);
    ReadFloat(TEXT("RailHeightOffset"), TrainRailHeightOffset, -500.0f, 500.0f);
    ReadFloat(TEXT("BogieWheelbase"), TrainBogieWheelbase, 0.0f, 5000.0f);

    FString ParsedEngineSound;
    if (TuningObject->TryGetStringField(TEXT("EngineSound"), ParsedEngineSound)
        || JsonObject->TryGetStringField(TEXT("EngineSound"), ParsedEngineSound))
    {
        EngineSoundReference = ParsedEngineSound.TrimStartAndEnd();
        bAppliedAnyField = true;
    }
    ReadFloat(TEXT("EngineVolume"), EngineSoundVolume, 0.0f, 2.0f);
    ReadFloat(TEXT("EnginePitchMin"), EngineSoundPitchMin, 0.30f, 2.0f);
    ReadFloat(TEXT("EnginePitchMax"), EngineSoundPitchMax, 0.50f, 3.5f);
    EngineSoundPitchMax = FMath::Max(EngineSoundPitchMax, EngineSoundPitchMin);

    FString ParsedBrakeSound;
    if (TuningObject->TryGetStringField(TEXT("BrakeSound"), ParsedBrakeSound)
        || JsonObject->TryGetStringField(TEXT("BrakeSound"), ParsedBrakeSound))
    {
        BrakeSoundReference = ParsedBrakeSound.TrimStartAndEnd();
    }
    ReadFloat(TEXT("BrakeVolume"), BrakeSoundVolume, 0.0f, 2.0f);

    MaxSteeringSpeedFactor = FMath::Max(MaxSteeringSpeedFactor, MinSteeringSpeedFactor);
    HighSpeedSteeringAngleDegrees = FMath::Min(HighSpeedSteeringAngleDegrees, MaxSteeringAngleDegrees);

    EnsureEngineAudioLoaded();
    EnsureBrakeAudioLoaded();

    return bAppliedAnyField;
}

void AVehiclePawn::StopEngineAudio()
{
    ++EngineAudioLoadGeneration;
    LoadedEngineSoundReference.Reset();
    bHasLastEngineAudioLocation = false;
    SmoothedEngineAudioVolume = 0.0f;
    if (IsValid(EngineAudioComponent))
    {
        EngineAudioComponent->Stop();
        EngineAudioComponent->DestroyComponent();
    }
    EngineAudioComponent = nullptr;
    StopBrakeAudio();
}

void AVehiclePawn::StopBrakeAudio()
{
    ++BrakeAudioLoadGeneration;
    LoadedBrakeSoundReference.Reset();
    SmoothedBrakeAudioVolume = 0.0f;
    if (IsValid(BrakeAudioComponent))
    {
        BrakeAudioComponent->Stop();
        BrakeAudioComponent->DestroyComponent();
    }
    BrakeAudioComponent = nullptr;
}

void AVehiclePawn::EnsureBrakeAudioLoaded()
{
    UWorld* World = GetWorld();
    if (!IsValid(World) || World->GetNetMode() == NM_DedicatedServer)
    {
        return;
    }

    const FString TrimmedRef = BrakeSoundReference.TrimStartAndEnd();
    if (TrimmedRef.IsEmpty() || TrimmedRef.Equals(TEXT("none"), ESearchCase::IgnoreCase))
    {
        StopBrakeAudio();
        return;
    }

    if (LoadedBrakeSoundReference == TrimmedRef && IsValid(BrakeAudioComponent))
    {
        return;
    }

    StopBrakeAudio();
    LoadedBrakeSoundReference = TrimmedRef;
    const uint64 Generation = BrakeAudioLoadGeneration;

    URuntimeSoundSubsystem* RuntimeSound = URuntimeSoundSubsystem::Get(this);
    if (!IsValid(RuntimeSound))
    {
        return;
    }

    TWeakObjectPtr<AVehiclePawn> WeakSelf(this);
    RuntimeSound->LoadPcmAsync(TrimmedRef, [WeakSelf, Generation, TrimmedRef](FV3DPcmPtr Pcm, const FString& Error)
    {
        AVehiclePawn* Self = WeakSelf.Get();
        if (!IsValid(Self) || Self->BrakeAudioLoadGeneration != Generation)
        {
            return;
        }
        if (!Pcm.IsValid() || !Pcm->IsValid())
        {
            UE_LOG(LogTemp, Warning, TEXT("VehiclePawn: Failed to load BrakeSound '%s': %s"), *TrimmedRef, *Error);
            return;
        }
        if (!IsValid(Self->Body))
        {
            return;
        }

        USoundWaveProcedural* Wave = V3DSoundPlayback::CreatePcm(Self, MoveTemp(Pcm), true);
        if (!IsValid(Wave))
        {
            return;
        }

        UAudioComponent* Audio = NewObject<UAudioComponent>(Self, NAME_None, RF_Transient);
        if (!IsValid(Audio))
        {
            return;
        }
        Audio->bAutoActivate = false;
        Audio->bAutoDestroy = false;
        Audio->bAllowSpatialization = true;
        Audio->bOverrideAttenuation = true;
        Audio->AttenuationOverrides.bAttenuate = true;
        Audio->AttenuationOverrides.bSpatialize = true;
        Audio->AttenuationOverrides.AttenuationShape = EAttenuationShape::Sphere;
        Audio->AttenuationOverrides.AttenuationShapeExtents = FVector(300.0f, 0.0f, 0.0f);
        Audio->AttenuationOverrides.FalloffDistance = 4200.0f;
        Audio->SetupAttachment(Self->Body);
        Audio->RegisterComponent();
        if (UWorld* CurWorld = Self->GetWorld())
        {
            if (UWorldEnvironmentSubsystem* EnvAudio = CurWorld->GetSubsystem<UWorldEnvironmentSubsystem>())
            {
                EnvAudio->ApplySpatialAudio(Audio);
            }
        }
        Audio->SetSound(Wave);
        Audio->SetVolumeMultiplier(0.0f);
        Audio->SetPitchMultiplier(1.0f);
        Self->BrakeAudioComponent = Audio;
        Self->SmoothedBrakeAudioVolume = 0.0f;
    });
}

void AVehiclePawn::EnsureEngineAudioLoaded()
{
    UWorld* World = GetWorld();
    if (!IsValid(World) || World->GetNetMode() == NM_DedicatedServer)
    {
        return;
    }

    const FString TrimmedRef = EngineSoundReference.TrimStartAndEnd();
    if (TrimmedRef.IsEmpty() || TrimmedRef.Equals(TEXT("none"), ESearchCase::IgnoreCase))
    {
        StopEngineAudio();
        return;
    }

    if (LoadedEngineSoundReference == TrimmedRef && IsValid(EngineAudioComponent))
    {
        return;
    }

    StopEngineAudio();
    LoadedEngineSoundReference = TrimmedRef;
    const uint64 Generation = EngineAudioLoadGeneration;

    URuntimeSoundSubsystem* RuntimeSound = URuntimeSoundSubsystem::Get(this);
    if (!IsValid(RuntimeSound))
    {
        return;
    }

    TWeakObjectPtr<AVehiclePawn> WeakSelf(this);
    RuntimeSound->LoadPcmAsync(TrimmedRef, [WeakSelf, Generation, TrimmedRef](FV3DPcmPtr Pcm, const FString& Error)
    {
        AVehiclePawn* Self = WeakSelf.Get();
        if (!IsValid(Self) || Self->EngineAudioLoadGeneration != Generation)
        {
            return;
        }
        if (!Pcm.IsValid() || !Pcm->IsValid())
        {
            UE_LOG(LogTemp, Warning, TEXT("VehiclePawn: Failed to load EngineSound '%s': %s"), *TrimmedRef, *Error);
            return;
        }
        if (!IsValid(Self->Body))
        {
            return;
        }

        USoundWaveProcedural* Wave = V3DSoundPlayback::CreatePcm(Self, MoveTemp(Pcm), true);
        if (!IsValid(Wave))
        {
            return;
        }

        UAudioComponent* Audio = NewObject<UAudioComponent>(Self, NAME_None, RF_Transient);
        if (!IsValid(Audio))
        {
            return;
        }
        Audio->bAutoDestroy = false;
        Audio->bAutoActivate = false;
        Audio->bAllowSpatialization = true;
        Audio->bOverrideAttenuation = true;
        Audio->AttenuationOverrides.bAttenuate = true;
        Audio->AttenuationOverrides.bSpatialize = true;
        Audio->AttenuationOverrides.FalloffDistance = 4200.0f;
        Audio->AttenuationOverrides.AttenuationShapeExtents = FVector(320.0f, 0.0f, 0.0f);
        Audio->SetupAttachment(Self->Body);
        Audio->RegisterComponent();
        if (UWorld* CurWorld = Self->GetWorld())
        {
            if (UWorldEnvironmentSubsystem* EnvAudio = CurWorld->GetSubsystem<UWorldEnvironmentSubsystem>())
            {
                EnvAudio->ApplySpatialAudio(Audio);
            }
        }
        Audio->SetSound(Wave);
        Audio->SetVolumeMultiplier(0.0f);
        Audio->SetPitchMultiplier(Self->EngineSoundPitchMin);
        Audio->Play();
        Self->EngineAudioComponent = Audio;
        Self->SmoothedEngineAudioPitch = Self->EngineSoundPitchMin;
        Self->SmoothedEngineAudioVolume = 0.0f;
    });
}

void AVehiclePawn::UpdateEngineAudioAndCameraLag(const float DeltaSeconds)
{
    const float SafeDt = FMath::IsFinite(DeltaSeconds) ? FMath::Clamp(DeltaSeconds, 0.0f, 0.1f) : 0.0f;
    if (SafeDt <= 0.0f || !IsValid(Body))
    {
        return;
    }

    const FVector CurrentLoc = GetActorLocation();
    float Speed = 0.0f;
    if (VehicleType == EModelVehicleType::Train)
    {
        Speed = FMath::Abs(TrainSpeedCmPerSec);
    }
    else if (Body->IsSimulatingPhysics())
    {
        const FVector PhysVel = Body->GetPhysicsLinearVelocity();
        Speed = PhysVel.ContainsNaN() ? 0.0f : static_cast<float>(PhysVel.Size());
    }
    else if (bHasLastEngineAudioLocation && !CurrentLoc.ContainsNaN())
    {
        const double Disp = FVector::Distance(CurrentLoc, LastEngineAudioLocation);
        if (FMath::IsFinite(Disp) && Disp < 3000.0)
        {
            Speed = static_cast<float>(Disp / static_cast<double>(SafeDt));
        }
    }
    if (!CurrentLoc.ContainsNaN())
    {
        LastEngineAudioLocation = CurrentLoc;
        bHasLastEngineAudioLocation = true;
    }

    // Dynamically lock SpringArm camera lag speed to vehicle speed and smoothly blend 3-stage camera distance.
    if (IsValid(SpringArm) && IsOccupied())
    {
        const float TargetLagSpeed = FMath::Clamp(28.0f + Speed * 0.025f, 28.0f, 95.0f);
        SpringArm->CameraLagSpeed = FMath::FInterpTo(SpringArm->CameraLagSpeed, TargetLagSpeed, SafeDt, 14.0f);
        SpringArm->CameraLagMaxDistance = 42.0f;
        SpringArm->TargetArmLength = FMath::FInterpTo(SpringArm->TargetArmLength, TargetCameraArmLength, SafeDt, 10.0f);
        SpringArm->SocketOffset = FMath::VInterpTo(SpringArm->SocketOffset, TargetCameraSocketOffset, SafeDt, 10.0f);
    }

    // Hard-brake tire screech audio (active when grounded at speed under handbrake or opposing brake throttle)
    if (IsValid(BrakeAudioComponent))
    {
        float TargetBrakeVol = 0.0f;
        float TargetBrakePitch = 1.0f;
        if (VehicleType != EModelVehicleType::Train && Body->IsSimulatingPhysics() && BrakeSoundVolume > 0.001f)
        {
            const FVector PhysVel = Body->GetPhysicsLinearVelocity();
            const float ForwardSpeed = static_cast<float>(FVector::DotProduct(PhysVel, GetActorForwardVector()));
            const float AbsFwdSpeed = FMath::Abs(ForwardSpeed);
            const bool bOpposingBrake = (FMath::Abs(ThrottleInput) > 0.25f && AbsFwdSpeed > 240.0f
                && (ThrottleInput * ForwardSpeed) < 0.0f);
            const bool bHardBraking = (bHandbrakeInput && Speed > 220.0f) || bOpposingBrake;
            if (bHardBraking)
            {
                const float SpeedAlpha = FMath::Clamp((Speed - 200.0f) / 1400.0f, 0.0f, 1.0f);
                const float Intensity = bHandbrakeInput ? 1.0f : FMath::Clamp(FMath::Abs(ThrottleInput), 0.4f, 1.0f);
                TargetBrakeVol = BrakeSoundVolume * SpeedAlpha * Intensity;
                TargetBrakePitch = FMath::Lerp(0.86f, 1.18f, SpeedAlpha);
            }
        }
        const float BrakeInterp = (TargetBrakeVol > SmoothedBrakeAudioVolume) ? 14.0f : 9.0f;
        SmoothedBrakeAudioVolume = FMath::FInterpTo(SmoothedBrakeAudioVolume, TargetBrakeVol, SafeDt, BrakeInterp);
        if (SmoothedBrakeAudioVolume > 0.005f)
        {
            if (!BrakeAudioComponent->IsPlaying())
            {
                BrakeAudioComponent->Play();
            }
            const float VehicleCatVol = UGameSettings::ResolveEffectiveVolume(this, EAudioVolumeCategory::Vehicle);
            BrakeAudioComponent->SetPitchMultiplier(TargetBrakePitch);
            BrakeAudioComponent->SetVolumeMultiplier(SmoothedBrakeAudioVolume * VehicleCatVol);
        }
        else if (BrakeAudioComponent->IsPlaying())
        {
            BrakeAudioComponent->SetVolumeMultiplier(0.0f);
            BrakeAudioComponent->Stop();
        }
    }

    if (!IsValid(EngineAudioComponent))
    {
        return;
    }

    const bool bOccupiedNow = IsOccupied();
    const bool bAutonomousNow = IsAutonomousDriving();
    const bool bEngineActive = bOccupiedNow || bAutonomousNow || Speed > 25.0f;

    float LoadAlpha = 0.0f;
    if (bOccupiedNow && VehicleType != EModelVehicleType::Train && Body->IsSimulatingPhysics())
    {
        const float RpmAlpha = FMath::Clamp((CurrentEngineRPM - 900.0f) / 5600.0f, 0.0f, 1.0f);
        LoadAlpha = FMath::Clamp(RpmAlpha + FMath::Abs(SmoothedThrottleInput) * 0.16f, 0.0f, 1.0f);
    }
    else
    {
        const float RefSpeed = FMath::Max((VehicleType == EModelVehicleType::Train ? TrainMaxSpeed : MaxSpeedForward) * 0.50f, 1200.0f);
        LoadAlpha = FMath::Clamp(Speed / RefSpeed, 0.0f, 1.0f);
    }

    const float TargetPitch = FMath::Lerp(EngineSoundPitchMin, EngineSoundPitchMax, LoadAlpha);
    float TargetVolume = 0.0f;
    if (bEngineActive && EngineSoundVolume > 0.001f)
    {
        if (bOccupiedNow)
        {
            TargetVolume = EngineSoundVolume * FMath::Lerp(0.55f, 1.0f, LoadAlpha);
        }
        else if (bAutonomousNow)
        {
            TargetVolume = EngineSoundVolume * 0.65f * FMath::Lerp(0.45f, 0.90f, LoadAlpha);
        }
        else
        {
            TargetVolume = EngineSoundVolume * 0.45f * FMath::Clamp(Speed / 600.0f, 0.0f, 1.0f);
        }
    }

    SmoothedEngineAudioPitch = FMath::FInterpTo(SmoothedEngineAudioPitch, TargetPitch, SafeDt, 8.0f);
    SmoothedEngineAudioVolume = FMath::FInterpTo(SmoothedEngineAudioVolume, TargetVolume, SafeDt, 6.0f);

    if (SmoothedEngineAudioVolume > 0.003f)
    {
        if (!EngineAudioComponent->IsPlaying())
        {
            EngineAudioComponent->Play();
        }
        EngineAudioComponent->SetPitchMultiplier(FMath::Clamp(SmoothedEngineAudioPitch, 0.25f, 4.0f));
        const float VehicleCatVol = UGameSettings::ResolveEffectiveVolume(this, EAudioVolumeCategory::Vehicle);
        EngineAudioComponent->SetVolumeMultiplier(SmoothedEngineAudioVolume * VehicleCatVol);
    }
    else if (EngineAudioComponent->IsPlaying())
    {
        EngineAudioComponent->SetVolumeMultiplier(0.0f);
        EngineAudioComponent->Stop();
    }
}

UStaticMesh* AVehiclePawn::LoadMeshByIndex(int32 MeshIndex)
{
    if (MeshIndex < 0)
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

    if (!IsValid(BakedAsset) || MeshIndex >= BakedAsset->GetNumMeshes())
    {
        return nullptr;
    }

    // Vehicle meshes must have completed BeginAsyncMeshPreload before assembly. A synchronous
    // fallback here creates a long game-thread hitch (and can also race physics setup), so fail fast
    // and let the caller reject the incomplete vehicle instead.
    UE_LOG(LogTemp, Error,
        TEXT("VehiclePawn: preloaded mesh cache miss; refusing synchronous fallback. Model=%s Mesh=%d"),
        *ModelReference, MeshIndex);
    return nullptr;
}

bool AVehiclePawn::BeginAsyncMeshPreload()
{
    check(IsInGameThread());
    if (!IsValid(BakedAsset)) return false;

    UInstancedEntitySubsystem* InstancedEntities = UInstancedEntitySubsystem::Get(this);
    TSet<int32> UniqueMeshIndices;
    const int32 MeshCount = BakedAsset->GetNumMeshes();
    for (const FglTFRuntimeNode& Node : BakedAsset->GetNodes())
    {
        if (Node.MeshIndex >= 0 && Node.MeshIndex < MeshCount)
        {
            UniqueMeshIndices.Add(Node.MeshIndex);
        }
    }

    TArray<int32> MissingMeshIndices;
    MissingMeshIndices.Reserve(UniqueMeshIndices.Num());
    for (const int32 MeshIndex : UniqueMeshIndices)
    {
        if (TObjectPtr<UStaticMesh>* Existing = MeshCache.Find(MeshIndex); Existing && IsValid(Existing->Get()))
        {
            continue;
        }
        if (InstancedEntities)
        {
            if (UStaticMesh* SharedMesh = InstancedEntities->FindSharedMesh(ModelReference, MeshIndex))
            {
                MeshCache.Add(MeshIndex, SharedMesh);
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
    const FglTFRuntimeStaticMeshConfig MeshConfig = MakeVehicleMeshConfig(this, InstancedEntities);
    TWeakObjectPtr<AVehiclePawn> WeakThis(this);

    // Fire every independent archive request before waiting for any result. Range reads, decode and
    // RuntimeLOD conversion therefore overlap on workers; independent decoded RuntimeLODs then enter
    // the bounded-parallel glTFRuntime finalizer while exclusive source-parser work remains isolated.
    for (const int32 MeshIndex : MissingMeshIndices)
    {
        BakedAsset->LoadStaticMeshAsyncNative(
            MeshIndex,
            [WeakThis, Generation, MeshIndex](UStaticMesh* Mesh)
            {
                if (AVehiclePawn* Self = WeakThis.Get())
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

void AVehiclePawn::HandleAsyncMeshPreloadResult(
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

void AVehiclePawn::FinishAsyncMeshPreload(const uint64 Generation)
{
    check(IsInGameThread());
    if (Generation != AsyncMeshLoadGeneration || PendingAsyncMeshLoads != 0) return;

    if (bAsyncMeshLoadFailed)
    {
        UE_LOG(LogTemp, Warning, TEXT("VehiclePawn: asynchronous mesh preload failed: %s"),
            *PendingAsyncModelReference);
        ClearLoadedVehicleModel();
        return;
    }

    const FString ResumeReference = PendingAsyncModelReference;
    const FString ResumeObjectName = PendingAsyncObjectName;
    bResumingAsyncMeshLoad = true;
    const bool bFinished = LoadVehicleModel(ResumeReference, ResumeObjectName);
    bResumingAsyncMeshLoad = false;
    if (!bFinished)
    {
        UE_LOG(LogTemp, Warning,
            TEXT("VehiclePawn: async-preloaded model failed during final assembly: %s"),
            *ResumeReference);
    }
}

bool AVehiclePawn::LoadVehicleModel(const FString& InModelReference, const FString& InObjectName)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("AVehiclePawn::LoadVehicleModel must run on the game thread")))
    {
        return false;
    }

    FResolvedRuntimeModel Model;
    FString ResolveError;
    if (!FRuntimeModelResolver::Resolve(this, InModelReference, Model, ResolveError)
        || Model.Definition.ModelType != EModelDefinitionType::Dynamic
        || !Model.Definition.IsVehicle())
    {
        UE_LOG(LogTemp, Warning,
            TEXT("VehiclePawn: built vehicle model rejected. Reference=%s Reason=%s"),
            *InModelReference, *ResolveError);
        return false;
    }

    const bool bResumeAsyncAssembly = bResumingAsyncMeshLoad
        && IsValid(BakedAsset)
        && Model.Reference == ModelReference;
    if (!bResumeAsyncAssembly)
    {
        ClearLoadedVehicleModel();
    }
    ModelReference = Model.Reference;
    BaseName = Model.Definition.Name;
    ObjectName = InObjectName.IsEmpty() ? BaseName : InObjectName;
    VehicleType = Model.Definition.IsTrain()
        ? EModelVehicleType::Train : EModelVehicleType::Car;
    ResetVehicleTuningToClassDefaults();

    FSafeJsonLimits TuningLimits;
    TuningLimits.MaxFileBytes = 16ll * 1024ll * 1024ll;
    TuningLimits.bAllowBackupRecovery = false;
    const FSafeJsonLoadResult TuningJson = FSafeFileIO::ParseJsonText(
        Model.DefinitionJson, TEXT(".v3d vehicle definition"), TuningLimits);
    if (TuningJson.IsSuccess())
    {
        FGravityFieldSettings FieldSettings;
        FString FieldError;
        if (!FGravityFieldSettings::ReadJson(TuningJson.JsonObject, FieldSettings, FieldError))
        { ClearLoadedVehicleModel(); return false; }
        GravityField->ApplyModelSettings(FieldSettings);
        ApplyVehicleTuningJsonObject(TuningJson.JsonObject);
    }

    UInstancedEntitySubsystem* InstancedEntities = UInstancedEntitySubsystem::Get(this);
    if (!InstancedEntities)
    {
        UE_LOG(LogTemp, Warning, TEXT("VehiclePawn: instanced entity subsystem is unavailable."));
        ClearLoadedVehicleModel();
        return false;
    }

    auto BuildRegistrationOptions = [this](const bool bStoreAsVehicleTemplate)
    {
        FInstancedEntityRegistrationOptions Options;
        Options.bDynamic = !UMultiplayerWorldSubSystem::ShouldUseClientRenderOnlyStreaming(this) || HasAuthority();
        Options.bEnableNearCameraFade = IsOccupied();
        Options.bAllowPhysicsDistanceDeactivation = Options.bDynamic;
        Options.bAlwaysRelevant = IsOccupied();
        Options.bStoreAsVehicleTemplate = bStoreAsVehicleTemplate;
        Options.InterpolationSpeed = 16.0f;
        Options.TeleportDistance = 2500.0f;
        Options.MidDistance = 40000.0f;
        Options.PhysicsSuspendDistance = 80000.0f;
        Options.EndCullDistance = 150000.0f;
        Options.MidUpdateInterval = 1.0f / 30.0f;
        Options.FarUpdateInterval = 0.20f;
        return Options;
    };

    auto PrepareLoadedVehicleState = [this]()
    {
        if (LoadedBodyVisualBounds.IsValid && IsValid(Body))
        {
            // LoadedBodyVisualBounds contains only meshes that were not classified as wheels. The
            // model was rebased to this bounds center, so a centered box can use its true half extent
            // rather than the old max(abs(min), abs(max)) approximation that could include the pivot gap.
            const FVector VisualBodyExtent = LoadedBodyVisualBounds.GetExtent().GetAbs();
            BodyExtent.X = FMath::Clamp(VisualBodyExtent.X * 0.96f, 20.0f, 1200.0f);
            BodyExtent.Y = FMath::Clamp(VisualBodyExtent.Y * 0.94f, 20.0f, 800.0f);
            float CollisionHalfHeight = FMath::Clamp(VisualBodyExtent.Z * 0.90f, 8.0f, 600.0f);

            // Keep the chassis collider above every authored tire bottom. This is calculated from the
            // per-wheel radius and configured wheel offsets, so an oversized wheel AABB cannot lift all
            // other wheels and the box never reaches the road before the tires do.
            float HighestWheelBottom = -TNumericLimits<float>::Max();
            for (int32 WheelIndex = 0; WheelIndex < WheelOffsets.Num(); ++WheelIndex)
            {
                const float WheelBottom = WheelOffsets[WheelIndex].Z
                    - GetTargetWheelSpringLength(WheelIndex)
                    - GetEffectiveWheelRadius(WheelIndex);
                if (FMath::IsFinite(WheelBottom))
                {
                    // The wheel bottom closest to the chassis is the strict limit. Using the lowest
                    // tire bottom allowed the box to extend below a smaller/offset wheel and touch
                    // the road before that wheel, making the rendered vehicle appear to float.
                    HighestWheelBottom = FMath::Max(HighestWheelBottom, WheelBottom);
                }
            }
            if (HighestWheelBottom > -TNumericLimits<float>::Max())
            {
                const float MaximumCollisionHalfHeight = FMath::Max(8.0f, -HighestWheelBottom - 1.0f);
                CollisionHalfHeight = FMath::Min(CollisionHalfHeight, MaximumCollisionHalfHeight);
            }

            BodyExtent.Z = FMath::Clamp(CollisionHalfHeight, 8.0f, 600.0f);
            Body->SetBoxExtent(BodyExtent, true);
        }

        WheelTrackCenterY = 0.0f;
        if (WheelOffsets.Num() > 0)
        {
            float MinWheelY = WheelOffsets[0].Y;
            float MaxWheelY = WheelOffsets[0].Y;
            for (const FVector& Offset : WheelOffsets)
            {
                if (FMath::IsFinite(Offset.Y))
                {
                    MinWheelY = FMath::Min(MinWheelY, Offset.Y);
                    MaxWheelY = FMath::Max(MaxWheelY, Offset.Y);
                }
            }
            const float MidY = 0.5f * (MinWheelY + MaxWheelY);
            WheelTrackCenterY = FMath::IsFinite(MidY) ? MidY : 0.0f;
        }
        CurrentGear = 1;
        CurrentEngineRPM = IdleRPM;
        GearShiftCooldownRemaining = 0.0f;

        WheelSpinDegrees.Init(0.0f, WheelOffsets.Num());
        WheelSpringLengths.SetNum(WheelOffsets.Num());
        WheelVisualSpringLengths.SetNum(WheelOffsets.Num());
        for (int32 WheelIndex = 0; WheelIndex < WheelOffsets.Num(); ++WheelIndex)
        {
            const float TargetSpringLength = GetTargetWheelSpringLength(WheelIndex);
            WheelSpringLengths[WheelIndex] = TargetSpringLength;
            WheelVisualSpringLengths[WheelIndex] = TargetSpringLength;
        }
        WheelSuspensionForces.Init(0.0f, WheelOffsets.Num());
        WheelLateralForces.Init(0.0f, WheelOffsets.Num());
        WheelGrounded.Init(false, WheelOffsets.Num());

        bVehicleModelLoaded = true;
        // Normalize the chassis pose before enabling collision/physics. Otherwise an imported/spawned
        // pitch or roll can preload one side of the suspension during Chaos' first step.
        if (!UMultiplayerWorldSubSystem::ShouldUseClientRenderOnlyStreaming(this) || HasAuthority())
        {
            ResetVehiclePoseAboveGround();
        }
        ActivateVehicleAfterModelLoad();
    };

    auto FinishSuccessfulModelLoad = [this]()
    {
        UpdateWheelVisuals(0.0f);

        if (HasAuthority())
        {
            ReplicatedModelReference = ModelReference;
            ReplicatedObjectName = ObjectName;
            ForceNetUpdate();
        }
    };

    // Reuse the shared vehicle model while at least one instance still owns the resource. This
    // avoids reopening and reparsing the glTF file for every vehicle while keeping JSON tuning per entity.
    FInstancedVehicleTemplateData CachedVehicleTemplate;
    if (InstancedEntities->GetVehicleTemplateData(ModelReference, CachedVehicleTemplate))
    {
        LoadedWheelRenderPartIndices = CachedVehicleTemplate.WheelPartIndices;
        LoadedWheelBaseRotations = CachedVehicleTemplate.WheelBaseRotations;
        LoadedWheelBaseScales = CachedVehicleTemplate.WheelBaseScales;
        LoadedWheelVisualCenterOffsets = CachedVehicleTemplate.WheelVisualCenterOffsets;
        WheelOffsets = CachedVehicleTemplate.AuthoredWheelOffsets;
        WheelTargetSpringLengths = CachedVehicleTemplate.WheelTargetSpringLengths;
        LoadedWheelGroundRadii = CachedVehicleTemplate.WheelGroundRadii;
        LoadedBodyVisualBounds = CachedVehicleTemplate.BodyVisualBounds;
        LoadedWheelVisualRestBounds = CachedVehicleTemplate.WheelVisualRestBounds;
        RuntimeWheelRadius = CachedVehicleTemplate.RuntimeWheelRadius;

        ApplyConfiguredWheelHeightOffsets();
        PrepareLoadedVehicleState();

        const FInstancedEntityRegistrationOptions RegistrationOptions = BuildRegistrationOptions(false);
        InstancedRenderRegistrationId = InstancedEntities->RegisterVehicleEntityFromTemplate(
            ModelReference,
            this,
            Body,
            RegistrationOptions);
        if (InstancedRenderRegistrationId == INDEX_NONE)
        {
            UE_LOG(LogTemp, Warning,
                TEXT("VehiclePawn: failed to register cached vehicle model for %s"),
                *ModelReference);
            ClearLoadedVehicleModel();
            return false;
        }

        // A second vehicle may have populated the shared template while this vehicle was
        // asynchronously preparing meshes. Drop any now-redundant local preload state.
        SpawnVehicleLights(CachedVehicleTemplate.AuthoredLights);
        MeshCache.Empty();
        BakedAsset = nullptr;
        FinishSuccessfulModelLoad();
        return true;
    }

    FString LoadError;
    if (!bResumeAsyncAssembly)
    {
        BakedAsset = FRuntimeModelResolver::LoadAssetSynchronously(Model, LoadError);
    }
    if (!IsValid(BakedAsset))
    {
        UE_LOG(LogTemp, Warning, TEXT("VehiclePawn: failed to load vehicle model %s: %s"),
            *ModelReference, *LoadError);
        ClearLoadedVehicleModel();
        return false;
    }

    // Node metadata already belongs to the baked facade; keep a view instead of allocating a
    // second hierarchy while this vehicle builds its component layout.
    const TArray<FglTFRuntimeNode>& Nodes = BakedAsset->GetNodes();
    if (Nodes.Num() > MaxRuntimeVehicleNodeCount)
    {
        UE_LOG(LogTemp, Warning, TEXT("VehiclePawn: glTF node count exceeds the runtime safety limit. Path=%s Nodes=%d"),
            *ModelReference, Nodes.Num());
        ClearLoadedVehicleModel();
        return false;
    }

    if (!bResumeAsyncAssembly && BeginAsyncMeshPreload())
    {
        // Keep the vehicle inactive while independent mesh payloads are being prepared. The actor
        // is accepted immediately; final render registration/physics activation happens on resume.
        if (PendingAsyncMeshLoads > 0) DeactivateVehicleUntilModelLoaded();
        return true;
    }

    const int32 MeshCount = BakedAsset->GetNumMeshes();
    const FV3DNodeHierarchy Hierarchy(Nodes);

    FModelData ParsedModelData;
    if (TuningJson.IsSuccess() && TuningJson.JsonObject.IsValid())
    {
        const TSharedPtr<FJsonObject>* ModelSubObj = nullptr;
        if (TuningJson.JsonObject->TryGetObjectField(TEXT("Model"), ModelSubObj) && ModelSubObj && (*ModelSubObj).IsValid())
        {
            ParsedModelData.Deserialization(*ModelSubObj);
        }
        if (ParsedModelData.MeshData.IsEmpty())
        {
            ParsedModelData.Deserialization(TuningJson.JsonObject);
        }
    }

    TArray<FInstancedEntityMeshPart> RenderParts;
    TArray<FVehicleWheelVisual> WheelNodes;
    TArray<FLightData> AuthoredLights;
    int32 BodyRenderPartCount = 0;

    for (const FglTFRuntimeNode& Node : Nodes)
    {
        if (Node.MeshIndex < 0 || Node.MeshIndex >= MeshCount)
        {
            continue;
        }

        UStaticMesh* Mesh = LoadMeshByIndex(Node.MeshIndex);
        if (!IsValid(Mesh))
        {
            continue;
        }

        FTransform NodeWorldTransform;
        if (!Hierarchy.TryGetModelTransform(Node, NodeWorldTransform))
        {
            continue;
        }

        const FString MeshName = BakedAsset->GetMeshName(Node.MeshIndex);
        if (!ParsedModelData.MeshData.IsEmpty())
        {
            const FMeshData* AuthoredMeshSettings = !MeshName.IsEmpty() ? ParsedModelData.MeshData.Find(FName(*MeshName)) : nullptr;
            if (!AuthoredMeshSettings && !Node.Name.IsEmpty())
            {
                AuthoredMeshSettings = ParsedModelData.MeshData.Find(FName(*Node.Name));
            }
            if (AuthoredMeshSettings)
            {
                for (const FLightData& RawLight : AuthoredMeshSettings->Lights)
                {
                    FLightData TransformedLight = RawLight;
                    TransformedLight.Location = NodeWorldTransform.TransformPosition(RawLight.Location);
                    TransformedLight.Rotation = (NodeWorldTransform.GetRotation() * RawLight.Rotation.Quaternion()).Rotator();
                    if (!TransformedLight.Location.ContainsNaN())
                    {
                        AuthoredLights.Add(MoveTemp(TransformedLight));
                    }
                }
            }
        }
        if (IsWheelMeshName(Node.Name) || IsWheelMeshName(MeshName))
        {
            FVehicleWheelVisual& WheelVisual = WheelNodes.AddDefaulted_GetRef();
            WheelVisual.NodeIndex = Node.Index;
            WheelVisual.MeshIndex = Node.MeshIndex;
            WheelVisual.Transform = NodeWorldTransform;
            const FBox MeshBounds = Mesh->GetBoundingBox();
            WheelVisual.Center = NodeWorldTransform.TransformPosition(
                MeshBounds.IsValid ? MeshBounds.GetCenter() : FVector::ZeroVector);
            const FBox WheelBounds = TransformVehicleBounds(MeshBounds, NodeWorldTransform);
            const double CenterToBottom = WheelBounds.IsValid
                ? WheelVisual.Center.Z - WheelBounds.Min.Z : 0.0;
            WheelVisual.GroundRadius = FMath::IsFinite(CenterToBottom) && CenterToBottom > 0.0
                ? FMath::Max(1.0f, static_cast<float>(CenterToBottom))
                : FMath::Max(1.0f, WheelRadius);
            RuntimeWheelRadius = FMath::Max(RuntimeWheelRadius, WheelVisual.GroundRadius);
            continue;
        }

        FInstancedEntityMeshPart& RenderPart = RenderParts.AddDefaulted_GetRef();
        RenderPart.MeshKey = Node.MeshIndex;
        RenderPart.Mesh = Mesh;
        RenderPart.LocalTransform = NodeWorldTransform;
        ++BodyRenderPartCount;

        const FBox BodyMeshBounds = TransformVehicleBounds(Mesh->GetBoundingBox(), NodeWorldTransform);
        if (BodyMeshBounds.IsValid)
        {
            LoadedBodyVisualBounds += BodyMeshBounds.Min;
            LoadedBodyVisualBounds += BodyMeshBounds.Max;
        }
    }

    // glTF vehicle roots may use any scene pivot. Center the physics proxy on the body-only bounds
    // in all three axes before deriving wheel mounts. Wheel meshes have already been separated, so
    // they can never enlarge the chassis hitbox. Applying the same offset to body and wheels preserves
    // the authored relationship while keeping the box collider aligned to the visible chassis.
    if (LoadedBodyVisualBounds.IsValid)
    {
        const FVector AuthoredBodyCenter = LoadedBodyVisualBounds.GetCenter();
        if (!AuthoredBodyCenter.ContainsNaN())
        {
            const FVector ModelToPhysicsOffset = -AuthoredBodyCenter;
            for (FInstancedEntityMeshPart& RenderPart : RenderParts)
            {
                RenderPart.LocalTransform.AddToTranslation(ModelToPhysicsOffset);
            }
            for (FVehicleWheelVisual& WheelVisual : WheelNodes)
            {
                WheelVisual.Transform.AddToTranslation(ModelToPhysicsOffset);
                WheelVisual.Center += ModelToPhysicsOffset;
            }
            for (FLightData& LightItem : AuthoredLights)
            {
                LightItem.Location += ModelToPhysicsOffset;
            }
            LoadedBodyVisualBounds.Min += ModelToPhysicsOffset;
            LoadedBodyVisualBounds.Max += ModelToPhysicsOffset;
        }
    }

    // glTF pivots can be shared by every wheel. Use actual mesh centres and a strict total
    // order, then group nearby X positions into axles for front-to-back, right-to-left JSON slots.
    WheelNodes.Sort([](const FVehicleWheelVisual& A, const FVehicleWheelVisual& B)
    {
        return A.Center.X == B.Center.X ? A.NodeIndex < B.NodeIndex : A.Center.X > B.Center.X;
    });
    int32 AxleOrder = 0;
    double AxleX = WheelNodes.IsEmpty() ? 0.0 : WheelNodes[0].Center.X;
    const double AxleTolerance = FMath::Max(1.0, static_cast<double>(RuntimeWheelRadius) * 0.5);
    for (FVehicleWheelVisual& Wheel : WheelNodes)
    {
        if (AxleX - Wheel.Center.X > AxleTolerance)
        {
            ++AxleOrder;
            AxleX = Wheel.Center.X;
        }
        Wheel.AxleOrder = AxleOrder;
    }
    WheelNodes.Sort([](const FVehicleWheelVisual& A, const FVehicleWheelVisual& B)
    {
        if (A.AxleOrder != B.AxleOrder) return A.AxleOrder < B.AxleOrder;
        return A.Center.Y == B.Center.Y ? A.NodeIndex < B.NodeIndex : A.Center.Y > B.Center.Y;
    });
    // Compute once from the complete radius set. Re-reading the accumulating target array here
    // used to apply RideHeightOffset repeatedly and produce different left/right spring mounts.
    const float VisualRestLength = V3DVehicleSuspensionPolicy::AuthoredRestLength(
        GetEffectiveWheelRadius(INDEX_NONE), SuspensionRestLength, MaxWheelCompressionTravel,
        MaxWheelDroopTravel, LoadedWheelVisualRestLengthRatio);

    for (const FVehicleWheelVisual& WheelNode : WheelNodes)
    {
        UStaticMesh* Mesh = LoadMeshByIndex(WheelNode.MeshIndex);
        if (!IsValid(Mesh))
        {
            continue;
        }

        const int32 RenderPartIndex = RenderParts.Num();
        FInstancedEntityMeshPart& RenderPart = RenderParts.AddDefaulted_GetRef();
        RenderPart.MeshKey = WheelNode.MeshIndex;
        RenderPart.Mesh = Mesh;
        RenderPart.LocalTransform = WheelNode.Transform;
        LoadedWheelRenderPartIndices.Add(RenderPartIndex);
        LoadedWheelBaseRotations.Add(WheelNode.Transform.GetRotation().GetNormalized());
        LoadedWheelBaseScales.Add(WheelNode.Transform.GetScale3D());

        const FBox MeshBounds = Mesh->GetBoundingBox();
        const FVector MeshCenterOffset = MeshBounds.IsValid ? MeshBounds.GetCenter() : FVector::ZeroVector;
        LoadedWheelVisualCenterOffsets.Add(MeshCenterOffset);

        const FVector AuthoredWheelCenter = WheelNode.Transform.TransformPosition(MeshCenterOffset);
        const FBox WheelBodyBounds = TransformVehicleBounds(MeshBounds, WheelNode.Transform);
        if (WheelBodyBounds.IsValid)
        {
            LoadedWheelVisualRestBounds += WheelBodyBounds.Min;
            LoadedWheelVisualRestBounds += WheelBodyBounds.Max;
        }
        LoadedWheelGroundRadii.Add(WheelNode.GroundRadius);

        WheelOffsets.Add(AuthoredWheelCenter + FVector(0.0f, 0.0f, VisualRestLength));
        WheelTargetSpringLengths.Add(VisualRestLength);
    }

    // No procedural/default vehicle is created. A valid vehicle needs authored body and wheel meshes.
    if (BodyRenderPartCount == 0 || WheelOffsets.Num() == 0 || RenderParts.Num() == 0)
    {
        UE_LOG(LogTemp, Warning,
            TEXT("VehiclePawn: vehicle requires at least one body mesh and one wheel mesh (name tag or JSON WheelMeshNames). Load skipped: %s"),
            *ModelReference);
        ClearLoadedVehicleModel();
        return false;
    }

    const TArray<FVector> AuthoredWheelOffsets = WheelOffsets;
    ApplyConfiguredWheelHeightOffsets();
    PrepareLoadedVehicleState();

    FBox CombinedLocalBounds = LoadedBodyVisualBounds;
    if (LoadedWheelVisualRestBounds.IsValid)
    {
        CombinedLocalBounds += LoadedWheelVisualRestBounds.Min;
        CombinedLocalBounds += LoadedWheelVisualRestBounds.Max;
    }

    const FInstancedEntityRegistrationOptions RegistrationOptions = BuildRegistrationOptions(true);
    InstancedRenderRegistrationId = InstancedEntities->RegisterEntity(
        ModelReference,
        this,
        Body,
        RenderParts,
        RegistrationOptions,
        CombinedLocalBounds);
    if (InstancedRenderRegistrationId == INDEX_NONE)
    {
        UE_LOG(LogTemp, Warning, TEXT("VehiclePawn: failed to register instanced renderer for %s"), *ModelReference);
        ClearLoadedVehicleModel();
        return false;
    }

    FInstancedVehicleTemplateData VehicleTemplateData;
    VehicleTemplateData.WheelPartIndices = LoadedWheelRenderPartIndices;
    VehicleTemplateData.WheelBaseRotations = LoadedWheelBaseRotations;
    VehicleTemplateData.WheelBaseScales = LoadedWheelBaseScales;
    VehicleTemplateData.WheelVisualCenterOffsets = LoadedWheelVisualCenterOffsets;
    VehicleTemplateData.AuthoredWheelOffsets = AuthoredWheelOffsets;
    VehicleTemplateData.WheelTargetSpringLengths = WheelTargetSpringLengths;
    VehicleTemplateData.WheelGroundRadii = LoadedWheelGroundRadii;
    VehicleTemplateData.BodyVisualBounds = LoadedBodyVisualBounds;
    VehicleTemplateData.WheelVisualRestBounds = LoadedWheelVisualRestBounds;
    VehicleTemplateData.CombinedLocalBounds = CombinedLocalBounds;
    VehicleTemplateData.RuntimeWheelRadius = RuntimeWheelRadius;
    VehicleTemplateData.AuthoredLights = AuthoredLights;
    SpawnVehicleLights(AuthoredLights);
    if (!InstancedEntities->StoreVehicleTemplateData(ModelReference, VehicleTemplateData))
    {
        UE_LOG(LogTemp, Warning,
            TEXT("VehiclePawn: shared vehicle metadata could not be cached; this instance remains usable. Path=%s"),
            *ModelReference);
    }

    // The shared ISM actor now retains the meshes. This vehicle no longer needs its baked facade or
    // per-vehicle mesh cache; releasing both lets metadata and unused streamed dependencies be GC'd.
    MeshCache.Empty();
    BakedAsset = nullptr;

    FinishSuccessfulModelLoad();
    return true;
}

float AVehiclePawn::GetConfiguredWheelHeightOffset(int32 WheelIndex, float FrontRearSplitX) const
{
    const float AxleOffset = WheelOffsets.IsValidIndex(WheelIndex) && WheelOffsets[WheelIndex].X >= FrontRearSplitX
        ? FrontWheelHeightOffset
        : RearWheelHeightOffset;
    const float PerWheelOffset = WheelHeightOffsets.IsValidIndex(WheelIndex)
        ? WheelHeightOffsets[WheelIndex]
        : 0.0f;
    return WheelHeightOffset + AxleOffset + PerWheelOffset;
}

void AVehiclePawn::ApplyConfiguredWheelHeightOffsets()
{
    if (WheelOffsets.Num() == 0)
    {
        return;
    }

    float MinX = WheelOffsets[0].X;
    float MaxX = WheelOffsets[0].X;
    for (const FVector& Offset : WheelOffsets)
    {
        MinX = FMath::Min(MinX, Offset.X);
        MaxX = FMath::Max(MaxX, Offset.X);
    }
    const float FrontRearSplitX = (MinX + MaxX) * 0.5f;

    for (int32 WheelIndex = 0; WheelIndex < WheelOffsets.Num(); ++WheelIndex)
    {
        WheelOffsets[WheelIndex].Z += GetConfiguredWheelHeightOffset(WheelIndex, FrontRearSplitX);
    }
}

void AVehiclePawn::DeactivateVehicleUntilModelLoaded()
{
    if (UVehicleSubSystem* VehicleSubSystem = UVehicleSubSystem::Get(this))
    {
        VehicleSubSystem->UnregisterVehicle(this);
    }

    if (IsValid(Body))
    {
        Body->SetSimulatePhysics(false);
        Body->SetEnableGravity(false);
        Body->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Body->SetGenerateOverlapEvents(false);
        Body->SetPhysicsLinearVelocity(FVector::ZeroVector);
        Body->SetPhysicsAngularVelocityInRadians(FVector::ZeroVector);
    }
}

void AVehiclePawn::ActivateVehicleAfterModelLoad()
{
    if (!bVehicleModelLoaded || !IsValid(Body))
    {
        DeactivateVehicleUntilModelLoaded();
        return;
    }

    const bool bClientRenderOnlyVehicle =
        UMultiplayerWorldSubSystem::ShouldUseClientRenderOnlyStreaming(this) && !HasAuthority();
    if (bClientRenderOnlyVehicle)
    {
        Body->SetSimulatePhysics(false);
        Body->SetEnableGravity(false);
        Body->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Body->SetGenerateOverlapEvents(false);
        if (UVehicleSubSystem* VehicleSubSystem = UVehicleSubSystem::Get(this))
        {
            VehicleSubSystem->UnregisterVehicle(this);
        }
        return;
    }

    Body->SetCollisionProfileName(TEXT("Vehicle"));
    Body->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
    Body->SetCollisionResponseToChannel(ECC_WorldStatic, ECR_Block);
    Body->SetCollisionResponseToChannel(ECC_WorldDynamic, ECR_Block);
    Body->SetCollisionResponseToChannel(ECC_Visibility, ECR_Block);
    Body->SetCollisionResponseToChannel(ECC_Camera, IsOccupied() ? ECR_Ignore : ECR_Block);
    Body->SetGenerateOverlapEvents(true);
    ApplyVehicleBodyPhysicsSettings();
    Body->SetUseCCD(true);
    if (LowFrictionPhysicalMaterial)
    {
        Body->SetPhysMaterialOverride(LowFrictionPhysicalMaterial);
    }

    if (HasActorBegunPlay())
    {
        if (UVehicleSubSystem* VehicleSubSystem = UVehicleSubSystem::Get(this))
        {
            VehicleSubSystem->RegisterVehicle(this);
        }
    }
}

bool AVehiclePawn::ShouldUpdateVehicleSimulation() const
{
    if (!bVehicleModelLoaded || !IsValid(Body) || IsAutonomousDriving())
    {
        return false;
    }

    if (InstancedRenderRegistrationId != INDEX_NONE)
    {
        if (const UInstancedEntitySubsystem* InstancedEntities = UInstancedEntitySubsystem::Get(this))
        {
            if (!InstancedEntities->IsEntityPhysicsActive(InstancedRenderRegistrationId))
            {
                return false;
            }
        }
    }

    if (VehicleType == EModelVehicleType::Train)
    {
        return true;
    }
    return Body->IsSimulatingPhysics();
}

void AVehiclePawn::ResetVehiclePoseAboveGround()
{
    if (!IsValid(Body))
    {
        return;
    }

    UWorld* World = GetWorld();
    if (!World)
    {
        return;
    }

    // Freeze Chaos before teleporting the chassis. A small authored/spawned pitch or roll can put
    // one suspension side under load before the opposite wheels have even completed their first
    // ground query, which makes a freshly spawned vehicle visibly lean to one side.
    Body->SetSimulatePhysics(false);
    Body->SetEnableGravity(false);
    Body->SetPhysicsLinearVelocity(FVector::ZeroVector);
    Body->SetPhysicsAngularVelocityInRadians(FVector::ZeroVector);

    const FVector GravityUp = GetGravityUp();
    const FVector CurrentLocation = GetActorLocation();
    const FRotator CurrentRotation = GetActorRotation();
    const FRotator UprightRotation = V3DGravityMath::UprightRotation(CurrentRotation.Quaternion(), GravityUp).Rotator();
    SetActorRotation(UprightRotation, ETeleportType::TeleportPhysics);

    const FVector TraceStart = CurrentLocation + GravityUp * 400.0f;
    const FVector TraceEnd = CurrentLocation - GravityUp * 1400.0f;
    FHitResult Hit;
    FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(VehicleGroundClearanceTrace), false, this);
    QueryParams.AddIgnoredActor(this);

    const float DesiredCenterHeight = GetDesiredCenterHeightAboveGround();
    const float ProvisionalTargetZ = FPhysicsHelper::Raycast(this, TraceStart, TraceEnd, QueryParams, Hit)
        ? FVector::DotProduct(Hit.ImpactPoint, GravityUp) + DesiredCenterHeight
        : FVector::DotProduct(CurrentLocation, GravityUp) + DesiredCenterHeight;

    SetActorLocation(
        CurrentLocation + GravityUp * (ProvisionalTargetZ - FVector::DotProduct(CurrentLocation, GravityUp)),
        false,
        nullptr,
        ETeleportType::TeleportPhysics);

    // A center trace alone is not enough on sloped/uneven ground: one wheel can start deeply
    // compressed while its opposite side is near rest length.  Use every wheel's ground sample to
    // lift the upright chassis to the minimum Z where no valid wheel starts more compressed than its
    // target spring length.  This prevents the first Chaos solve from creating a one-sided impulse.
    if (!WheelOffsets.IsEmpty())
    {
        const FTransform ProvisionalBodyTransform = Body->GetComponentTransform();
        const float RequiredInitialNormalZ = FMath::Clamp(MinSuspensionHitNormalDot, 0.0f, 1.0f);
        FCollisionQueryParams WheelHeightQueryParams(SCENE_QUERY_STAT(VehicleInitialWheelHeightTrace), false, this);
        WheelHeightQueryParams.AddIgnoredActor(this);

        float RequiredActorZ = ProvisionalTargetZ;
        bool bFoundWheelGround = false;
        for (int32 WheelIndex = 0; WheelIndex < WheelOffsets.Num(); ++WheelIndex)
        {
            const float TargetSpringLength = GetTargetWheelSpringLength(WheelIndex);
            const float MaxSpringLength = GetEffectiveSuspensionRestLength(WheelIndex);
            const float EffectiveWheelRadius = GetEffectiveWheelRadius(WheelIndex);
            const FVector MountWorld = ProvisionalBodyTransform.TransformPosition(WheelOffsets[WheelIndex]);
            const FVector WheelTraceStart = MountWorld + GravityUp * FMath::Max(50.0f, EffectiveWheelRadius + 20.0f);
            const FVector WheelTraceEnd = MountWorld - GravityUp *
                (MaxSpringLength + SuspensionTraceExtra + EffectiveWheelRadius + 120.0f);

            FHitResult WheelHit;
            if (!FPhysicsHelper::Raycast(this, WheelTraceStart, WheelTraceEnd, WheelHeightQueryParams, WheelHit)
                || !WheelHit.bBlockingHit
                || FVector::DotProduct(WheelHit.ImpactNormal.GetSafeNormal(), GravityUp) < RequiredInitialNormalZ)
            {
                continue;
            }

            const float MountOffsetFromActorZ = FVector::DotProduct(MountWorld, GravityUp) - ProvisionalTargetZ;
            const float WheelRequiredActorZ = FVector::DotProduct(WheelHit.ImpactPoint, GravityUp)
                + EffectiveWheelRadius
                + TargetSpringLength
                - MountOffsetFromActorZ;
            RequiredActorZ = FMath::Max(RequiredActorZ, WheelRequiredActorZ);
            bFoundWheelGround = true;
        }

        if (bFoundWheelGround && RequiredActorZ > ProvisionalTargetZ + KINDA_SMALL_NUMBER)
        {
            // Only lift here; never force the vehicle downward based on one noisy wheel trace.
            // The suspension/gravity pass will settle any deliberately retained clearance.
            const float MaxSpawnLift = FMath::Max(100.0f, DesiredCenterHeight * 1.5f);
            RequiredActorZ = FMath::Min(RequiredActorZ, ProvisionalTargetZ + MaxSpawnLift);
            SetActorLocation(
                CurrentLocation + GravityUp * (RequiredActorZ - FVector::DotProduct(CurrentLocation, GravityUp)),
                false,
                nullptr,
                ETeleportType::TeleportPhysics);
        }
    }


    WheelSpringLengths.SetNum(WheelOffsets.Num());
    WheelVisualSpringLengths.SetNum(WheelOffsets.Num());
    WheelSuspensionForces.SetNum(WheelOffsets.Num());
    WheelLateralForces.SetNum(WheelOffsets.Num());
    WheelGrounded.SetNum(WheelOffsets.Num());

    // Seed suspension from the final upright pose before Chaos wakes up. Starting all wheels at an
    // arbitrary target length makes the first solver frame depend on trace/update order; one side can
    // receive a large compression impulse before the opposite side has a valid history.
    const FTransform InitialBodyTransform = Body->GetComponentTransform();
    const float RequiredInitialNormalZ = FMath::Clamp(MinSuspensionHitNormalDot, 0.0f, 1.0f);
    FCollisionQueryParams WheelInitQueryParams(SCENE_QUERY_STAT(VehicleInitialWheelGroundTrace), false, this);
    WheelInitQueryParams.AddIgnoredActor(this);

    int32 GroundedWheelCount = 0;
    for (int32 WheelIndex = 0; WheelIndex < WheelOffsets.Num(); ++WheelIndex)
    {
        const float TargetSpringLength = GetTargetWheelSpringLength(WheelIndex);
        const float MinSpringLength = GetMinimumWheelSpringLength(WheelIndex);
        const float MaxSpringLength = GetEffectiveSuspensionRestLength(WheelIndex);
        const float EffectiveWheelRadius = GetEffectiveWheelRadius(WheelIndex);
        const FVector MountWorld = InitialBodyTransform.TransformPosition(WheelOffsets[WheelIndex]);
        const FVector WheelTraceStart = MountWorld + GravityUp * FMath::Max(8.0f, EffectiveWheelRadius * 0.25f);
        const FVector WheelTraceEnd = MountWorld - GravityUp *
            (MaxSpringLength + SuspensionTraceExtra + EffectiveWheelRadius + 20.0f);

        FHitResult WheelHit;
        const bool bHitGround = FPhysicsHelper::Raycast(
            this, WheelTraceStart, WheelTraceEnd, WheelInitQueryParams, WheelHit)
            && WheelHit.bBlockingHit
            && FVector::DotProduct(WheelHit.ImpactNormal.GetSafeNormal(), GravityUp) >= RequiredInitialNormalZ;

        float InitialSpringLength = TargetSpringLength;
        bool bInitiallyGrounded = false;
        if (bHitGround)
        {
            const float RawSpringLength = FMath::Abs(FVector::DotProduct(MountWorld, GravityUp) - FVector::DotProduct(WheelHit.ImpactPoint, GravityUp)) - EffectiveWheelRadius;
            if (RawSpringLength <= MaxSpringLength + 3.5f)
            {
                InitialSpringLength = FMath::Clamp(RawSpringLength, MinSpringLength, MaxSpringLength);
                bInitiallyGrounded = true;
                ++GroundedWheelCount;
            }
        }

        WheelSpringLengths[WheelIndex] = InitialSpringLength;
        WheelVisualSpringLengths[WheelIndex] = InitialSpringLength;
        WheelSuspensionForces[WheelIndex] = 0.0f;
        WheelLateralForces[WheelIndex] = 0.0f;
        WheelGrounded[WheelIndex] = bInitiallyGrounded;
    }

    const float ResetSupportForce = GroundedWheelCount > 0
        ? FMath::Max(1.0f, VehicleMassKg) * FMath::Max(1.0f, GetGravityMagnitude())
            / static_cast<float>(GroundedWheelCount)
        : 0.0f;
    for (int32 WheelIndex = 0; WheelIndex < WheelGrounded.Num(); ++WheelIndex)
    {
        WheelSuspensionForces[WheelIndex] = WheelGrounded[WheelIndex] ? ResetSupportForce : 0.0f;
    }

    // Reapply mass/COM/damping only after the upright transform and symmetric suspension state are
    // established. This is the point at which Chaos is allowed to simulate again.
    ApplyVehicleBodyPhysicsSettings();
    if (Body->IsSimulatingPhysics())
    {
        Body->SetPhysicsLinearVelocity(FVector::ZeroVector);
        Body->SetPhysicsAngularVelocityInRadians(FVector::ZeroVector);
    }

    UpdateWheelVisuals(0.0f);
    if (Body->IsSimulatingPhysics())
    {
        Body->WakeRigidBody();
    }
}

bool AVehiclePawn::EnterVehicle(APlayerController* PlayerController, APawn* PreviousPawn)
{
    if (!bVehicleModelLoaded || !IsValid(PlayerController) || IsOccupied() || IsAutonomousDriving())
    {
        return false;
    }

    if (ACharacterController* CharacterPawn = Cast<ACharacterController>(PreviousPawn))
    {
        if (UCharacterComponent* CharacterState = CharacterPawn->GetCharacterComponent())
        {
            if (CharacterState->IsRagdollActive() || CharacterState->IsGettingUp())
            {
                return false;
            }
        }

        CharacterPawn->ClearTransientInputState();
    }

    if (APlayerCharacterController* PlayerCharacterController = Cast<APlayerCharacterController>(PlayerController))
    {
        PlayerCharacterController->ClearLatchedMovementInput();
    }

    OccupyingController = PlayerController;
    StoredPawn = PreviousPawn;
    StoredControlRotation = PlayerController->GetControlRotation();
    bHasStoredControlRotation = true;
    bHasStoredPawnTransform = IsValid(StoredPawn);
    if (IsValid(StoredPawn))
    {
        StoredPawnTransformBeforeEnter = StoredPawn->GetActorTransform();
        StoredPawn->SetActorHiddenInGame(true);
        StoredPawn->SetActorEnableCollision(false);
        StoredPawn->AttachToActor(this, FAttachmentTransformRules::KeepWorldTransform);
    }

    ClearDriveInput();
    PlayerController->Possess(this);
    PlayerController->SetViewTarget(this);
    if (APlayerCharacterController* PlayerCharacterController = Cast<APlayerCharacterController>(PlayerController))
    {
        PlayerCharacterController->ReapplyHeldGameplayInput();
    }
    if (bHasStoredControlRotation)
    {
        PlayerController->SetControlRotation(StoredControlRotation);
    }
    if (UInstancedEntitySubsystem* InstancedEntities = UInstancedEntitySubsystem::Get(this))
    {
        InstancedEntities->SetEntityAlwaysRelevant(InstancedRenderRegistrationId, true);
    }
    UpdatePlayerControlCameraAndFadeState(true);
    if (UGameManagerSubSystem* Manager = UGameManagerSubSystem::FindGameManager(this))
    {
        Manager->NotifyPlayerVehicleStateChanged(this, true);
    }
    return true;
}

void AVehiclePawn::ExitVehicle()
{
    ExitVehicleInternal(false);
}

void AVehiclePawn::ForceExitVehicle()
{
    ExitVehicleInternal(true);
}

void AVehiclePawn::ExitVehicleInternal(const bool bForceExit)
{
    if (!IsValid(OccupyingController))
    {
        return;
    }

    ClearDriveInput();

    if (ACharacterController* CharacterPawn = Cast<ACharacterController>(StoredPawn))
    {
        CharacterPawn->ClearTransientInputState();
    }

    if (IsValid(StoredPawn))
    {
        const FRotator RestoreRotation = bHasStoredControlRotation
            ? FRotator(0.0f, StoredControlRotation.Yaw, 0.0f)
            : (bHasStoredPawnTransform ? StoredPawnTransformBeforeEnter.GetRotation().Rotator() : StoredPawn->GetActorRotation());

        FVector SafeExitLocation = GetExitLocation();
        FRotator SafeExitRotation = RestoreRotation;
        if (!FindSafeExitTransform(StoredPawn, SafeExitLocation, SafeExitRotation))
        {
            if (!bForceExit)
            {
                UE_LOG(LogTemp, Warning, TEXT("VehiclePawn: no ground or water exit location found within one vehicle length. Staying in vehicle."));
                return;
            }
            // During forced destruction (e.g. /kill @all), never strand the controller inside a destroyed pawn.
            SafeExitLocation = GetActorLocation() + GetGravityUp() * 120.0;
            SafeExitRotation = RestoreRotation;
        }

        float ExitCapsuleRadius = 34.0f;
        float ExitCapsuleHalfHeight = 88.0f;
        GetVehicleExitPawnCapsuleSize(StoredPawn.Get(), ExitCapsuleRadius, ExitCapsuleHalfHeight);

        float ExitWaterLevel = 0.0f;
        const bool bExitIntoWater = IsVehicleExitLocationInWater(this, SafeExitLocation, ExitCapsuleHalfHeight, ExitWaterLevel);

        // Capture the vehicle's true linear velocity before detaching so exiting a moving vehicle
        // conserves real-world momentum at the exact instant of exit (capped to character anti-tunnel speed).
        const FVector RawVehicleExitVelocity = (IsValid(Body) && Body->IsSimulatingPhysics())
            ? Body->GetPhysicsLinearVelocity()
            : GetVelocity();
        const FVector SafeExitVelocity = RawVehicleExitVelocity.ContainsNaN()
            ? FVector::ZeroVector
            : RawVehicleExitVelocity.GetClampedToMaxSize(12000.0);

        StoredPawn->DetachFromActor(FDetachmentTransformRules::KeepWorldTransform);
        StoredPawn->SetActorLocationAndRotation(SafeExitLocation, SafeExitRotation, false, nullptr, ETeleportType::TeleportPhysics);
        StoredPawn->SetActorHiddenInGame(false);
        StoredPawn->SetActorEnableCollision(true);
        OccupyingController->Possess(StoredPawn);
        RestoreStoredPawnCamera(OccupyingController, StoredPawn);
        if (UGameManagerSubSystem* Manager = UGameManagerSubSystem::FindGameManager(this))
        {
            Manager->NotifyPlayerVehicleStateChanged(this, false);
        }

        if (bExitIntoWater)
        {
            ApplyVehicleWaterExitState(StoredPawn.Get(), ExitWaterLevel);
        }

        if (SafeExitVelocity.SizeSquared() > 25.0)
        {
            if (ACharacter* ExitingCharacter = Cast<ACharacter>(StoredPawn))
            {
                if (UCharacterMovementComponent* Movement = ExitingCharacter->GetCharacterMovement())
                {
                    FVector LaunchVelocity = SafeExitVelocity;
                    const float ExitSpeed2D = static_cast<float>(SafeExitVelocity.Size2D());
                    if (!bExitIntoWater)
                    {
                        // Give a subtle ground-clearance lift when exiting a moving vehicle so
                        // CharacterMovement does not immediately brake momentum via ground friction on tick 0.
                        if (ExitSpeed2D > 120.0f)
                        {
                            const FVector GravityUp = GetGravityUp();
                            const float UpComp = static_cast<float>(FVector::DotProduct(LaunchVelocity, GravityUp));
                            const float MinClearanceLift = FMath::Clamp(ExitSpeed2D * 0.14f, 65.0f, 180.0f);
                            if (UpComp < MinClearanceLift)
                            {
                                LaunchVelocity += GravityUp * (MinClearanceLift - UpComp);
                            }
                            Movement->SetMovementMode(MOVE_Falling);
                        }
                        else if (Movement->MovementMode == MOVE_None)
                        {
                            Movement->SetMovementMode(MOVE_Walking);
                        }
                        ExitingCharacter->LaunchCharacter(LaunchVelocity, true, true);
                    }
                    Movement->Velocity = LaunchVelocity;
                    Movement->UpdateComponentVelocity();
                }
            }
            else if (UPrimitiveComponent* RootPrim = Cast<UPrimitiveComponent>(StoredPawn->GetRootComponent());
                IsValid(RootPrim) && RootPrim->IsSimulatingPhysics())
            {
                RootPrim->SetPhysicsLinearVelocity(SafeExitVelocity);
            }
        }

        // After collision is re-enabled, resync overlaps so water volumes can notify any
        // water-aware components that were hidden while the pawn was seated in the vehicle.
        AWaterActor::CheckOverlappingWater(StoredPawn.Get());

        if (APlayerCharacterController* PlayerController = Cast<APlayerCharacterController>(OccupyingController))
        {
            PlayerController->ApplyGameInputMode();
            PlayerController->ClearLatchedMovementInput();
        }
    }

    OccupyingController = nullptr;
    StoredPawn = nullptr;
    ClearDriveInput();
    StoredControlRotation = FRotator::ZeroRotator;
    StoredPawnTransformBeforeEnter = FTransform::Identity;
    bHasStoredControlRotation = false;
    bHasStoredPawnTransform = false;
    if (UInstancedEntitySubsystem* InstancedEntities = UInstancedEntitySubsystem::Get(this))
    {
        InstancedEntities->SetEntityAlwaysRelevant(InstancedRenderRegistrationId, false);
    }
    UpdatePlayerControlCameraAndFadeState(false);
}

FVector AVehiclePawn::GetExitLocation() const
{
    return GetActorLocation() + GetActorRightVector() * 220.0f + GetGravityUp() * 80.0f;
}

bool AVehiclePawn::FindSafeExitTransform(APawn* PawnToExit, FVector& OutLocation, FRotator& OutRotation) const
{
    if (!IsValid(PawnToExit))
    {
        return false;
    }

    UWorld* World = GetWorld();
    if (!World)
    {
        return false;
    }

    float CapsuleRadius = 34.0f;
    float CapsuleHalfHeight = 88.0f;
    GetVehicleExitPawnCapsuleSize(PawnToExit, CapsuleRadius, CapsuleHalfHeight);

    FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(VehicleExitTrace), false, this);
    QueryParams.AddIgnoredActor(this);
    QueryParams.AddIgnoredActor(PawnToExit);

    const FCollisionShape CapsuleShape = FCollisionShape::MakeCapsule(CapsuleRadius, CapsuleHalfHeight);
    const FVector GravityUp = GetGravityUp();
    OutRotation = V3DGravityMath::UprightRotation(PawnToExit->GetActorQuat(), GravityUp).Rotator();
    const FVector VehicleLocation = GetActorLocation();
    const FVector Forward = V3DGravityMath::PlanarForward(GetActorQuat(), GravityUp);
    const FVector Right = FVector::CrossProduct(GravityUp, Forward);
    const float OneVehicleLength = FMath::Max(BodyExtent.X * 2.0f, BodyExtent.Y * 2.0f) + CapsuleRadius + 80.0f;
    const float MinSideDistance = FMath::Clamp(BodyExtent.Y + CapsuleRadius + 65.0f, CapsuleRadius + 60.0f, OneVehicleLength);
    const float MinFrontBackDistance = FMath::Clamp(BodyExtent.X + CapsuleRadius + 55.0f, CapsuleRadius + 70.0f, OneVehicleLength);

    struct FExitCandidate
    {
        FVector Location = FVector::ZeroVector;
        float DistanceSquared = 0.0f;
    };

    auto AddCandidate = [&](TArray<FExitCandidate>& OutCandidates, const FVector& Direction, float Distance)
    {
        const FVector FlatDirection = FVector::VectorPlaneProject(Direction, GravityUp).GetSafeNormal();
        if (FlatDirection.IsNearlyZero() || Distance > OneVehicleLength + KINDA_SMALL_NUMBER)
        {
            return;
        }

        FExitCandidate Candidate;
        Candidate.Location = VehicleLocation + FlatDirection * Distance;
        Candidate.DistanceSquared = FVector::DistSquared(Candidate.Location, VehicleLocation);

        for (const FExitCandidate& Existing : OutCandidates)
        {
            if (FVector::DistSquared(Existing.Location, Candidate.Location) <= FMath::Square(8.0f))
            {
                return;
            }
        }

        OutCandidates.Add(Candidate);
    };

    auto SortCandidatesByDistance = [](TArray<FExitCandidate>& InOutCandidates)
    {
        InOutCandidates.Sort([](const FExitCandidate& A, const FExitCandidate& B)
        {
            return A.DistanceSquared < B.DistanceSquared;
        });
    };

    const FVector Directions[] = {
        Right,
        -Right,
        Forward,
        -Forward,
        (Right + Forward).GetSafeNormal(),
        (-Right + Forward).GetSafeNormal(),
        (Right - Forward).GetSafeNormal(),
        (-Right - Forward).GetSafeNormal()
    };

    TArray<FExitCandidate> LocalCandidates;
    AddCandidate(LocalCandidates, Right, MinSideDistance);
    AddCandidate(LocalCandidates, -Right, MinSideDistance);
    AddCandidate(LocalCandidates, -Forward, MinFrontBackDistance);
    AddCandidate(LocalCandidates, Forward, MinFrontBackDistance);

    const float LocalDiagonalDistance = FMath::Min(OneVehicleLength, FMath::Max(MinSideDistance, MinFrontBackDistance) * 0.90f);
    AddCandidate(LocalCandidates, (Right + Forward).GetSafeNormal(), LocalDiagonalDistance);
    AddCandidate(LocalCandidates, (-Right + Forward).GetSafeNormal(), LocalDiagonalDistance);
    AddCandidate(LocalCandidates, (Right - Forward).GetSafeNormal(), LocalDiagonalDistance);
    AddCandidate(LocalCandidates, (-Right - Forward).GetSafeNormal(), LocalDiagonalDistance);
    SortCandidatesByDistance(LocalCandidates);

    TArray<FExitCandidate> BroadCandidates = LocalCandidates;
    const float Step = FMath::Max(45.0f, CapsuleRadius + 22.0f);
    for (float Distance = FMath::Min(MinSideDistance, MinFrontBackDistance) + Step; Distance <= OneVehicleLength + KINDA_SMALL_NUMBER; Distance += Step)
    {
        for (const FVector& Direction : Directions)
        {
            AddCandidate(BroadCandidates, Direction, Distance);
        }
    }
    SortCandidatesByDistance(BroadCandidates);

    const float RequiredWalkableZ = 0.55f;
    const FQuat CandidateRotation = OutRotation.Quaternion();

    // Keep scene queries on the game thread. UWorld trace calls are not safe to fan out through
    // arbitrary worker threads during possession changes, so the search is batched, sorted, and bounded.
    auto TryCandidateSet = [&](const TArray<FExitCandidate>& Candidates, float TraceUp, float TraceDown, float MaxGroundHeightAboveVehicle) -> bool
    {
        for (const FExitCandidate& Candidate : Candidates)
        {
            const FVector TraceStart = Candidate.Location + GravityUp * TraceUp;
            const FVector TraceEnd = Candidate.Location - GravityUp * TraceDown;

            FHitResult GroundHit;
            if (!FPhysicsHelper::Raycast(this, TraceStart, TraceEnd, QueryParams, GroundHit))
            {
                continue;
            }

            if (!GroundHit.bBlockingHit || GroundHit.bStartPenetrating || FVector::DotProduct(GroundHit.ImpactNormal, GravityUp) < RequiredWalkableZ)
            {
                continue;
            }

            // A high hit is usually the top of a roof/ceiling above the car. Reject it so exiting in a garage
            // searches near the vehicle floor first instead of teleporting the pawn onto the ceiling.
            if (FVector::DotProduct(GroundHit.ImpactPoint - VehicleLocation, GravityUp) > MaxGroundHeightAboveVehicle)
            {
                continue;
            }

            const FVector CandidateActorLocation = GroundHit.ImpactPoint + GravityUp * (CapsuleHalfHeight + 2.0f);
            if (World->OverlapBlockingTestByChannel(CandidateActorLocation, CandidateRotation, ECC_Pawn, CapsuleShape, QueryParams))
            {
                continue;
            }

            // A small downward sweep verifies that the capsule can stand on the traced surface and is not being
            // placed on the far side of a thin one-sided polygon.
            FHitResult FloorSweep;
            const FVector SweepStart = CandidateActorLocation + GravityUp * 5.0f;
            const FVector SweepEnd = CandidateActorLocation - GravityUp * 12.0f;
            if (World->SweepSingleByChannel(FloorSweep, SweepStart, SweepEnd, CandidateRotation, ECC_Pawn, CapsuleShape, QueryParams)
                && FloorSweep.bBlockingHit
                && FVector::DotProduct(FloorSweep.ImpactNormal, GravityUp) < RequiredWalkableZ)
            {
                continue;
            }

            OutLocation = CandidateActorLocation;
            return true;
        }

        return false;
    };

    // First pass: short vertical traces around the vehicle. This avoids selecting roof/ceiling hits in tight spaces.
    const float LocalTraceUp = FMath::Clamp(BodyExtent.Z + 48.0f, 72.0f, 132.0f);
    const float LocalTraceDown = FMath::Max(280.0f, BodyExtent.Z + CapsuleHalfHeight + 180.0f);
    const float LocalMaxGroundUp = FMath::Max(BodyExtent.Z + 45.0f, CapsuleHalfHeight * 0.65f);
    if (TryCandidateSet(LocalCandidates, LocalTraceUp, LocalTraceDown, LocalMaxGroundUp))
    {
        return true;
    }

    // Second pass: wider search, still rejecting very high hits so ceiling tops are not considered exits.
    const float BroadTraceUp = BodyExtent.Z + CapsuleHalfHeight + 420.0f;
    const float BroadTraceDown = BodyExtent.Z + CapsuleHalfHeight + 740.0f;
    const float BroadMaxGroundUp = FMath::Max(150.0f, BodyExtent.Z + CapsuleHalfHeight * 0.75f);
    if (TryCandidateSet(BroadCandidates, BroadTraceUp, BroadTraceDown, BroadMaxGroundUp))
    {
        return true;
    }

    float VehicleWaterLevel = 0.0f;
    bool bVehicleInWater = false;
    if (IsValid(BuoyancyComponent) && BuoyancyComponent->IsInWater())
    {
        VehicleWaterLevel = BuoyancyComponent->GetWaterLevel();
        bVehicleInWater = true;
    }

    const FVector VehicleBottomLocation = VehicleLocation - GravityUp * FMath::Max(BodyExtent.Z, CapsuleHalfHeight * 0.5f);
    bVehicleInWater = AWaterActor::FindWaterLevelAtLocation(this, VehicleLocation, VehicleWaterLevel)
        || AWaterActor::FindWaterLevelAtLocation(this, VehicleBottomLocation, VehicleWaterLevel)
        || bVehicleInWater;

    if (!bVehicleInWater)
    {
        return false;
    }

    // No walkable floor was found. If the vehicle is submerged, falling back to a water
    // exit lets the player leave the car and swim instead of being trapped by the ground-only search.
    const float ExitSubmergeDepth = FMath::Clamp(CapsuleHalfHeight * 0.30f, 24.0f, 64.0f);
    for (const FExitCandidate& Candidate : BroadCandidates)
    {
        float CandidateWaterLevel = VehicleWaterLevel;
        FVector CandidateActorLocation(Candidate.Location.X, Candidate.Location.Y, CandidateWaterLevel - ExitSubmergeDepth);
        if (!IsVehicleExitLocationInWater(this, CandidateActorLocation, CapsuleHalfHeight, CandidateWaterLevel))
        {
            continue;
        }

        CandidateActorLocation.Z = CandidateWaterLevel - ExitSubmergeDepth;
        if (World->OverlapBlockingTestByChannel(CandidateActorLocation, CandidateRotation, ECC_Pawn, CapsuleShape, QueryParams))
        {
            continue;
        }

        OutLocation = CandidateActorLocation;
        return true;
    }

    return false;
}

void AVehiclePawn::AddVehicleForce(const FVector& Force)
{
    if (!IsValid(Body) || !Body->IsSimulatingPhysics() || Force.ContainsNaN() || Force.IsNearlyZero(1.0f))
    {
        return;
    }
    const FVector ClampedForce = Force.GetClampedToMaxSize(1.0e9);
    if (bCaptureAsyncSnapshotForCurrentRun)
    {
        PendingAsyncSnapshot.ExtraWorldForce += ClampedForce;
        return;
    }
    Body->AddForce(ClampedForce, NAME_None, false);
}

void AVehiclePawn::AddVehicleForceAtLocation(const FVector& Force, const FVector& Location)
{
    if (!IsValid(Body) || !Body->IsSimulatingPhysics() || Force.ContainsNaN() || Location.ContainsNaN()
        || Force.IsNearlyZero(1.0f) || Location.SizeSquared() > 1.0e18)
    {
        return;
    }
    const FVector ClampedForce = Force.GetClampedToMaxSize(1.0e9);
    if (bCaptureAsyncSnapshotForCurrentRun)
    {
        PendingAsyncSnapshot.ExtraWorldForce += ClampedForce;
        const FVector CoM = Body->GetCenterOfMass();
        if (!CoM.ContainsNaN())
        {
            PendingAsyncSnapshot.ExtraWorldTorque += FVector::CrossProduct(Location - CoM, ClampedForce);
        }
        return;
    }
    Body->AddForceAtLocation(ClampedForce, Location, NAME_None);
}

void AVehiclePawn::AddVehicleTorqueInRadians(const FVector& Torque)
{
    if (!IsValid(Body) || !Body->IsSimulatingPhysics() || Torque.ContainsNaN() || Torque.IsNearlyZero(1.0f))
    {
        return;
    }
    const FVector ClampedTorque = Torque.GetClampedToMaxSize(1.0e10);
    if (bCaptureAsyncSnapshotForCurrentRun)
    {
        PendingAsyncSnapshot.ExtraWorldTorque += ClampedTorque;
        return;
    }
    Body->AddTorqueInRadians(ClampedTorque, NAME_None, false);
}

void AVehiclePawn::ApplyChassisClearanceProtection(UWorld* World, const FTransform& BodyTransform, const FCollisionQueryParams& QueryParams)
{
    const FVector GravityUp = GetGravityUp();
    if (!World || !IsValid(Body) || MaxChassisAntiGroundStickForce <= 0.0f || ChassisAntiGroundStickStrength <= 0.0f)
    {
        return;
    }

    const float MassScale = GetVehicleMassScale();
    // Bottom-out guard only. Use a small real clearance here instead of the full spawn ride-height
    // so this does not turn back into the old ground-snap / hover behavior.
    const float DesiredClearance = FMath::Clamp(GetPhysicsBodyGroundClearance(), 1.0f, 8.0f);
    const float Strength = FMath::Max(0.0f, ChassisAntiGroundStickStrength) * MassScale;
    const float Damping = FMath::Max(0.0f, ChassisAntiGroundStickDamping) * MassScale;
    const float MaxForcePerPoint = FMath::Max(1.0f, MaxChassisAntiGroundStickForce * MassScale / 5.0f);

    const FVector LocalBottomPoints[] = {
        FVector(BodyExtent.X * 0.82f, BodyExtent.Y * 0.82f, -BodyExtent.Z),
        FVector(BodyExtent.X * 0.82f, -BodyExtent.Y * 0.82f, -BodyExtent.Z),
        FVector(-BodyExtent.X * 0.82f, BodyExtent.Y * 0.82f, -BodyExtent.Z),
        FVector(-BodyExtent.X * 0.82f, -BodyExtent.Y * 0.82f, -BodyExtent.Z),
        FVector(0.0f, 0.0f, -BodyExtent.Z)
    };

    for (const FVector& LocalPoint : LocalBottomPoints)
    {
        const FVector BottomWorld = BodyTransform.TransformPosition(LocalPoint);
        const FVector TraceStart = BottomWorld + GravityUp * 18.0f;
        const FVector TraceEnd = BottomWorld - GravityUp * (DesiredClearance + 100.0f);

        FHitResult Hit;
        if (!FPhysicsHelper::Raycast(this, TraceStart, TraceEnd, QueryParams, Hit))
        {
            continue;
        }

        const FVector HitNormal = Hit.ImpactNormal.GetSafeNormal();
        if (FVector::DotProduct(HitNormal, GravityUp) < FMath::Max(0.54f, FMath::Clamp(MinSuspensionHitNormalDot, 0.0f, 1.0f) - 0.08f))
        {
            continue;
        }

        // Measure clearance along the road normal, not just world-up. On an uphill face world-up can
        // say the floor is clear while the chassis is actually pressing into the ramp surface.
        const float CurrentClearance = FVector::DotProduct(BottomWorld - Hit.ImpactPoint, HitNormal);
        const float ClearanceError = DesiredClearance - CurrentClearance;
        if (ClearanceError <= 0.0f)
        {
            continue;
        }

        const FVector ClearanceAxis = FMath::Lerp(HitNormal, GravityUp, 0.26f).GetSafeNormal();
        const float LiftSpeedAtPoint = FVector::DotProduct(Body->GetPhysicsLinearVelocityAtPoint(BottomWorld), ClearanceAxis);
        const float LiftForce = FMath::Clamp(ClearanceError * Strength - LiftSpeedAtPoint * Damping, 0.0f, MaxForcePerPoint);
        if (LiftForce > KINDA_SMALL_NUMBER)
        {
            AddVehicleForceAtLocation(ClearanceAxis * LiftForce, BottomWorld);
        }
    }
}

float AVehiclePawn::UpdateAutomaticTransmission(
    const float DeltaSeconds,
    const float ForwardSpeed,
    const float RoadGradeSin,
    const float SignedThrottle)
{
    if (!bEnableAutomaticTransmission || GearRatios.IsEmpty())
    {
        return 1.0f;
    }

    const float SafeDelta = FMath::Clamp(FMath::IsFinite(DeltaSeconds) ? DeltaSeconds : 0.0f, 0.0f, 0.05f);
    if (GearShiftCooldownRemaining > 0.0f)
    {
        GearShiftCooldownRemaining = FMath::Max(0.0f, GearShiftCooldownRemaining - SafeDelta);
    }

    const float SafeIdleRPM = FMath::Max(400.0f, IdleRPM);
    const float SafeRedlineRPM = FMath::Max(SafeIdleRPM + 1500.0f, RedlineRPM);
    const float SafeFinalDrive = FMath::Max(0.5f, FinalDriveRatio);
    const float SafeWheelRadius = FMath::Max(10.0f, GetEffectiveWheelRadius(INDEX_NONE));
    const float AbsSpeed = FMath::Abs(FMath::IsFinite(ForwardSpeed) ? ForwardSpeed : 0.0f);
    const float ThrottleAbs = FMath::Clamp(FMath::Abs(SignedThrottle), 0.0f, 1.0f);
    const float UphillGrade = FMath::Clamp(RoadGradeSin, 0.0f, 0.5f);

    // Wheel RPM = (v / R) * (60 / 2pi)
    const float WheelRPM = (AbsSpeed / SafeWheelRadius) * (60.0f / (2.0f * PI));

    // Handle Reverse gear when actively reversing.
    if (SignedThrottle < -0.05f && ForwardSpeed <= 80.0f)
    {
        CurrentGear = -1;
        const float RevRatio = FMath::Max(0.5f, ReverseGearRatio);
        CurrentEngineRPM = FMath::Clamp(FMath::Max(SafeIdleRPM, WheelRPM * RevRatio * SafeFinalDrive), SafeIdleRPM, SafeRedlineRPM);
        return 1.0f;
    }

    const int32 NumForwardGears = GearRatios.Num();
    CurrentGear = FMath::Clamp(CurrentGear <= 0 ? 1 : CurrentGear, 1, NumForwardGears);

    auto ComputeGearRPM = [&](int32 GearOneBased) -> float
    {
        const int32 Index = FMath::Clamp(GearOneBased - 1, 0, NumForwardGears - 1);
        const float Ratio = FMath::Max(0.25f, GearRatios[Index]);
        return FMath::Clamp(FMath::Max(SafeIdleRPM, WheelRPM * Ratio * SafeFinalDrive), SafeIdleRPM, SafeRedlineRPM);
    };

    CurrentEngineRPM = ComputeGearRPM(CurrentGear);

    // Load- and slope-aware shift schedule:
    // On uphill grades (even mild 4-5 deg slopes, sin ~ 0.07-0.09) or heavy throttle, hold lower gears
    // longer and trigger kickdown downshifts so the engine stays in its peak power band.
    const float LoadFactor = FMath::Clamp(FMath::Max(ThrottleAbs * 0.75f, UphillGrade * 6.5f), 0.0f, 1.0f);
    const float EffectiveUpshiftRPM = FMath::Clamp(
        FMath::Lerp(UpshiftRPM, SafeRedlineRPM * 0.92f, LoadFactor),
        SafeIdleRPM + 800.0f,
        SafeRedlineRPM * 0.95f);
    const float EffectiveDownshiftRPM = FMath::Clamp(
        FMath::Lerp(DownshiftRPM, FMath::Min(SafeRedlineRPM * 0.68f, UpshiftRPM * 0.76f), LoadFactor),
        SafeIdleRPM + 200.0f,
        EffectiveUpshiftRPM - 700.0f);

    if (GearShiftCooldownRemaining <= 0.0f)
    {
        // Prioritize downshifting when bogging down or climbing an incline under throttle.
        if (CurrentGear > 1)
        {
            const float LowerGearRPM = ComputeGearRPM(CurrentGear - 1);
            const bool bNeedsTorqueForHill = UphillGrade > 0.035f && ThrottleAbs > 0.45f
                && CurrentEngineRPM < (EffectiveDownshiftRPM + 550.0f)
                && LowerGearRPM < SafeRedlineRPM * 0.88f;
            if ((CurrentEngineRPM < EffectiveDownshiftRPM && LowerGearRPM < SafeRedlineRPM * 0.90f) || bNeedsTorqueForHill)
            {
                --CurrentGear;
                GearShiftCooldownRemaining = FMath::Clamp(GearShiftCooldownSeconds, 0.05f, 1.5f);
                CurrentEngineRPM = ComputeGearRPM(CurrentGear);
            }
        }
        // Upshift when RPM exceeds threshold and the next gear will not immediately lug on a climb.
        if (GearShiftCooldownRemaining <= 0.0f && CurrentGear < NumForwardGears && CurrentEngineRPM >= EffectiveUpshiftRPM)
        {
            const float HigherGearRPM = ComputeGearRPM(CurrentGear + 1);
            if (HigherGearRPM >= EffectiveDownshiftRPM + 350.0f)
            {
                ++CurrentGear;
                GearShiftCooldownRemaining = FMath::Clamp(GearShiftCooldownSeconds, 0.05f, 1.5f);
                CurrentEngineRPM = ComputeGearRPM(CurrentGear);
            }
        }
    }

    // Realistic engine torque curve: strong mid-range peak, healthy low-end launch, smooth redline taper.
    const float NormalizedRPM = FMath::Clamp((CurrentEngineRPM - SafeIdleRPM) / FMath::Max(1.0f, SafeRedlineRPM - SafeIdleRPM), 0.0f, 1.0f);
    float TorqueCurveAlpha = 1.0f;
    if (NormalizedRPM < 0.25f)
    {
        TorqueCurveAlpha = FMath::Lerp(0.84f, 1.0f, NormalizedRPM / 0.25f);
    }
    else if (NormalizedRPM > 0.82f)
    {
        TorqueCurveAlpha = FMath::Lerp(1.0f, 0.86f, (NormalizedRPM - 0.82f) / 0.18f);
    }

    // Normalize gear ratio so flat-ground launches feel smooth and progressive (avoiding abrupt
    // wheelspin/surge), while uphill climbs still receive full low-gear torque multiplication.
    const int32 ActiveGearIndex = FMath::Clamp(CurrentGear - 1, 0, NumForwardGears - 1);
    const float ActiveRatio = FMath::Max(0.25f, GearRatios[ActiveGearIndex]);
    constexpr float ReferenceGearRatio = 2.15f;
    const float HillBoostAlpha = FMath::Clamp((UphillGrade - 0.03f) / 0.12f, 0.0f, 1.0f);
    const float MaxFlatOrHillRatio = FMath::Lerp(1.08f, 1.85f, HillBoostAlpha);
    const float RatioMultiplier = FMath::Clamp(ActiveRatio / ReferenceGearRatio, 0.55f, MaxFlatOrHillRatio);

    // Progressive launch ramp so standing starts accelerate smoothly without harsh surging,
    // while uphill climbs retain full low-gear pull.
    const float FlatLaunchRamp = FMath::Lerp(0.45f, 1.0f, FMath::Clamp(AbsSpeed / 550.0f, 0.0f, 1.0f));
    const float EffectiveLaunchRamp = FMath::Lerp(FlatLaunchRamp, 1.0f, HillBoostAlpha);
    return RatioMultiplier * TorqueCurveAlpha * EffectiveLaunchRamp;
}

void AVehiclePawn::ApplySuspensionAndDrive(float DeltaSeconds)
{
    const FVector GravityUp = GetGravityUp();
    if (!IsValid(Body) || !Body->IsSimulatingPhysics())
    {
        return;
    }

    UWorld* World = GetWorld();
    if (!World || DeltaSeconds <= 0.0f)
    {
        return;
    }

    const float ForceControlDeltaSeconds = FMath::Clamp(DeltaSeconds, 0.001f, FMath::Clamp(MaxWheelForceControlDeltaSeconds, 0.004f, 0.05f));

    const FTransform BodyTransform = Body->GetComponentTransform();
    if (BodyTransform.ContainsNaN())
    {
        return;
    }
    const FVector Up = Body->GetUpVector().GetSafeNormal();
    const FVector Forward = Body->GetForwardVector().GetSafeNormal();
    if (Up.ContainsNaN() || Forward.ContainsNaN() || Up.IsNearlyZero() || Forward.IsNearlyZero())
    {
        return;
    }
    // Reject invalid state and bound speed before computing wheel/tire forces. This is a
    // numerical guard, not a replacement for Chaos collision detection or an error-free guarantee.
    constexpr double UnifiedGlobalMaxSpeed = 12000.0;
    FVector BodyVelocity = Body->GetPhysicsLinearVelocity();
    bool bVehicleVelCorrected = false;
    if (BodyVelocity.ContainsNaN())
    {
        BodyVelocity = FVector::ZeroVector;
        bVehicleVelCorrected = true;
    }
    else if (BodyVelocity.SizeSquared() > (UnifiedGlobalMaxSpeed * UnifiedGlobalMaxSpeed))
    {
        BodyVelocity = BodyVelocity.GetClampedToMaxSize(UnifiedGlobalMaxSpeed);
        bVehicleVelCorrected = true;
    }


    if (bVehicleVelCorrected)
    {
        Body->SetPhysicsLinearVelocity(BodyVelocity);
    }
    FVector AngularVelocity = Body->GetPhysicsAngularVelocityInRadians();
    if (AngularVelocity.ContainsNaN() || AngularVelocity.SizeSquared() > 900.0) // > 30 rad/s
    {
        AngularVelocity = AngularVelocity.ContainsNaN() ? FVector::ZeroVector : AngularVelocity.GetClampedToMaxSize(30.0);
        Body->SetPhysicsAngularVelocityInRadians(AngularVelocity);
    }
    const float BodyForwardSpeed = FVector::DotProduct(BodyVelocity, Forward);
    const float AbsBodyForwardSpeed = FMath::Abs(BodyForwardSpeed);
    const float MassScale = GetVehicleMassScale();
    const float GravityAcceleration = FMath::Max(1.0f, GetGravityMagnitude());
    const float RequiredSupportForcePerWheel = (WheelOffsets.Num() > 0)
        ? (FMath::Max(1.0f, VehicleMassKg) * GravityAcceleration / static_cast<float>(WheelOffsets.Num()))
        : 0.0f;
    WheelGrounded.SetNum(WheelOffsets.Num());
    WheelSpringLengths.SetNum(WheelOffsets.Num());
    WheelSuspensionForces.SetNum(WheelOffsets.Num());
    WheelLateralForces.SetNum(WheelOffsets.Num());

    const UPhysicsSettings* DrivePhysSettings = UPhysicsSettings::Get();
    const bool bAsyncPhysics = DrivePhysSettings && DrivePhysSettings->bTickPhysicsAsync;
    // A conservative feedback horizon covers the render sample and async state publication lag.
    // It changes controller gains only; Chaos still integrates force using its own timestep.
    const float AsyncStepSeconds = (bAsyncPhysics && FMath::IsFinite(DrivePhysSettings->AsyncFixedTimeStepSize))
        ? FMath::Clamp(DrivePhysSettings->AsyncFixedTimeStepSize, 0.001f, 0.1f) : 0.0f;
    const float SuspensionFeedbackSeconds = bAsyncPhysics
        ? FMath::Min(1.0f, 2.0f * FMath::Max(DeltaSeconds, AsyncStepSeconds))
        : DeltaSeconds;


    int32 PreviouslyGroundedCount = 0;
    for (const bool bWasG : WheelGrounded)
    {
        PreviouslyGroundedCount += bWasG ? 1 : 0;
    }

    FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(VehicleSuspensionTrace), false, this);
    QueryParams.AddIgnoredActor(this);

    // Under Async Physics, skip bottom-out chassis push points while wheels are already supporting
    // the car so the 5 bottom points never fight the 4 wheel springs and cause chassis vibration.
    if (!bAsyncPhysics || PreviouslyGroundedCount < 2)
    {
        ApplyChassisClearanceProtection(World, BodyTransform, QueryParams);
    }

    // Center clearance guard: only lifts when fewer than 2 wheels support the chassis (prevents fighting grounded springs).
    if (PreviouslyGroundedCount < 2 && MaxChassisAntiGroundStickForce > 0.0f && ChassisAntiGroundStickStrength > 0.0f)
    {
        const FVector BodyLocation = Body->GetComponentLocation();
        // The center guard is also a bottom-out bump-stop, not a ride-height controller.
        const float CollisionGuardHeight = BodyExtent.Z
            + FMath::Clamp(GetPhysicsBodyGroundClearance(), 1.0f, 8.0f);
        const float DesiredCenterHeight = LoadedWheelVisualRestBounds.IsValid
            ? FMath::Min(CollisionGuardHeight, GetDesiredCenterHeightAboveGround())
            : CollisionGuardHeight;
        const FVector ClearanceTraceStart = BodyLocation + FVector(0.0f, 0.0f, 64.0f);
        const FVector ClearanceTraceEnd = BodyLocation - FVector(0.0f, 0.0f, DesiredCenterHeight + 120.0f);
        FHitResult ClearanceHit;
        if (FPhysicsHelper::Raycast(this, ClearanceTraceStart, ClearanceTraceEnd, QueryParams, ClearanceHit))
        {
            const FVector ClearanceNormal = ClearanceHit.ImpactNormal.GetSafeNormal();
            if (FVector::DotProduct(ClearanceNormal, GravityUp) >= FMath::Max(0.54f, FMath::Clamp(MinSuspensionHitNormalDot, 0.0f, 1.0f) - 0.08f))
            {
                const float CurrentCenterHeight = FVector::DotProduct(BodyLocation - ClearanceHit.ImpactPoint, GravityUp);
                const float HeightError = DesiredCenterHeight - CurrentCenterHeight;
                if (HeightError > 1.0f)
                {
                    const FVector ClearanceAxis = FMath::Lerp(ClearanceNormal, GravityUp, 0.30f).GetSafeNormal();
                    const float ClearanceSpeed = FVector::DotProduct(BodyVelocity, ClearanceAxis);
                    const float LiftForce = FMath::Clamp(
                        HeightError * ChassisAntiGroundStickStrength * MassScale - ClearanceSpeed * ChassisAntiGroundStickDamping * MassScale,
                        0.0f,
                        MaxChassisAntiGroundStickForce * MassScale * 0.52f);
                    AddVehicleForce(ClearanceAxis * LiftForce);
                }
            }
        }
    }

    struct FVehicleWheelState
    {
        int32 Index = INDEX_NONE;
        FVector LocalOffset = FVector::ZeroVector;
        FVector MountWorld = FVector::ZeroVector;
        FVector ContactWorld = FVector::ZeroVector;
        FVector WheelForward = FVector::ForwardVector;
        FVector WheelRight = FVector::RightVector;
        FVector ImpactNormal = FVector::UpVector;
        FVector GroundVelocity = FVector::ZeroVector;
        bool bGrounded = false;
        bool bHasRoadTrace = false;
        bool bFront = false;
        bool bRightSide = false;
        float SpringLength = 0.0f;
        float RawSpringLength = 0.0f;
        float Compression = 0.0f;
        float NormalForce = 0.0f;
        float ForwardSpeed = 0.0f;
        float LateralSpeed = 0.0f;
    };

    // Inline allocator eliminates per-step heap allocations on the physics hot path.
    TArray<FVehicleWheelState, TInlineAllocator<16>> WheelStates;
    WheelStates.SetNum(WheelOffsets.Num());

    float FrontMostWheelX = WheelOffsets.Num() > 0 ? WheelOffsets[0].X : 0.0f;
    float RearMostWheelX = FrontMostWheelX;
    for (const FVector& Offset : WheelOffsets)
    {
        FrontMostWheelX = FMath::Max(FrontMostWheelX, Offset.X);
        RearMostWheelX = FMath::Min(RearMostWheelX, Offset.X);
    }
    const float AxleSplitX = (FrontMostWheelX + RearMostWheelX) * 0.5f;
    const float Wheelbase = FMath::Max(80.0f, FrontMostWheelX - RearMostWheelX);

    // GTA5-style speed-sensitive steering law + progressive real-steering-wheel curve:
    // Small wheel inputs stay gentle for calm straight-line adjustments, while holding sweeps smoothly to full lock.
    const float SafeMaxSteerDeg = FMath::Max(1.0f, MaxSteeringAngleDegrees);
    const float HighSpeedSteeringAuthority = FMath::Clamp(HighSpeedSteeringAuthorityScale, 0.85f, 1.35f);
    const float CoastingSteerAlpha = 1.0f - FMath::Clamp(FMath::Abs(SmoothedThrottleInput) / 0.25f, 0.0f, 1.0f);
    const float EffectiveHighSpeedSteeringDegrees = FMath::Clamp(
        FMath::Max(HighSpeedSteeringAngleDegrees, 7.5f) * FMath::Lerp(1.0f, 1.20f, CoastingSteerAlpha),
        1.0f,
        SafeMaxSteerDeg);
    const float CharSpeed = FMath::Max(950.0f, SteeringSpeedForFullAssist * 0.50f) * FMath::Lerp(1.0f, 1.18f, CoastingSteerAlpha);
    const float EffectiveSpeedAboveIdle = FMath::Max(0.0f, AbsBodyForwardSpeed - 280.0f);
    const float InvSpeedCurve = 1.0f / (1.0f + FMath::Square(EffectiveSpeedAboveIdle / CharSpeed));
    const float SteeringSpeedAlpha = FMath::Clamp(1.0f - InvSpeedCurve, 0.0f, 1.0f);
    const float JsonSteerEnvelopeDeg = FMath::Lerp(SafeMaxSteerDeg, EffectiveHighSpeedSteeringDegrees, SteeringSpeedAlpha);
    // GTA5 lateral-G allowance (~1.35g under throttle, ~1.75g coasting) so highway corners never feel locked out.
    const float MaxLateralAccelCmPerSecSq = FMath::Lerp(1350.0f, 1750.0f, CoastingSteerAlpha);
    const float ClampedSpeedSq = FMath::Max(AbsBodyForwardSpeed * AbsBodyForwardSpeed, 260.0f * 260.0f);
    const float PhysicalSteerLimitDeg = FMath::RadiansToDegrees(FMath::Atan((Wheelbase * MaxLateralAccelCmPerSecSq) / ClampedSpeedSq));
    const float EffectiveMaxSteeringDegrees = FMath::Clamp(
        FMath::Min(JsonSteerEnvelopeDeg, PhysicalSteerLimitDeg),
        FMath::Min(7.5f, SafeMaxSteerDeg),
        SafeMaxSteerDeg);
    const float AbsSmoothSteer = FMath::Abs(SmoothedSteeringInput);
    const float ProgressiveSteer = FMath::Sign(SmoothedSteeringInput) * (0.38f * AbsSmoothSteer + 0.62f * AbsSmoothSteer * AbsSmoothSteer);
    const float BaseSteeringAngle = FMath::DegreesToRadians(EffectiveMaxSteeringDegrees * ProgressiveSteer);
    const float HighSpeedGripAlphaRaw = FMath::Clamp(AbsBodyForwardSpeed / FMath::Max(100.0f, HighSpeedLateralGripSpeed), 0.0f, 1.0f);
    const float HighSpeedGripAlpha = HighSpeedGripAlphaRaw * HighSpeedGripAlphaRaw * (3.0f - 2.0f * HighSpeedGripAlphaRaw);
    const float SpeedLateralGripScale = FMath::Lerp(1.0f, FMath::Clamp(HighSpeedLateralGripScale, 0.1f, 1.0f), HighSpeedGripAlpha);

    int32 GroundedWheels = 0;
    int32 GroundedFrontWheels = 0;
    int32 GroundedRearWheels = 0;
    bool bAnyWheelCompressingIntoGround = false;

    for (int32 WheelIndex = 0; WheelIndex < WheelOffsets.Num(); ++WheelIndex)
    {
        FVehicleWheelState& WheelState = WheelStates[WheelIndex];
        WheelState.Index = WheelIndex;
        WheelState.LocalOffset = WheelOffsets[WheelIndex];
        WheelState.bFront = WheelState.LocalOffset.X >= AxleSplitX;
        WheelState.bRightSide = WheelState.LocalOffset.Y > WheelTrackCenterY;
        const float SafeWheelRadius = GetEffectiveWheelRadius(WheelIndex);
        const bool bWasGrounded = WheelGrounded.IsValidIndex(WheelIndex) && WheelGrounded[WheelIndex];
        const float MinSpringLength = GetMinimumWheelSpringLength(WheelIndex);
        const float MaxSpringLength = GetEffectiveSuspensionRestLength(WheelIndex);
        const float TargetRideSpringLengthForWheel = GetTargetWheelSpringLength(WheelIndex);
        const float PreviousSpringLength = WheelSpringLengths.IsValidIndex(WheelIndex)
            ? FMath::Clamp(WheelSpringLengths[WheelIndex], MinSpringLength, MaxSpringLength)
            : TargetRideSpringLengthForWheel;
        WheelGrounded[WheelIndex] = false;
        WheelSpringLengths[WheelIndex] = TargetRideSpringLengthForWheel;

        const FVector MountWorld = BodyTransform.TransformPosition(WheelState.LocalOffset);
        const FVector SuspensionTraceAxis = FMath::Lerp(Up, GravityUp, 0.32f).GetSafeNormal();
        const FVector SafeTraceAxis = SuspensionTraceAxis.IsNearlyZero() ? Up : SuspensionTraceAxis;
        const float TraceUpDistance = FMath::Max(4.0f, SafeWheelRadius * 0.24f);
        const float TraceDownDistance = MaxSpringLength + SuspensionTraceExtra + SafeWheelRadius + FMath::Max(8.0f, SafeWheelRadius * 0.18f);
        const FVector TraceStart = MountWorld + SafeTraceAxis * TraceUpDistance;
        const FVector TraceEnd = MountWorld - SafeTraceAxis * TraceDownDistance;
        FHitResult Hit;
        bool bHasSuspensionHit = false;
        if (bUseSuspensionSweep)
        {
            const float SweepRadius = FMath::Clamp(SafeWheelRadius * SuspensionSweepRadiusScale, 2.0f, SafeWheelRadius * 0.9f);
            bHasSuspensionHit = World->SweepSingleByChannel(
                Hit,
                TraceStart,
                TraceEnd,
                FQuat::Identity,
                ECC_Visibility,
                FCollisionShape::MakeSphere(SweepRadius),
                QueryParams);
        }
        if (!bHasSuspensionHit)
        {
            bHasSuspensionHit = FPhysicsHelper::Raycast(this, TraceStart, TraceEnd, QueryParams, Hit);
        }
        const float MinAcceptableSuspensionNormalDot = FMath::Clamp(MinSuspensionHitNormalDot, 0.0f, 1.0f);
        if (bHasSuspensionHit)
        {
            const FVector CandidateNormal = Hit.ImpactNormal.GetSafeNormal();
            const float CandidateNormalDot = FMath::Max(
                FVector::DotProduct(CandidateNormal, Up),
                FVector::DotProduct(CandidateNormal, GravityUp));
            bHasSuspensionHit = CandidateNormalDot >= MinAcceptableSuspensionNormalDot;
        }
        if (!bHasSuspensionHit && Hit.bBlockingHit)
        {
            // Sphere sweeps hit the vertical face of a curb/step before the tire reaches the top.
            // Probe a short distance over that face so the suspension can start lifting the chassis
            // with the wheel instead of letting the wheel visual consume the whole ledge.
            const FHitResult RejectedHit = Hit;
            bool bRecoveredStepTop = false;
            {
                FVector StepProbeDirection = FVector::VectorPlaneProject(BodyVelocity, GravityUp);
                if (StepProbeDirection.SizeSquared() <= 100.0f)
                {
                    StepProbeDirection = FVector::VectorPlaneProject(Forward, GravityUp);
                }
                if (!StepProbeDirection.Normalize())
                {
                    StepProbeDirection = Forward.GetSafeNormal();
                }

                const float MaxStepProbeHeight = FMath::Clamp(MaxWheelStepHeight, 4.0f, 60.0f);
                const float ForwardProbeDistance = FMath::Clamp(SafeWheelRadius * 0.55f, 8.0f, 26.0f);
                const FVector ProbeBase = RejectedHit.ImpactPoint + StepProbeDirection * ForwardProbeDistance;
                const FVector StepProbeStart = ProbeBase + Up * (MaxStepProbeHeight + SafeWheelRadius + 10.0f);
                const FVector StepProbeEnd = ProbeBase - Up * (SafeWheelRadius + 12.0f);

                FHitResult StepTopHit;
                if (FPhysicsHelper::Raycast(this, StepProbeStart, StepProbeEnd, QueryParams, StepTopHit)
                    && StepTopHit.bBlockingHit
                    && FMath::Max(
                        FVector::DotProduct(StepTopHit.ImpactNormal.GetSafeNormal(), Up),
                        FVector::DotProduct(StepTopHit.ImpactNormal.GetSafeNormal(), GravityUp)) >= MinAcceptableSuspensionNormalDot)
                {
                    const float StepHeight = FVector::DotProduct(StepTopHit.ImpactPoint - RejectedHit.ImpactPoint, Up);
                    if (StepHeight >= -2.0f && StepHeight <= MaxStepProbeHeight + 2.0f)
                    {
                        Hit = StepTopHit;
                        bRecoveredStepTop = true;
                    }
                }
            }

            bHasSuspensionHit = bRecoveredStepTop;
        }

        if (!bHasSuspensionHit)
        {
            const float RelaxedSpringLength = FMath::FInterpTo(PreviousSpringLength, MaxSpringLength, ForceControlDeltaSeconds, FMath::Max(0.1f, SuspensionContactSmoothingSpeed));
            WheelState.SpringLength = RelaxedSpringLength;
            WheelState.MountWorld = MountWorld;
            WheelSpringLengths[WheelIndex] = RelaxedSpringLength;

            // Drop cached suspension force rapidly when the wheel is airborne so zero stale upward
            // lift lingers to float the chassis.
            WheelSuspensionForces[WheelIndex] = FMath::FInterpTo(WheelSuspensionForces[WheelIndex], 0.0f, ForceControlDeltaSeconds, FMath::Max(0.1f, SuspensionForceInterpSpeed * 3.0f));
            WheelLateralForces[WheelIndex] = FMath::FInterpTo(WheelLateralForces[WheelIndex], 0.0f, ForceControlDeltaSeconds, FMath::Max(0.1f, TireForceInterpSpeed * 2.0f));
            continue;
        }

        const FVector HitNormal = Hit.ImpactNormal.GetSafeNormal();
        const float HitDistance = FMath::Abs(FVector::DotProduct(MountWorld - Hit.ImpactPoint, Up));
        const float UnclampedSpringLength = HitDistance - SafeWheelRadius;
        WheelState.MountWorld = MountWorld;
        WheelState.ContactWorld = Hit.ImpactPoint;
        WheelState.ImpactNormal = HitNormal;
        WheelState.RawSpringLength = FMath::Max(0.0f, UnclampedSpringLength);
        WheelState.bHasRoadTrace = true;

        if (UnclampedSpringLength > MaxSpringLength + 3.5f)
        {
            // The road was seen by the wheel trace, but the tire is beyond real droop reach.
            // Do not invent support force or tire grip; use this trace only to help the chassis
            // rotate toward the ramp so physical contact can return naturally. A small tolerance
            // avoids flicker on polygon edges where the tire is visually almost touching.
            const float RelaxedSpringLength = FMath::FInterpTo(PreviousSpringLength, MaxSpringLength, ForceControlDeltaSeconds, FMath::Max(0.1f, SuspensionContactSmoothingSpeed));
            WheelState.SpringLength = RelaxedSpringLength;
            WheelSpringLengths[WheelIndex] = RelaxedSpringLength;
            WheelSuspensionForces[WheelIndex] = FMath::FInterpTo(WheelSuspensionForces[WheelIndex], 0.0f, ForceControlDeltaSeconds, FMath::Max(0.1f, SuspensionForceInterpSpeed * 3.0f));
            WheelLateralForces[WheelIndex] = FMath::FInterpTo(WheelLateralForces[WheelIndex], 0.0f, ForceControlDeltaSeconds, FMath::Max(0.1f, TireForceInterpSpeed * 2.0f));
            continue;
        }

        const float RawSpringLength = FMath::Clamp(UnclampedSpringLength, 0.0f, MaxSpringLength);
        const float PhysicalSpringLength = FMath::Clamp(RawSpringLength, MinSpringLength, MaxSpringLength);

        // Support force uses the measured trace length so bottom-out force is generated before the
        // chassis clips the ramp. Visual wheel travel is handled separately in UpdateWheelVisuals().
        const float ForceSpringLength = RawSpringLength;
        const float Compression = FMath::Max(0.0f, MaxSpringLength - ForceSpringLength);
        const FVector SuspensionPointVelocity = Body->GetPhysicsLinearVelocityAtPoint(MountWorld);
        // Use velocity relative to the contact surface, including moving platforms. Projecting
        // onto the road normal also removes uphill/downhill motion without a one-sided ramp hack.
        FVector GroundVelocity = FVector::ZeroVector;
        if (const UPrimitiveComponent* GroundComponent = Hit.GetComponent(); IsValid(GroundComponent))
        {
            GroundVelocity = GroundComponent->IsSimulatingPhysics()
                ? GroundComponent->GetPhysicsLinearVelocityAtPoint(Hit.ImpactPoint)
                : GroundComponent->GetComponentVelocity();
            if (GroundVelocity.ContainsNaN())
            {
                GroundVelocity = FVector::ZeroVector;
            }
        }
        WheelState.GroundVelocity = GroundVelocity;
        const FVector RelativeSuspensionPointVelocity = SuspensionPointVelocity - GroundVelocity;
        const float UpwardSpeedAtMount = FVector::DotProduct(RelativeSuspensionPointVelocity, Up);
        const FVector HorizontalSuspensionPointVelocity = FVector::VectorPlaneProject(RelativeSuspensionPointVelocity, GravityUp);
        const float HitNormalZForRebound = FMath::Clamp(FVector::DotProduct(HitNormal, GravityUp), 0.20f, 1.0f);
        const float WheelPlaneFollowUpSpeed = FMath::Max(
            0.0f,
            -FVector::DotProduct(HitNormal, HorizontalSuspensionPointVelocity) / HitNormalZForRebound);
        const float WheelSlopeAllowanceAlpha = FMath::Clamp((1.0f - HitNormalZForRebound) / 0.22f, 0.0f, 1.0f);
        const float WheelReboundThreshold = FMath::Max(
            FMath::Max(0.0f, GroundedReboundSpeedThreshold),
            WheelPlaneFollowUpSpeed + FMath::Lerp(20.0f, 54.0f, WheelSlopeAllowanceAlpha));
        const float SuspensionVelocityLimit = FMath::Max(60.0f, MaxSuspensionVelocity);
        const float SuspensionRelativeUpSpeed = FVector::DotProduct(
            RelativeSuspensionPointVelocity, HitNormal)
            / FMath::Max(0.35f, static_cast<float>(FVector::DotProduct(HitNormal, Up)));
        const float BodyCompressionVelocity = FMath::Clamp(-SuspensionRelativeUpSpeed, -SuspensionVelocityLimit, SuspensionVelocityLimit);
        // Async transforms may repeat between published results. Differentiating them adds spikes;
        // use the body's velocity there. At a hard stop the previous stored length is clamped,
        // so it cannot be differentiated against an unclamped measurement in either mode.
        const float TraceCompressionVelocity = (!bAsyncPhysics && bWasGrounded
            && PreviousSpringLength > MinSpringLength + 0.01f && ForceSpringLength > MinSpringLength)
            ? FMath::Clamp(
                (PreviousSpringLength - ForceSpringLength) / FMath::Max(0.001f, DeltaSeconds),
                -SuspensionVelocityLimit * 0.65f,
                SuspensionVelocityLimit)
            : 0.0f;
        float CompressionVelocity = BodyCompressionVelocity;
        if (!bAsyncPhysics && TraceCompressionVelocity > CompressionVelocity)
        {
            // A rising bump or ramp shortens the wheel trace before the chassis velocity has changed.
            // Blend that early compression signal in, but never use it to amplify rebound.
            CompressionVelocity = FMath::Lerp(
                CompressionVelocity,
                TraceCompressionVelocity,
                FMath::Clamp(SuspensionTraceCompressionVelocityBlend, 0.0f, 1.0f));
        }
        const bool bSuspensionCompressingIntoGround = CompressionVelocity > 8.0f || ForceSpringLength < PreviousSpringLength - 0.35f;
        bAnyWheelCompressingIntoGround = bAnyWheelCompressingIntoGround || bSuspensionCompressingIntoGround;

        const float TargetRideSpringLength = TargetRideSpringLengthForWheel;
        const float NeutralCompression = FMath::Max(1.0f, MaxSpringLength - TargetRideSpringLength);
        const float RideHeightError = TargetRideSpringLength - ForceSpringLength;
        const float GroundNormalZ = FMath::Clamp(FVector::DotProduct(HitNormal, GravityUp), 0.35f, 1.0f);
        const float SlopeSupportMultiplier = FMath::Clamp(1.0f / GroundNormalZ, 1.0f, 1.36f);
        const float DeepCompressionAlpha = FMath::Clamp(
            (TargetRideSpringLength - ForceSpringLength) / FMath::Max(1.0f, TargetRideSpringLength),
            0.0f,
            1.0f);
        const float WheelGroundBottomOutDepth = V3DVehicleSuspensionPolicy::BottomOutDepth(
            MinSpringLength, UnclampedSpringLength);
        const float StepCompressionDepth = V3DVehicleSuspensionPolicy::StepCompressionDepth(
            TargetRideSpringLength, ForceSpringLength);
        const bool bDeepStepCompression = StepCompressionDepth > KINDA_SMALL_NUMBER
            && (bSuspensionCompressingIntoGround || !bWasGrounded || DeepCompressionAlpha > 0.05f);
        const float NeutralSpringRate = RequiredSupportForcePerWheel / NeutralCompression;
        const float RequestedSpringRate = FMath::Max(1.0f, SuspensionStrength) * MassScale;
        // Keep static equilibrium pinned tightly to the authored wheel-to-chassis pose (1.0x at rest)
        // and balance compression/rebound damping so bumps never jack the chassis upward off the wheels.
        const float EffectiveSpringRate = FMath::Clamp(
            RequestedSpringRate,
            NeutralSpringRate * 0.96f,
            NeutralSpringRate * 1.04f);
        const float ProgressiveSpringMultiplier = FMath::Lerp(1.0f, 1.35f, DeepCompressionAlpha);
        const float SpringForce = Compression * EffectiveSpringRate * ProgressiveSpringMultiplier * SlopeSupportMultiplier;
        // Physically critical-damped shock absorber: c_crit = 2 * sqrt(k * m_wheel).
        // Prevents overdamped slow-motion floating (zeta >> 1) while avoiding pogo rebound (zeta << 1).
        const float WheelSprungMass = FMath::Max(1.0f, VehicleMassKg) / static_cast<float>(FMath::Max(1, WheelOffsets.Num()));
        const float CriticalDamping = 2.0f * FMath::Sqrt(FMath::Max(1.0f, EffectiveSpringRate) * WheelSprungMass);
        const float BaseDampingRatio = FMath::Clamp((SuspensionDamping * MassScale) / FMath::Max(1.0f, CriticalDamping), 0.55f, 1.05f);
        // Avoid aggressive delayed damping. The implicit correction below includes the
        // sample interval and retains exact static support without low-pass filter lag.
        const float EffectiveDampingRatio = bAsyncPhysics ? 1.0f
            : (CompressionVelocity >= 0.0f
                ? FMath::Clamp(BaseDampingRatio * 0.72f, 0.48f, 0.78f)
                : FMath::Clamp(BaseDampingRatio * 0.96f, 0.70f, 1.08f));
        const float EffectiveDamping = CriticalDamping * EffectiveDampingRatio;
        const float DamperCorrection = CompressionVelocity * EffectiveDamping;
        const float SuspensionForceLimit = FMath::Max(
            RequiredSupportForcePerWheel * 0.42f,
            FMath::Min(
                FMath::Max(1.0f, MaxSuspensionForcePerWheel) * MassScale,
                RequiredSupportForcePerWheel * FMath::Clamp(MaxSuspensionSupportMultiplier, 1.0f, 2.25f)));
        const float GroundContactGuardForceLimit = FMath::Max(0.0f, MaxWheelGroundContactGuardForce) * MassScale;
        const float StepFollowForceLimit = FMath::Max(0.0f, MaxStepBodyFollowAssistForce) * MassScale;
        const float EffectiveSuspensionForceLimit = (WheelGroundBottomOutDepth > KINDA_SMALL_NUMBER || bDeepStepCompression)
            ? FMath::Max(
                SuspensionForceLimit,
                FMath::Min(
                    SuspensionForceLimit + GroundContactGuardForceLimit + StepFollowForceLimit,
                    RequiredSupportForcePerWheel * 3.65f))
            : SuspensionForceLimit;

        // Measured compression carries static load; damping uses relative surface velocity.
        // In async mode the implicit solve predicts support during the next sample horizon,
        // including near full droop. Wheels outside the actual trace reach were rejected above.
        float AsyncSpringForce = SpringForce;
        float AsyncSpringRate = EffectiveSpringRate * ProgressiveSpringMultiplier * SlopeSupportMultiplier;
        float AsyncDamping = EffectiveDamping;
        float TargetSuspensionForce = FMath::Clamp(
            (SpringForce + DamperCorrection) * FMath::Clamp(SuspensionForceScale, 0.0f, 1.0f),
            0.0f,
            EffectiveSuspensionForceLimit);

        if (WheelGroundBottomOutDepth > KINDA_SMALL_NUMBER)
        {
            // The tire is at/inside the road according to the wheel trace. Add a short hard-stop
            // force so ramp entries cannot swallow the visual wheel before the chassis catches up.
            const float GroundGuardForce = FMath::Clamp(
                WheelGroundBottomOutDepth * FMath::Max(0.0f, WheelGroundContactGuardStrength) * MassScale
                    + FMath::Max(0.0f, CompressionVelocity) * FMath::Max(0.0f, WheelGroundContactGuardDamping) * MassScale,
                0.0f,
                GroundContactGuardForceLimit);
            TargetSuspensionForce = FMath::Clamp(TargetSuspensionForce + GroundGuardForce, 0.0f, EffectiveSuspensionForceLimit);
            // Include hard-stop stiffness in the SAME implicit solve. Adding a stiff explicit
            // assist after the stable spring would reintroduce delayed feedback oscillation.
            AsyncSpringForce += FMath::Min(WheelGroundBottomOutDepth
                * FMath::Max(0.0f, WheelGroundContactGuardStrength) * MassScale, GroundContactGuardForceLimit);
            AsyncSpringRate += FMath::Max(0.0f, WheelGroundContactGuardStrength) * MassScale;
            AsyncDamping += FMath::Max(0.0f, WheelGroundContactGuardDamping) * MassScale;
        }

        if (bDeepStepCompression)
        {
            // Curb/step compression should move the chassis with the tire. This assist is proportional
            // to the wheel's ride-height error and compression speed, and is capped separately so it
            // behaves like a short bump-stop rather than a constant hover force.
            const float StepFollowForce = FMath::Clamp(
                StepCompressionDepth * FMath::Max(0.0f, StepBodyFollowAssistStrength) * MassScale
                    + FMath::Max(0.0f, CompressionVelocity) * FMath::Max(0.0f, StepBodyFollowAssistDamping) * MassScale,
                0.0f,
                StepFollowForceLimit);
            TargetSuspensionForce = FMath::Clamp(TargetSuspensionForce + StepFollowForce, 0.0f, EffectiveSuspensionForceLimit);
            AsyncSpringForce += FMath::Min(StepCompressionDepth
                * FMath::Max(0.0f, StepBodyFollowAssistStrength) * MassScale, StepFollowForceLimit);
            AsyncSpringRate += FMath::Max(0.0f, StepBodyFollowAssistStrength) * MassScale;
            AsyncDamping += FMath::Max(0.0f, StepBodyFollowAssistDamping) * MassScale;
        }

        if (!bWasGrounded)
        {
            // New contact should support the 1000 kg chassis quickly when compressing into the road,
            // but still ease in when the chassis is rebounding upward.
            const bool bReboundingOnNewContact = UpwardSpeedAtMount > WheelReboundThreshold && !bSuspensionCompressingIntoGround;
            const bool bLoadingSuspensionOnNewContact = bSuspensionCompressingIntoGround || RideHeightError > 2.0f || bDeepStepCompression;
            const float NewContactSupportMultiplier = bReboundingOnNewContact ? 0.66f : (bDeepStepCompression ? 1.72f : (bLoadingSuspensionOnNewContact ? 1.46f : 1.04f));
            TargetSuspensionForce = FMath::Min(
                TargetSuspensionForce,
                RequiredSupportForcePerWheel * NewContactSupportMultiplier);
        }

        {
            // Progressive bump stop starts before the spring is fully collapsed. That extra travel support
            // stops the chassis from digging into a ramp/uphill face, but it is still capped by the same
            // suspension limit and rebound damping so it behaves like a rubber bump stop, not a launcher.
            const float BumpStopStartLength = FMath::Clamp(
                MinSpringLength + FMath::Max(1.0f, MaxWheelCompressionTravel) * 0.42f,
                MinSpringLength + 0.5f,
                FMath::Max(MinSpringLength + 0.5f, TargetRideSpringLength));
            if (ForceSpringLength < BumpStopStartLength)
            {
                const float BumpStopAlpha = FMath::Clamp((BumpStopStartLength - ForceSpringLength) / FMath::Max(1.0f, BumpStopStartLength), 0.0f, 1.0f);
                const float BumpStopCompressionSpeed = FMath::Max(0.0f, CompressionVelocity);
                const float BumpStopForce = BumpStopAlpha * BumpStopAlpha * RequiredSupportForcePerWheel * 1.05f
                    + (BumpStopStartLength - ForceSpringLength) * SuspensionStrength * MassScale * FMath::Lerp(0.32f, 0.62f, DeepCompressionAlpha)
                    + BumpStopCompressionSpeed * SuspensionDamping * MassScale * 0.24f * BumpStopAlpha;
                TargetSuspensionForce = FMath::Clamp(TargetSuspensionForce + BumpStopForce, 0.0f, EffectiveSuspensionForceLimit);
                const float BumpStopLinearRate = FMath::Max(0.0f, SuspensionStrength) * MassScale
                    * FMath::Lerp(0.32f, 0.62f, DeepCompressionAlpha);
                AsyncSpringForce += BumpStopAlpha * BumpStopAlpha * RequiredSupportForcePerWheel * 1.05f
                    + (BumpStopStartLength - ForceSpringLength) * BumpStopLinearRate;
                AsyncSpringRate += BumpStopLinearRate + 2.0f * BumpStopAlpha
                    * RequiredSupportForcePerWheel * 1.05f / FMath::Max(1.0f, BumpStopStartLength);
                AsyncDamping += FMath::Max(0.0f, SuspensionDamping) * MassScale * 0.24f * BumpStopAlpha;
            }
        }

        if (bAsyncPhysics)
        {
            TargetSuspensionForce = FMath::Clamp(V3DVehicleSuspensionPolicy::StableSupportForce(
                RequiredSupportForcePerWheel * SlopeSupportMultiplier, AsyncSpringForce, CompressionVelocity,
                AsyncSpringRate, AsyncDamping, WheelSprungMass, SuspensionFeedbackSeconds)
                * FMath::Clamp(SuspensionForceScale, 0.0f, 1.0f), 0.0f, EffectiveSuspensionForceLimit);
        }

        const bool bCompressingSuspension = CompressionVelocity > 0.0f || ForceSpringLength < PreviousSpringLength - 0.5f;
        // Do not filter the async damper force: the former 9 Hz low-pass retained upward force
        // after compression ended, adding energy on rebound. The implicit controller already
        // limits feedback. Skip the unused interpolation/rate-limit work in this hot path too.
        float SuspensionForce = TargetSuspensionForce;
        if (!bAsyncPhysics)
        {
            const float PreviousSuspensionForce = WheelSuspensionForces.IsValidIndex(WheelIndex) ? WheelSuspensionForces[WheelIndex] : 0.0f;
            const bool bSuspensionForceIncreasing = TargetSuspensionForce > PreviousSuspensionForce;
            float ContactBlendSpeed = bWasGrounded
                ? FMath::Max(0.1f, SuspensionForceInterpSpeed)
                : FMath::Max(0.1f, SuspensionForceInterpSpeed * 0.78f);
            ContactBlendSpeed *= bSuspensionForceIncreasing
                ? (bCompressingSuspension ? FMath::Max(0.1f, SuspensionCompressionRiseMultiplier) : 1.35f)
                : FMath::Max(0.1f, SuspensionReboundReleaseMultiplier);
            if (WheelGroundBottomOutDepth > KINDA_SMALL_NUMBER)
            {
                ContactBlendSpeed *= 2.25f;
            }
            const float SmoothedSuspensionForce = FMath::FInterpTo(PreviousSuspensionForce, TargetSuspensionForce, ForceControlDeltaSeconds, ContactBlendSpeed);
            float ForceChangeRateMultiplier = bSuspensionForceIncreasing
                ? (bCompressingSuspension ? FMath::Max(0.1f, SuspensionCompressionRiseMultiplier) : 1.35f)
                : FMath::Max(0.1f, SuspensionReboundReleaseMultiplier);
            if (WheelGroundBottomOutDepth > KINDA_SMALL_NUMBER)
            {
                ForceChangeRateMultiplier *= 2.25f;
            }
            const float SuspensionForceStep = FMath::Max(
                FMath::Max(1000.0f, MaxSuspensionForceChangePerSecond) * MassScale * ForceChangeRateMultiplier,
                RequiredSupportForcePerWheel * (WheelGroundBottomOutDepth > KINDA_SMALL_NUMBER ? 58.0f : (bSuspensionForceIncreasing ? 15.0f : 4.0f))) * ForceControlDeltaSeconds;
            SuspensionForce = FMath::Clamp(SmoothedSuspensionForce,
                PreviousSuspensionForce - SuspensionForceStep, PreviousSuspensionForce + SuspensionForceStep);
        }

        // If the chassis is already rebounding upward, do not keep pushing it up at full strength.
        // This keeps curbs and re-contact frames from becoming jumps while preserving normal spring support.
        if (UpwardSpeedAtMount > WheelReboundThreshold && !bSuspensionCompressingIntoGround)
        {
            const float ReboundAlpha = FMath::Clamp(
                (UpwardSpeedAtMount - WheelReboundThreshold) / FMath::Max(1.0f, WheelReboundThreshold * 2.0f),
                0.0f,
                1.0f);
            SuspensionForce *= FMath::Lerp(1.0f, 0.34f, ReboundAlpha);
        }

        if (!bWasGrounded)
        {
            // First contact remains capped to prevent hop, but not so low that the one-ton chassis
            // visibly waits before the suspension starts carrying the load.
            const bool bReboundingOnNewContact = UpwardSpeedAtMount > WheelReboundThreshold && !bSuspensionCompressingIntoGround;
            const bool bLoadingSuspensionOnNewContact = bSuspensionCompressingIntoGround || bCompressingSuspension || ForceSpringLength < TargetRideSpringLength - 1.0f || bDeepStepCompression;
            const float NewContactSupportMultiplier = bReboundingOnNewContact ? 0.66f : (bDeepStepCompression ? 1.68f : (bLoadingSuspensionOnNewContact ? 1.42f : 1.00f));
            SuspensionForce = FMath::Min(
                SuspensionForce,
                RequiredSupportForcePerWheel * NewContactSupportMultiplier);
        }

        const float TireNormalForce = SuspensionForce;
        WheelSuspensionForces[WheelIndex] = TireNormalForce;

        if (!bCaptureAsyncSnapshotForCurrentRun && SuspensionForce > KINDA_SMALL_NUMBER)
        {
            // Keep most of the load on the suspension, but apply it close enough to the tire contact
            // patch to create a real pitch-up moment on ramps. This prevents nose/chassis digging
            // without snapping the whole vehicle to the ground plane.
            const float SlopeAmount = FMath::Clamp(1.0f - FVector::DotProduct(HitNormal, GravityUp), 0.0f, 1.0f);
            const float UpBlend = FMath::Lerp(0.42f, 0.24f, SlopeAmount);
            const FVector SuspensionAxis = FMath::Lerp(HitNormal, Up, UpBlend).GetSafeNormal();
            const FVector SuspensionForceLocation = FMath::Lerp(Hit.ImpactPoint, MountWorld, 0.34f);
            AddVehicleForceAtLocation(SuspensionAxis * SuspensionForce, SuspensionForceLocation);
        }

        float WheelSteerAngle = 0.0f;
        if (WheelState.bFront)
        {
            WheelSteerAngle = BaseSteeringAngle;
            if (!FMath::IsNearlyZero(WheelSteerAngle, 0.001f) && AckermannStrength > 0.0f)
            {
                const float TurnSign = FMath::Sign(WheelSteerAngle);
                const float HalfTrack = FMath::Max(20.0f, FMath::Abs(WheelState.LocalOffset.Y));
                const float BaseTurnRadius = Wheelbase / FMath::Max(0.05f, FMath::Tan(FMath::Abs(WheelSteerAngle)));
                const bool bInnerWheel = TurnSign * WheelState.LocalOffset.Y > 0.0f;
                const float AdjustedRadius = FMath::Max(50.0f, BaseTurnRadius + (bInnerWheel ? -HalfTrack : HalfTrack));
                const float AckermannAngle = TurnSign * FMath::Atan(Wheelbase / AdjustedRadius);
                WheelSteerAngle = FMath::Lerp(WheelSteerAngle, AckermannAngle, FMath::Clamp(AckermannStrength, 0.0f, 1.0f));
            }
        }

        const FQuat SteerQuat(Up, WheelSteerAngle);
        FVector WheelForward = FVector::VectorPlaneProject(SteerQuat.RotateVector(Forward), HitNormal).GetSafeNormal();
        if (WheelForward.IsNearlyZero())
        {
            WheelForward = SteerQuat.RotateVector(Forward).GetSafeNormal();
        }
        FVector WheelRight = FVector::CrossProduct(HitNormal, WheelForward).GetSafeNormal();
        if (WheelRight.IsNearlyZero())
        {
            WheelRight = FVector::CrossProduct(Up, WheelForward).GetSafeNormal();
        }
        const FVector ContactVelocity = Body->GetPhysicsLinearVelocityAtPoint(Hit.ImpactPoint) - GroundVelocity;

        WheelState.MountWorld = MountWorld;
        WheelState.ContactWorld = Hit.ImpactPoint;
        WheelState.WheelForward = WheelForward;
        WheelState.WheelRight = WheelRight;
        WheelState.ImpactNormal = HitNormal;
        WheelState.bGrounded = true;
        WheelState.SpringLength = PhysicalSpringLength;
        WheelState.Compression = Compression;
        WheelState.NormalForce = TireNormalForce;
        WheelState.ForwardSpeed = FVector::DotProduct(ContactVelocity, WheelForward);
        WheelState.LateralSpeed = FVector::DotProduct(ContactVelocity, WheelRight);

        if (bCaptureAsyncSnapshotForCurrentRun)
        {
            FVehicleAsyncWheelSnapshot& AsyncWheel = PendingAsyncSnapshot.Wheels.AddDefaulted_GetRef();
            AsyncWheel.LocalOffset = WheelState.LocalOffset;
            AsyncWheel.ImpactPoint = Hit.ImpactPoint;
            AsyncWheel.ImpactNormal = HitNormal;
            AsyncWheel.GroundVelocity = GroundVelocity;
            AsyncWheel.WheelRadius = SafeWheelRadius;
            AsyncWheel.MinSpringLength = MinSpringLength;
            AsyncWheel.MaxSpringLength = MaxSpringLength;
            AsyncWheel.TargetRideSpringLength = TargetRideSpringLength;
            AsyncWheel.BumpStopStartLength = FMath::Clamp(
                MinSpringLength + FMath::Max(1.0f, MaxWheelCompressionTravel) * 0.42f,
                MinSpringLength + 0.5f,
                FMath::Max(MinSpringLength + 0.5f, TargetRideSpringLength));
            AsyncWheel.EffectiveSpringRate = EffectiveSpringRate;
            AsyncWheel.EffectiveDamping = EffectiveDamping;
            AsyncWheel.RequiredSupportForce = RequiredSupportForcePerWheel;
            AsyncWheel.SuspensionForceLimit = EffectiveSuspensionForceLimit;
            AsyncWheel.SuspensionForceScale = FMath::Clamp(SuspensionForceScale, 0.0f, 1.0f);
            AsyncWheel.SlopeSupportMultiplier = SlopeSupportMultiplier;
            AsyncWheel.SuspensionStrength = SuspensionStrength;
            AsyncWheel.SuspensionDamping = SuspensionDamping;
            AsyncWheel.GroundContactGuardStrength = WheelGroundContactGuardStrength;
            AsyncWheel.GroundContactGuardDamping = WheelGroundContactGuardDamping;
            AsyncWheel.GroundContactGuardForceLimit = GroundContactGuardForceLimit;
            AsyncWheel.SteerAngleRad = WheelSteerAngle;
            AsyncWheel.bHasContact = true;
            AsyncWheel.bFront = WheelState.bFront;
            AsyncWheel.bRightSide = WheelState.bRightSide;
        }

        WheelGrounded[WheelIndex] = true;
        WheelSpringLengths[WheelIndex] = PhysicalSpringLength;
        ++GroundedWheels;
        if (WheelState.bFront)
        {
            ++GroundedFrontWheels;
        }
        else
        {
            ++GroundedRearWheels;
        }
    }

    auto ApplyAntiRollForAxle = [&](bool bFrontAxle)
    {
        FVehicleWheelState* LeftWheel = nullptr;
        FVehicleWheelState* RightWheel = nullptr;
        for (FVehicleWheelState& WheelState : WheelStates)
        {
            if (!WheelState.bGrounded || WheelState.bFront != bFrontAxle)
            {
                continue;
            }

            if (WheelState.bRightSide)
            {
                RightWheel = &WheelState;
            }
            else
            {
                LeftWheel = &WheelState;
            }
        }

        if (!LeftWheel || !RightWheel)
        {
            return;
        }

        if (bCaptureAsyncSnapshotForCurrentRun)
        {
            return;
        }
        const float CompressionDifference = RightWheel->Compression - LeftWheel->Compression;
        const float TrackWidth = FMath::Max(40.0f, static_cast<float>((RightWheel->LocalOffset - LeftWheel->LocalOffset).Size2D()));
        const float SafeMassForRoll = FMath::Max(10.0f, VehicleMassKg);
        const float EstRollInertia = (SafeMassForRoll / 3.0f) * (BodyExtent.Y * BodyExtent.Y + BodyExtent.Z * BodyExtent.Z);
        const float RollRate = FVector::DotProduct(AngularVelocity, Forward);
        const float AntiRollForce = V3DVehicleSuspensionPolicy::DampedAntiRollForce(
            CompressionDifference,
            RollRate,
            TrackWidth,
            AntiRollBarStiffness,
            MassScale,
            MaxAntiRollForce * MassScale,
            EstRollInertia,
            FMath::Max(0.008f, SuspensionFeedbackSeconds));
        if (!FMath::IsNearlyZero(AntiRollForce, 1.0f))
        {
            const FVector AntiRollAxis = FMath::Lerp(GravityUp, Up, 0.35f).GetSafeNormal();
            AddVehicleForceAtLocation(AntiRollAxis * AntiRollForce, RightWheel->MountWorld);
            AddVehicleForceAtLocation(-AntiRollAxis * AntiRollForce, LeftWheel->MountWorld);
        }
    };

    ApplyAntiRollForAxle(true);
    ApplyAntiRollForAxle(false);

    const float FrontDriveShare = FMath::Clamp(DrivenFrontTorqueShare, 0.0f, 1.0f);
    const float RearDriveShare = 1.0f - FrontDriveShare;
    const float AbsThrottle = FMath::Abs(SmoothedThrottleInput);
    const float SafeSpeedLimit = FMath::Max(500.0f, MaxSpeedForward);
    const float SpeedLimitAlpha = FMath::Clamp((AbsBodyForwardSpeed - SafeSpeedLimit * 0.96f) / FMath::Max(1.0f, SafeSpeedLimit * 0.04f), 0.0f, 1.0f);
    const bool bAcceleratingTowardLimit = !FMath::IsNearlyZero(SmoothedThrottleInput, 0.01f) && FMath::Sign(SmoothedThrottleInput) == FMath::Sign(BodyForwardSpeed);
    const float SpeedLimiter = bAcceleratingTowardLimit ? (1.0f - SpeedLimitAlpha) : 1.0f;

    // Measure average road grade along the vehicle's forward travel direction for automatic transmission shifting.
    float AverageRoadGradeSin = FVector::DotProduct(Forward, GravityUp);
    if (GroundedWheels > 0)
    {
        float GradeSum = 0.0f;
        for (const FVehicleWheelState& WS : WheelStates)
        {
            if (WS.bGrounded)
            {
                GradeSum += FVector::DotProduct(WS.WheelForward, GravityUp);
            }
        }
        AverageRoadGradeSin = GradeSum / static_cast<float>(GroundedWheels);
    }
    const float TravelDirectionSign = SmoothedThrottleInput >= -0.02f ? 1.0f : -1.0f;
    const float EffectiveUphillGradeSin = FMath::Clamp(AverageRoadGradeSin * TravelDirectionSign, -0.5f, 0.5f);
    const float GearTorqueMultiplier = UpdateAutomaticTransmission(
        ForceControlDeltaSeconds,
        BodyForwardSpeed,
        EffectiveUphillGradeSin,
        SmoothedThrottleInput);

    // Precompute aerodynamic normal load contribution once per physics step.
    const float BodySpeedSq = BodyVelocity.SizeSquared();
    const float AeroSpeedAlpha = ComputeVehicleAeroSpeedAlpha(FMath::Sqrt(BodySpeedSq), MinimumDownforceSpeed);
    const float AeroDownforcePerWheel = (AeroSpeedAlpha > 0.0f && GroundedWheels > 0)
        ? FMath::Clamp(BodySpeedSq * FMath::Max(0.0f, GroundedDownforceCoefficient) * MassScale, 0.0f, FMath::Max(0.0f, MaxGroundedDownforce) * MassScale) / static_cast<float>(GroundedWheels)
        : 0.0f;
    const float FrontAeroPerWheelBase = (AeroSpeedAlpha > 0.0f && GroundedFrontWheels > 0)
        ? FMath::Clamp(BodySpeedSq * FMath::Max(0.0f, FrontDownforceCoefficient) * MassScale, 0.0f, FMath::Max(0.0f, MaxFrontDownforce) * MassScale) / static_cast<float>(GroundedFrontWheels)
        : 0.0f;

    const bool bStraightLineDrive = FMath::Abs(SmoothedSteeringInput) < 0.015f;
    const FVector CenterOfMassWorldCached = Body->GetCenterOfMass();

    for (const FVehicleWheelState& WheelState : WheelStates)
    {
        if (!WheelState.bGrounded || WheelState.NormalForce <= KINDA_SMALL_NUMBER)
        {
            continue;
        }

        const int32 GroundedAxleCount = WheelState.bFront ? FMath::Max(1, GroundedFrontWheels) : FMath::Max(1, GroundedRearWheels);
        const float AxleDriveShare = WheelState.bFront ? FrontDriveShare : RearDriveShare;
        const bool bThrottleIsBrake = AbsThrottle > 0.05f && FMath::Abs(WheelState.ForwardSpeed) > 40.0f && FMath::Sign(SmoothedThrottleInput) != FMath::Sign(WheelState.ForwardSpeed);
        const bool bRearHandbrakeWheel = bHandbrakeInput && !WheelState.bFront;

        // Real aerodynamic downforce increases tire normal load with v^2, boosting BOTH longitudinal
        // traction (climbs/acceleration) and lateral cornering grip.
        const float FrontAeroPerWheel = WheelState.bFront ? FrontAeroPerWheelBase : 0.0f;
        const float TireNormalLoad = WheelState.NormalForce + AeroDownforcePerWheel + FrontAeroPerWheel;

        float LongitudinalDemand = 0.0f;
        if (bRearHandbrakeWheel)
        {
            const float SmoothHbSign = V3DVehicleSuspensionPolicy::SmoothLowSpeedSign(WheelState.ForwardSpeed, 30.0f);
            LongitudinalDemand = -SmoothHbSign * BrakeForce * 0.72f * MassScale / static_cast<float>(FMath::Max(1, GroundedRearWheels));
        }
        else if (bThrottleIsBrake)
        {
            LongitudinalDemand = -FMath::Sign(WheelState.ForwardSpeed) * BrakeForce * MassScale * AbsThrottle / static_cast<float>(FMath::Max(1, GroundedWheels));
        }
        else if (AbsThrottle > 0.02f)
        {
            const float ProgressiveThrottle = FMath::Sign(SmoothedThrottleInput) * FMath::Pow(AbsThrottle, 1.35f);
            const float BaseDrive = (SmoothedThrottleInput >= 0.0f ? EngineForce * GearTorqueMultiplier : ReverseForce) * MassScale;
            LongitudinalDemand = ProgressiveThrottle * BaseDrive * AxleDriveShare * SpeedLimiter / static_cast<float>(GroundedAxleCount);
        }
        else if (FMath::Abs(WheelState.ForwardSpeed) > 1.0f)
        {
            const float SmoothSign = V3DVehicleSuspensionPolicy::SmoothLowSpeedSign(WheelState.ForwardSpeed, 35.0f);
            LongitudinalDemand = -SmoothSign * EngineBrakingForce * MassScale / static_cast<float>(FMath::Max(1, GroundedWheels));
        }

        if (FMath::Abs(WheelState.ForwardSpeed) > 1.0f && RollingResistance > 0.0f)
        {
            const float SmoothRollSign = V3DVehicleSuspensionPolicy::SmoothLowSpeedSign(WheelState.ForwardSpeed, 25.0f);
            LongitudinalDemand += -SmoothRollSign * TireNormalLoad * RollingResistance;
        }

        if (!bThrottleIsBrake && AbsThrottle <= 0.02f)
        {
            const float WheelMassForLong = FMath::Max(1.0f, VehicleMassKg) / static_cast<float>(FMath::Max(1, WheelOffsets.Num()));
            const float MaxPassiveLongForce = V3DVehicleSuspensionPolicy::NonReversingForceCap(
                WheelMassForLong,
                FMath::Abs(WheelState.ForwardSpeed),
                FMath::Max(0.016f, SuspensionFeedbackSeconds),
                0.55f);
            LongitudinalDemand = FMath::Clamp(LongitudinalDemand, -MaxPassiveLongForce, MaxPassiveLongForce);
        }

        const float UphillForwardAmount = FMath::Clamp(
            FVector::DotProduct(WheelState.WheelForward, GravityUp) * FMath::Sign(SmoothedThrottleInput),
            0.0f,
            0.40f);
        const float SlopeTractionAssist = FMath::Clamp(UphillForwardAmount / 0.20f, 0.0f, 1.0f);
        const float LongitudinalLimit = FMath::Max(
            1.0f,
            TireNormalLoad * TireLongitudinalFriction * FMath::Lerp(1.0f, 1.28f, SlopeTractionAssist));
        float LongitudinalForce = FMath::Clamp(LongitudinalDemand, -LongitudinalLimit, LongitudinalLimit);

        // Keep enough combined-slip budget for steering at speed instead of allowing throttle to
        // consume the complete tire friction circle and collapse lateral grip to zero.
        const float SteeringReserveActivity = FMath::Clamp(FMath::Abs(SmoothedSteeringInput), 0.0f, 1.0f)
            * FMath::Lerp(0.25f, 1.0f, HighSpeedGripAlpha);
        const float AxleReserveScale = WheelState.bFront ? 1.0f : 0.72f;
        const float LateralGripReserve = FMath::Clamp(
            SteeringLateralGripReserve * FMath::Lerp(1.0f, HighSpeedSteeringAuthority, HighSpeedGripAlpha)
                * SteeringReserveActivity * AxleReserveScale,
            0.0f,
            0.90f);
        const float MaxLongitudinalUsageForSteering = FMath::Sqrt(FMath::Max(
            0.0f,
            1.0f - LateralGripReserve * LateralGripReserve));
        const float SteeringLongitudinalLimit = LongitudinalLimit * MaxLongitudinalUsageForSteering;
        LongitudinalForce = FMath::Clamp(
            LongitudinalForce,
            -SteeringLongitudinalLimit,
            SteeringLongitudinalLimit);

        // Tire side force uses a Pacejka Magic Formula curve from slip angle for crisp turn-in,
        // strong peak grip around 7-12 deg slip, and smooth saturation without sudden slide-outs.
        const float SlipReferenceSpeed = FMath::Max(1.0f, TireSlipReferenceSpeed + FMath::Abs(WheelState.ForwardSpeed) * 0.04f);
        const float EffectiveLongitudinalSpeed = FMath::Max(SlipReferenceSpeed, FMath::Abs(WheelState.ForwardSpeed));
        const float SlipAngle = FMath::Atan2(WheelState.LateralSpeed, EffectiveLongitudinalSpeed);
        const float HandbrakeLatScale = bHandbrakeInput ? (WheelState.bFront ? 1.05f : 0.30f) : 1.0f;
        const float SteeringGripMultiplier = (WheelState.bFront ? FMath::Max(0.1f, FrontSteeringGripMultiplier) : FMath::Max(0.1f, RearSteeringGripMultiplier)) * HandbrakeLatScale;
        const float SteeringActivity = FMath::Clamp(FMath::Abs(SmoothedSteeringInput), 0.0f, 1.0f);
        const float EffectiveHighSpeedFrontGripBoost = FMath::Clamp(
            1.0f + (FMath::Clamp(HighSpeedFrontGripBoost, 1.0f, 2.0f) - 1.0f) * HighSpeedSteeringAuthority,
            1.0f,
            2.0f);
        const float FrontGripBoost = WheelState.bFront
            ? FMath::Lerp(1.0f, EffectiveHighSpeedFrontGripBoost, HighSpeedGripAlpha * SteeringActivity)
            : 1.0f;
        const float CorneringStiffness = FMath::Max(0.1f, TireCorneringStiffness)
            * FMath::Max(0.1f, LateralGrip) * SteeringGripMultiplier * FrontGripBoost;
        const float LateralCapacityBoost = WheelState.bFront ? FMath::Lerp(1.0f, FrontGripBoost, 0.45f) : 1.0f;
        const float LateralLimitBase = FMath::Min(TireNormalLoad * TireLateralFriction * SteeringGripMultiplier, MaxLateralGripForce * MassScale)
            * SpeedLateralGripScale * LateralCapacityBoost;
        const float LongitudinalUsage = FMath::Clamp(FMath::Abs(LongitudinalForce) / LongitudinalLimit, 0.0f, 1.0f);
        const float LateralLimit = LateralLimitBase * FMath::Sqrt(FMath::Max(0.0f, 1.0f - LongitudinalUsage * LongitudinalUsage));
        constexpr float PacejkaShapeC = 1.35f;
        const float PacejkaStiffnessB = CorneringStiffness / FMath::Max(0.5f, PacejkaShapeC * TireLateralFriction);
        const float PacejkaNormalized = -FMath::Sin(PacejkaShapeC * FMath::Atan(PacejkaStiffnessB * SlipAngle));
        float TargetLateralForce = FMath::Clamp(PacejkaNormalized * LateralLimit, -LateralLimit, LateralLimit) * FMath::Clamp(TireLateralForceScale, 0.0f, 1.0f);
        // Implicit stability bound: never apply more lateral force than can stop the wheel's lateral
        // slip over the feedback horizon, or delayed GT->PT integration reverses the slide every
        // frame and causes violent left-right fishtailing ("와리가리").
        const float WheelMassForLat = FMath::Max(1.0f, VehicleMassKg) / static_cast<float>(FMath::Max(1, WheelOffsets.Num()));
        const float LatFeedbackSec = FMath::Max(0.025f, SuspensionFeedbackSeconds);
        const float AbsWheelLatSpeed = FMath::Abs(WheelState.LateralSpeed);
        const float LowSpeedLatRamp = FMath::Clamp(AbsWheelLatSpeed / 6.0f, 0.0f, 1.0f);
        TargetLateralForce *= LowSpeedLatRamp;
        const float MaxNonReversingLatForce = V3DVehicleSuspensionPolicy::NonReversingForceCap(
            WheelMassForLat,
            AbsWheelLatSpeed,
            LatFeedbackSec,
            bAsyncPhysics ? 0.50f : 0.80f);
        TargetLateralForce = FMath::Clamp(TargetLateralForce, -MaxNonReversingLatForce, MaxNonReversingLatForce);

        // In async mode, do NOT low-pass filter lateral force with FInterpTo: filter lag keeps
        // pushing sideways AFTER lateral velocity crosses zero, pumping energy into left-right wobble.
        float LateralForce = TargetLateralForce;
        if (!bAsyncPhysics)
        {
            const float PreviousLateralForce = WheelLateralForces.IsValidIndex(WheelState.Index) ? WheelLateralForces[WheelState.Index] : 0.0f;
            const float SmoothedLateralForce = FMath::FInterpTo(PreviousLateralForce, TargetLateralForce, ForceControlDeltaSeconds, FMath::Max(0.1f, TireForceInterpSpeed));
            const float LateralForceStep = FMath::Max(1000.0f, MaxLateralForceChangePerSecond) * MassScale * ForceControlDeltaSeconds;
            LateralForce = FMath::Clamp(SmoothedLateralForce, PreviousLateralForce - LateralForceStep, PreviousLateralForce + LateralForceStep);
        }
        if (WheelLateralForces.IsValidIndex(WheelState.Index))
        {
            WheelLateralForces[WheelState.Index] = LateralForce;
        }

        const FVector CenterOfMassWorld = CenterOfMassWorldCached;
        const float HeightToCenter = FVector::DotProduct(CenterOfMassWorld - WheelState.ContactWorld, Up);
        const FVector CenterHeightLocation = WheelState.ContactWorld + Up * HeightToCenter;
        FVector LongitudinalForceLocation = FMath::Lerp(WheelState.ContactWorld, CenterHeightLocation, FMath::Clamp(DriveForceCenterOfMassHeightBlend, 0.0f, 1.0f));
        if (bStraightLineDrive)
        {
            // Project drive force onto the chassis lateral centerline when steering is centered so minor
            // left/right normal-force jitter cannot pull the car steadily to one side.
            const float LateralOffsetFromCoM = FVector::DotProduct(LongitudinalForceLocation - CenterOfMassWorld, WheelState.WheelRight);
            LongitudinalForceLocation -= WheelState.WheelRight * LateralOffsetFromCoM;
        }
        const FVector LateralForceLocation = FMath::Lerp(WheelState.ContactWorld, CenterHeightLocation, FMath::Clamp(LateralForceCenterOfMassHeightBlend, 0.0f, 1.0f));

        if (!bCaptureAsyncSnapshotForCurrentRun)
        {
            if (!FMath::IsNearlyZero(LongitudinalForce, 1.0f))
            {
                AddVehicleForceAtLocation(WheelState.WheelForward * LongitudinalForce, LongitudinalForceLocation);
            }
            if (!FMath::IsNearlyZero(LateralForce, 1.0f))
            {
                AddVehicleForceAtLocation(WheelState.WheelRight * LateralForce, LateralForceLocation);
            }
        }
    }

    if (GroundedWheels > 0)
    {
        const float GroundedRatioForAttitude = static_cast<float>(GroundedWheels) / static_cast<float>(FMath::Max(1, WheelOffsets.Num()));
        const FVector CurrentAngularVelocity = Body->GetPhysicsAngularVelocityInRadians();
        const FVector BodyForwardAxis = Body->GetForwardVector().GetSafeNormal();
        const FVector BodyRightAxis = Body->GetRightVector().GetSafeNormal();
        const float PitchRate = FVector::DotProduct(CurrentAngularVelocity, BodyRightAxis);
        const float RollRate = FVector::DotProduct(CurrentAngularVelocity, BodyForwardAxis);
        const FVector PitchRollAngularVelocity = BodyRightAxis * PitchRate + BodyForwardAxis * RollRate;

        if (GroundedPitchRollDampingTorque > 0.0f)
        {
            const float SafeMass = FMath::Max(10.0f, VehicleMassKg);
            const float EstPitchRollInertia = (SafeMass / 3.0f) * (BodyExtent.X * BodyExtent.X + BodyExtent.Z * BodyExtent.Z);
            const float MaxNonReversingPRTorque = (EstPitchRollInertia * static_cast<float>(PitchRollAngularVelocity.Size()) / FMath::Max(0.025f, SuspensionFeedbackSeconds))
                * (bAsyncPhysics ? 0.35f : 0.75f);
            const float TorqueCap = FMath::Min(FMath::Max(1.0f, MaxGroundedPitchRollDampingTorque * MassScale), FMath::Max(1.0f, MaxNonReversingPRTorque));
            const FVector PitchRollDampingTorque = (-PitchRollAngularVelocity * GroundedPitchRollDampingTorque * MassScale
                * FMath::Clamp(GroundedRatioForAttitude, 0.25f, 1.0f) * (bAsyncPhysics ? 0.45f : 1.0f))
                .GetClampedToMaxSize(TorqueCap);
            if (!bCaptureAsyncSnapshotForCurrentRun && !PitchRollDampingTorque.IsNearlyZero(1.0f))
            {
                AddVehicleTorqueInRadians(PitchRollDampingTorque);
            }
        }

        if (TerrainAttitudeTorqueStrength > 0.0f && GroundedWheels >= 1)
        {
            FVector FrontContactSum = FVector::ZeroVector;
            FVector RearContactSum = FVector::ZeroVector;
            FVector RightContactSum = FVector::ZeroVector;
            FVector LeftContactSum = FVector::ZeroVector;
            FVector WeightedNormalSum = FVector::ZeroVector;
            float FrontContactWeight = 0.0f;
            float RearContactWeight = 0.0f;
            float RightContactWeight = 0.0f;
            float LeftContactWeight = 0.0f;

            for (const FVehicleWheelState& WheelState : WheelStates)
            {
                if (!WheelState.bGrounded && !WheelState.bHasRoadTrace)
                {
                    continue;
                }

                // Use uniform grounded weight instead of noisy per-frame NormalForce so suspension
                // transients never feed back into TargetRoadUp and pitch/roll attitude torque.
                const float TraceWeight = WheelState.bGrounded
                    ? 1.0f
                    : FMath::Clamp(UngroundedRoadTraceAttitudeWeight, 0.0f, 1.0f);
                if (TraceWeight <= KINDA_SMALL_NUMBER)
                {
                    continue;
                }

                WeightedNormalSum += WheelState.ImpactNormal.GetSafeNormal() * TraceWeight;

                if (WheelState.bFront)
                {
                    FrontContactSum += WheelState.ContactWorld * TraceWeight;
                    FrontContactWeight += TraceWeight;
                }
                else
                {
                    RearContactSum += WheelState.ContactWorld * TraceWeight;
                    RearContactWeight += TraceWeight;
                }

                if (WheelState.bRightSide)
                {
                    RightContactSum += WheelState.ContactWorld * TraceWeight;
                    RightContactWeight += TraceWeight;
                }
                else
                {
                    LeftContactSum += WheelState.ContactWorld * TraceWeight;
                    LeftContactWeight += TraceWeight;
                }
            }

            FVector TargetRoadUp = WeightedNormalSum.GetSafeNormal();
            if (FrontContactWeight > KINDA_SMALL_NUMBER
                && RearContactWeight > KINDA_SMALL_NUMBER
                && RightContactWeight > KINDA_SMALL_NUMBER
                && LeftContactWeight > KINDA_SMALL_NUMBER)
            {
                const FVector RoadForward = ((FrontContactSum / FrontContactWeight) - (RearContactSum / RearContactWeight)).GetSafeNormal();
                const FVector RoadRight = ((RightContactSum / RightContactWeight) - (LeftContactSum / LeftContactWeight)).GetSafeNormal();
                const FVector PlaneUp = FVector::CrossProduct(RoadForward, RoadRight).GetSafeNormal();
                if (!PlaneUp.IsNearlyZero())
                {
                    TargetRoadUp = (TargetRoadUp + PlaneUp * 1.45f).GetSafeNormal();
                }
            }

            if (TargetRoadUp.IsNearlyZero())
            {
                TargetRoadUp = GravityUp;
            }
            if (FVector::DotProduct(TargetRoadUp, GravityUp) < 0.0f)
            {
                TargetRoadUp *= -1.0f;
            }

            if (!bHasSmoothedRoadUp || SmoothedRoadUp.ContainsNaN() || SmoothedRoadUp.IsNearlyZero())
            {
                SmoothedRoadUp = TargetRoadUp;
                bHasSmoothedRoadUp = true;
            }
            else
            {
                const float BlendAlpha = 1.0f - FMath::Exp(-10.0f * ForceControlDeltaSeconds);
                SmoothedRoadUp = FMath::Lerp(SmoothedRoadUp, TargetRoadUp, BlendAlpha).GetSafeNormal();
                if (SmoothedRoadUp.IsNearlyZero())
                {
                    SmoothedRoadUp = TargetRoadUp;
                }
            }

            if (bCaptureAsyncSnapshotForCurrentRun)
            {
                PendingAsyncSnapshot.TargetRoadUp = SmoothedRoadUp;
                PendingAsyncSnapshot.bHasTargetRoadUp = true;
            }
            else
            {
                const FVector CurrentUp = Body->GetUpVector().GetSafeNormal();
                const FVector AttitudeErrorAxis = FVector::CrossProduct(CurrentUp, SmoothedRoadUp);
                const float SafeMassForAtt = FMath::Max(10.0f, VehicleMassKg);
                const float EstPRInertia = (SafeMassForAtt / 3.0f) * (BodyExtent.X * BodyExtent.X + BodyExtent.Z * BodyExtent.Z);
                const float MaxAttDamp = V3DVehicleSuspensionPolicy::NonReversingTorqueCap(
                    EstPRInertia,
                    static_cast<float>(PitchRollAngularVelocity.Size()),
                    FMath::Max(0.016f, SuspensionFeedbackSeconds),
                    0.45f);
                const FVector AttitudeDamping = (-PitchRollAngularVelocity * TerrainAttitudeTorqueDamping * MassScale)
                    .GetClampedToMaxSize(FMath::Max(1.0f, MaxAttDamp));
                const FVector AttitudeTorque = (AttitudeErrorAxis * TerrainAttitudeTorqueStrength * MassScale + AttitudeDamping)
                    .GetClampedToMaxSize(FMath::Max(1.0f, MaxTerrainAttitudeTorque * MassScale));
                if (!AttitudeTorque.IsNearlyZero(1.0f))
                {
                    const float AttitudeAsyncScale = bAsyncPhysics ? 0.40f : 1.0f;
                    AddVehicleTorqueInRadians(AttitudeTorque * FMath::Clamp(GroundedRatioForAttitude, 0.25f, 1.0f) * AttitudeAsyncScale);
                }
            }
        }

        // Skip discrete GT-delayed angular velocity snaps under Async Physics: reading a 1-2 frame
        // delayed velocity and injecting an opposite velocity-change impulse creates positive-feedback
        // pitch/roll shaking. Native Chaos AngularDamping(4.2) damps this with zero latency.
        if (!bAsyncPhysics)
        {
            const float MaxPitchRollRate = FMath::Max(0.1f, MaxGroundedPitchRollRateRadians);
            if (FMath::Abs(PitchRate) > MaxPitchRollRate || FMath::Abs(RollRate) > MaxPitchRollRate)
            {
                const FVector DeltaAngVel = (
                    BodyRightAxis * (FMath::Clamp(PitchRate, -MaxPitchRollRate, MaxPitchRollRate) - PitchRate)
                    + BodyForwardAxis * (FMath::Clamp(RollRate, -MaxPitchRollRate, MaxPitchRollRate) - RollRate))
                    .GetClampedToMaxSize(12.0);
                if (!DeltaAngVel.ContainsNaN() && !DeltaAngVel.IsNearlyZero())
                {
                    Body->AddAngularImpulseInRadians(DeltaAngVel, NAME_None, true);
                }
            }

            if (GroundedWheels >= 3
                && FMath::Abs(SmoothedThrottleInput) < 0.04f
                && FMath::Abs(SmoothedSteeringInput) < 0.04f
                && Body->GetPhysicsLinearVelocity().SizeSquared2D() < FMath::Square(120.0f))
            {
                const float KillAlpha = FMath::Clamp(ForceControlDeltaSeconds * FMath::Max(0.0f, LowSpeedPitchRollAngularDamping), 0.0f, 0.85f);
                if (KillAlpha > 0.0f)
                {
                    const FVector IdleAngularVelocity = Body->GetPhysicsAngularVelocityInRadians();
                    const float IdlePitchRate = FVector::DotProduct(IdleAngularVelocity, BodyRightAxis);
                    const float IdleRollRate = FVector::DotProduct(IdleAngularVelocity, BodyForwardAxis);
                    const FVector IdlePitchRollDelta = (-(BodyRightAxis * IdlePitchRate + BodyForwardAxis * IdleRollRate) * KillAlpha)
                        .GetClampedToMaxSize(12.0);
                    if (!IdlePitchRollDelta.ContainsNaN() && !IdlePitchRollDelta.IsNearlyZero())
                    {
                        Body->AddAngularImpulseInRadians(IdlePitchRollDelta, NAME_None, true);
                    }
                }
            }
        }
    }

    if (GroundedWheels > 0)
    {
        const float GroundedRatioForRebound = static_cast<float>(GroundedWheels) / static_cast<float>(FMath::Max(1, WheelOffsets.Num()));
        const FVector CurrentVelocity = Body->GetPhysicsLinearVelocity();
        const float ReboundThreshold = FMath::Max(0.0f, GroundedReboundSpeedThreshold);

        // Rebound damping should kill launch energy, but it must not cap the vertical velocity required
        // to follow a real ramp. Estimate the Z speed needed to stay on the average contact plane and
        // use that as the damping threshold while the wheels are on a drivable slope.
        FVector WeightedGroundNormal = FVector::ZeroVector;
        FVector WeightedGroundVelocity = FVector::ZeroVector;
        float WeightedGroundNormalWeight = 0.0f;
        for (const FVehicleWheelState& WheelState : WheelStates)
        {
            if (!WheelState.bGrounded)
            {
                continue;
            }

            const float WheelWeight = FMath::Max(1.0f, WheelState.NormalForce);
            WeightedGroundNormal += WheelState.ImpactNormal.GetSafeNormal() * WheelWeight;
            WeightedGroundVelocity += WheelState.GroundVelocity * WheelWeight;
            WeightedGroundNormalWeight += WheelWeight;
        }

        // All rebound tests must use the same relative frame as the wheel dampers. Otherwise
        // a rising platform would count as chassis rebound and cancel its suspension support.
        const FVector AverageGroundVelocity = WeightedGroundNormalWeight > 0.0f
            ? WeightedGroundVelocity / WeightedGroundNormalWeight : FVector::ZeroVector;
        const FVector RelativeVelocity = CurrentVelocity - AverageGroundVelocity;
        const float WorldUpSpeed = FVector::DotProduct(RelativeVelocity, GravityUp);
        float EffectiveReboundThreshold = ReboundThreshold;
        if (WeightedGroundNormalWeight > 0.0f)
        {
            const FVector AverageGroundNormal = (WeightedGroundNormal / WeightedGroundNormalWeight).GetSafeNormal();
            if (!AverageGroundNormal.IsNearlyZero() && FVector::DotProduct(AverageGroundNormal, GravityUp) > 0.20f)
            {
                const FVector HorizontalVelocity = FVector::VectorPlaneProject(RelativeVelocity, GravityUp);
                const float PlaneFollowUpSpeed = FMath::Max(
                    0.0f,
                    -FVector::DotProduct(AverageGroundNormal, HorizontalVelocity) / FVector::DotProduct(AverageGroundNormal, GravityUp));
                const float SlopeAllowanceAlpha = FMath::Clamp((1.0f - FVector::DotProduct(AverageGroundNormal, GravityUp)) / 0.22f, 0.0f, 1.0f);
                EffectiveReboundThreshold = FMath::Max(
                    EffectiveReboundThreshold,
                    PlaneFollowUpSpeed + FMath::Lerp(24.0f, 58.0f, SlopeAllowanceAlpha));
            }
        }

        if (WorldUpSpeed > EffectiveReboundThreshold && !bAnyWheelCompressingIntoGround)
        {
            const float ReboundDampingForce = FMath::Clamp(
                (WorldUpSpeed - EffectiveReboundThreshold) * FMath::Max(0.0f, GroundedReboundDamping) * MassScale * FMath::Clamp(GroundedRatioForRebound, 0.25f, 1.0f),
                0.0f,
                FMath::Max(1.0f, MaxGroundedReboundDampingForce) * MassScale);
            if (ReboundDampingForce > KINDA_SMALL_NUMBER)
            {
                AddVehicleForce(-GravityUp * ReboundDampingForce);
            }

            // A real damper removes rebound energy. The cap is ramp-aware, and it is skipped
            // while any wheel is actively compressing so uphill ramps can lift the car naturally.
            const float MaxRetainedUpSpeed = FMath::Max(EffectiveReboundThreshold * 1.18f, EffectiveReboundThreshold + 22.0f);
            if (!bAsyncPhysics && WorldUpSpeed > MaxRetainedUpSpeed)
            {
                const FVector ReboundVelDelta = (-GravityUp * (WorldUpSpeed - MaxRetainedUpSpeed)).GetClampedToMaxSize(2500.0);
                if (!ReboundVelDelta.ContainsNaN() && !ReboundVelDelta.IsNearlyZero())
                {
                    Body->AddImpulse(ReboundVelDelta, NAME_None, true);
                }
            }
        }
    }

    if (GroundedWheels >= 2)
    {
        FVector WeightedGroundNormal = FVector::ZeroVector;
        float WeightedGroundNormalWeight = 0.0f;
        for (const FVehicleWheelState& WheelState : WheelStates)
        {
            if (!WheelState.bGrounded)
            {
                continue;
            }

            const float WheelWeight = FMath::Max(1.0f, WheelState.NormalForce);
            WeightedGroundNormal += WheelState.ImpactNormal.GetSafeNormal() * WheelWeight;
            WeightedGroundNormalWeight += WheelWeight;
        }

        const FVector AverageGroundNormal = WeightedGroundNormalWeight > KINDA_SMALL_NUMBER
            ? (WeightedGroundNormal / WeightedGroundNormalWeight).GetSafeNormal()
            : GravityUp;
        const float SlopeJitterAlpha = AverageGroundNormal.IsNearlyZero()
            ? 0.0f
            : FMath::Clamp((1.0f - FVector::DotProduct(AverageGroundNormal, GravityUp)) / 0.18f, 0.0f, 1.0f);
        const float SpeedAlpha = FMath::Clamp(AbsBodyForwardSpeed / VehicleLowSpeedSlopeDampingMaxSpeed, 0.0f, 1.0f);
        const float ControlAlpha = FMath::Clamp(
            FMath::Max(FMath::Abs(SmoothedThrottleInput), FMath::Abs(SmoothedSteeringInput)),
            0.0f,
            1.0f);
        const float GroundedRatioForVelocity = static_cast<float>(GroundedWheels) / static_cast<float>(FMath::Max(1, WheelOffsets.Num()));
        const float DampingAlpha = FMath::Clamp(
            ForceControlDeltaSeconds * VehicleLowSpeedSlopeDampingRate * (1.0f - SpeedAlpha)
                * FMath::Lerp(0.32f, 1.0f, SlopeJitterAlpha)
                * FMath::Lerp(1.0f, 0.55f, ControlAlpha)
                * FMath::Clamp(GroundedRatioForVelocity, 0.25f, 1.0f),
            0.0f,
            VehicleLowSpeedSlopeDampingMaxAlpha);

        if (DampingAlpha > KINDA_SMALL_NUMBER)
        {
            // Low-speed side slip on slopes is usually the visible source of left/right jitter.
            // Remove only a small amount of horizontal body-right velocity; steering and tire forces still own turning.
            FVector CurrentVelocity = Body->GetPhysicsLinearVelocity();
            const FVector FlatRight = FVector::VectorPlaneProject(Body->GetRightVector(), GravityUp).GetSafeNormal();
            if (!FlatRight.IsNearlyZero())
            {
                const float SideSpeed = FVector::DotProduct(CurrentVelocity, FlatRight);
                if (!FMath::IsNearlyZero(SideSpeed, 1.0f))
                {
                    if (!bAsyncPhysics)
                    {
                        const FVector SideDampDelta = (-FlatRight * (SideSpeed * DampingAlpha)).GetClampedToMaxSize(2500.0);
                        if (!SideDampDelta.ContainsNaN() && !SideDampDelta.IsNearlyZero())
                        {
                            Body->AddImpulse(SideDampDelta, NAME_None, true);
                        }
                    }
                }
            }
        }
    }

    {
        ApplyAeroDownforce(GroundedWheels);
        ApplyGroundedPitchRollDamping(GroundedWheels, ForceControlDeltaSeconds);
    }

    if (GroundedWheels > 0)
    {
        const float GroundedRatio = static_cast<float>(GroundedWheels) / static_cast<float>(FMath::Max(1, WheelOffsets.Num()));
        const float YawRate = FVector::DotProduct(Body->GetPhysicsAngularVelocityInRadians(), Up);
        const float YawDirectionSign = AbsBodyForwardSpeed > 35.0f
            ? FMath::Sign(BodyForwardSpeed)
            : (FMath::Abs(SmoothedThrottleInput) > 0.05f ? FMath::Sign(SmoothedThrottleInput) : 1.0f);

        // Bicycle-model target used only as a mild yaw-rate damper/assist. The actual turn moment still
        // comes from steered front-tire lateral forces at the wheel contact patches, so the car follows
        // a radius while moving instead of pivoting around its center.
        const float SteeringAmountForYaw = FMath::Clamp(FMath::Abs(SmoothedSteeringInput), 0.0f, 1.0f);
        const float ThrottleTurnActivity = FMath::Clamp(FMath::Abs(SmoothedThrottleInput), 0.0f, 1.0f);
        const float CoastingAlpha = 1.0f - FMath::Clamp(ThrottleTurnActivity / 0.25f, 0.0f, 1.0f);
        // Allow nimble turning even when coasting off-throttle (rolling or lifting off gas into a corner).
        const float CoastingTurnActivity = FMath::Clamp((AbsBodyForwardSpeed - 12.0f) / 70.0f, 0.0f, 1.0f);
        const float EffectiveTurnActivity = FMath::Max(ThrottleTurnActivity, CoastingTurnActivity);
        const float LowSpeedAssistSpeed = FMath::Max(0.0f, LowSpeedSteeringYawAssistSpeed)
            * FMath::Lerp(1.0f, 1.35f, CoastingAlpha) * SteeringAmountForYaw * EffectiveTurnActivity;
        const float EffectiveYawSpeed = FMath::Max(AbsBodyForwardSpeed, LowSpeedAssistSpeed);
        const float BicycleYawRate = YawDirectionSign * EffectiveYawSpeed * FMath::Tan(BaseSteeringAngle) / FMath::Max(80.0f, Wheelbase);
        // GTA5-style generous centripetal yaw cap so medium/high-speed turns carve cleanly without feeling locked out.
        const float CentripetalYawCap = FMath::Lerp(1150.0f, 1450.0f, CoastingAlpha) / FMath::Max(450.0f, AbsBodyForwardSpeed);
        const float HandbrakeYawBoost = bHandbrakeInput ? 1.38f : 1.0f;
        const float PhysicalYawRateLimit = FMath::Min(FMath::Max(1.0f, MaxAngularVelocityRadians), CentripetalYawCap * HandbrakeYawBoost);
        const float DesiredYawRate = FMath::Clamp(
            BicycleYawRate * (bHandbrakeInput ? 1.32f : 1.0f),
            -PhysicalYawRateLimit,
            PhysicalYawRateLimit);

        {
            const float SteeringAmount = FMath::Clamp(FMath::Abs(SmoothedSteeringInput), 0.0f, 1.0f);
            const float DesiredYawAbs = FMath::Abs(DesiredYawRate);
            const float YawRateAbs = FMath::Abs(YawRate);
            const float YawRateError = DesiredYawRate - YawRate;

            // Tire forces remain the primary steering mechanism. The direct yaw controller is limited to
            // measured understeer, uses front-wheel contact as authority, and blends from the existing
            // low-speed helper into a bounded high-speed helper instead of disappearing at speed.
            int32 FrontWheelCount = 0;
            for (const FVehicleWheelState& WheelState : WheelStates)
            {
                FrontWheelCount += WheelState.bFront ? 1 : 0;
            }
            const float FrontGroundedRatio = static_cast<float>(GroundedFrontWheels)
                / static_cast<float>(FMath::Max(1, FrontWheelCount));
            const float LowSpeedAssistAlpha = FMath::Clamp(1.0f - AbsBodyForwardSpeed / 1450.0f, 0.0f, 1.0f);
            const float HighSpeedAssistStart = FMath::Max(100.0f, HighSpeedYawAssistStartSpeed);
            const float HighSpeedAssistFullSpeed = FMath::Max(
                HighSpeedAssistStart + 600.0f,
                FMath::Min(FMath::Max(HighSpeedAssistStart + 1.0f, SteeringSpeedForFullAssist), HighSpeedAssistStart + 1800.0f));
            const float HighSpeedAssistRange = FMath::Max(300.0f, HighSpeedAssistFullSpeed - HighSpeedAssistStart);
            const float HighSpeedAssistAlpha = FMath::Clamp(
                (AbsBodyForwardSpeed - HighSpeedAssistStart) / HighSpeedAssistRange,
                0.0f,
                1.0f);
            const float DesiredYawDirection = FMath::Sign(DesiredYawRate);
            const float DirectedCurrentYawRate = DesiredYawDirection == 0.0f
                ? 0.0f
                : YawRate * DesiredYawDirection;
            const float UndersteerAlpha = SteeringAmount > 0.02f
                ? FMath::Clamp((DesiredYawAbs - FMath::Max(0.0f, DirectedCurrentYawRate)) / FMath::Max(0.12f, DesiredYawAbs), 0.0f, 1.0f)
                : 0.0f;
            const float AssistBlend = FMath::Max(LowSpeedAssistAlpha * 1.10f, HighSpeedAssistAlpha);
            const float AssistStrength = FMath::Lerp(
                SteeringYawRateAssist,
                FMath::Max(SteeringYawRateAssist, HighSpeedYawAssistStrength) * HighSpeedSteeringAuthority,
                HighSpeedAssistAlpha) * FMath::Lerp(1.0f, 1.32f, CoastingAlpha);
            const float YawAssistAlpha = SteeringAmount * UndersteerAlpha * AssistBlend
                * FMath::Clamp(FrontGroundedRatio, 0.0f, 1.0f);
            const float YawAssistTorque = YawRateError * AssistStrength * MassScale * GroundedRatio * YawAssistAlpha;

            // Stability damping is deliberately conditional. It catches excessive spin or idle yaw, but
            // does not fight the tire-generated turn while the car is following a reasonable bicycle-model yaw rate.
            // Electronic Stability Control (ESC): allows freer coasting turn-in while keeping full-throttle planted.
            const float AllowedYawRate = FMath::Max(0.12f, DesiredYawAbs * FMath::Lerp(1.15f, 1.32f, CoastingAlpha) + 0.08f);
            const float OvershootAlpha = FMath::Clamp((YawRateAbs - AllowedYawRate) / FMath::Max(0.08f, AllowedYawRate), 0.0f, 1.0f);
            const float IdleYawDampingAlpha = SteeringAmount < 0.02f ? 1.25f : (SteeringAmount < 0.06f ? 0.85f : 0.0f);
            const float DampingTargetYawRate = SteeringAmount > 0.06f ? DesiredYawRate : 0.0f;
            const float DampingError = DampingTargetYawRate - YawRate;
            // Implicit stability cap on yaw damping torque: never reverse YawRate across the async
            // feedback horizon (eliminates high-frequency left-right yaw oscillation / fishtailing).
            const float SafeMassForYaw = FMath::Max(10.0f, VehicleMassKg);
            const float EstYawInertia = (SafeMassForYaw / 3.0f) * (BodyExtent.X * BodyExtent.X + BodyExtent.Y * BodyExtent.Y);
            const float MaxNonReversingYawTorque = (EstYawInertia * FMath::Abs(DampingError) / FMath::Max(0.025f, SuspensionFeedbackSeconds))
                * (bAsyncPhysics ? 0.45f : 0.80f);
            const float RawYawDampingTorque = DampingError * SteeringYawDamping * MassScale * GroundedRatio
                * FMath::Max(IdleYawDampingAlpha, FMath::Max(0.35f, OvershootAlpha * 1.35f));
            const float YawDampingTorque = (SteeringAmount < 0.02f && YawRateAbs < 0.03f)
                ? 0.0f
                : FMath::Clamp(RawYawDampingTorque, -MaxNonReversingYawTorque, MaxNonReversingYawTorque);

            // Traction vector alignment (GTA-style lateral grip): smoothly converts grounded sideways
            // sliding velocity into forward cornering momentum so the car carves arcs instead of
            // drifting sideways like a hockey puck.
            if (GroundedWheels >= 2)
            {
                FVector EscVelocity = Body->GetPhysicsLinearVelocity();
                const FVector FlatForward = FVector::VectorPlaneProject(Forward, GravityUp).GetSafeNormal();
                const FVector FlatRight = FVector::VectorPlaneProject(Body->GetRightVector(), GravityUp).GetSafeNormal();
                if (!FlatForward.IsNearlyZero() && !FlatRight.IsNearlyZero() && !EscVelocity.ContainsNaN())
                {
                    const float ForwardComp = FVector::DotProduct(EscVelocity, FlatForward);
                    const float SideComp = FVector::DotProduct(EscVelocity, FlatRight);
                    const float PlanarSpeed = FMath::Sqrt(ForwardComp * ForwardComp + SideComp * SideComp);
                    if (PlanarSpeed > 60.0f && FMath::Abs(SideComp) > 5.0f)
                    {
                        const float HandbrakeEscScale = bHandbrakeInput ? 0.15f : 1.0f;
                        const float GripStrength = FMath::Clamp(GroundedRatio * FMath::Clamp(LateralGrip, 0.5f, 2.5f), 0.25f, 2.0f);
                        const float SideKillAlpha = (1.0f - FMath::Exp(-4.2f * GripStrength * ForceControlDeltaSeconds)) * HandbrakeEscScale;
                        const float RemovedSide = SideComp * SideKillAlpha;
                        // Preserve cornering speed cleanly while eliminating lateral slide.
                        const float RedirectedForwardBoost = FMath::Abs(RemovedSide) * 0.35f * (ForwardComp >= 0.0f ? 1.0f : -1.0f);
                        // Apply ESC lateral-to-forward redirection as a velocity-change delta so Chaos async
                        // physics keeps all newly integrated engine thrust instead of reverting to stale GT velocity.
                        if (!bAsyncPhysics)
                        {
                            const FVector EscVelDelta = ((-FlatRight * RemovedSide) + (FlatForward * RedirectedForwardBoost))
                                .GetClampedToMaxSize(2500.0);
                            if (!EscVelDelta.ContainsNaN() && !EscVelDelta.IsNearlyZero())
                            {
                                Body->AddImpulse(EscVelDelta, NAME_None, true);
                            }
                        }
                    }
                }
            }

            const float EffectiveSteeringTorqueLimit = MaxSteeringAssistTorque * MassScale
                * FMath::Lerp(1.0f, HighSpeedSteeringAuthority, HighSpeedAssistAlpha);
            const float CombinedYawCap = FMath::Min(
                EffectiveSteeringTorqueLimit,
                FMath::Max(FMath::Abs(YawAssistTorque), MaxNonReversingYawTorque));
            const float SteeringTotalTorque = FMath::Clamp(
                YawAssistTorque + YawDampingTorque,
                -CombinedYawCap,
                CombinedYawCap);
            if (!bCaptureAsyncSnapshotForCurrentRun && !FMath::IsNearlyZero(SteeringTotalTorque, 1.0f))
            {
                AddVehicleTorqueInRadians(Up * SteeringTotalTorque);
            }

            if (!bAsyncPhysics && !bCaptureAsyncSnapshotForCurrentRun)
            {
                const FVector CurrentAngularVelocity = Body->GetPhysicsAngularVelocityInRadians();
                const FVector BodyYawAngularVelocity = Up * FVector::DotProduct(CurrentAngularVelocity, Up);
                const FVector NonYawAngularVelocity = CurrentAngularVelocity - BodyYawAngularVelocity;
                const FVector PitchRollDampingTorque = (-NonYawAngularVelocity * UprightTorqueDamping * MassScale * 0.18f)
                    .GetClampedToMaxSize(FMath::Max(1.0f, UprightTorqueDamping * MassScale * 0.35f));
                if (!PitchRollDampingTorque.IsNearlyZero(1.0f))
                {
                    AddVehicleTorqueInRadians(PitchRollDampingTorque);
                }
            }
        }
    }
    else if (!bCaptureAsyncSnapshotForCurrentRun)
    {
        FVector AirTorque = (-AngularVelocity * FMath::Max(0.0f, AirborneAngularDampingTorque) * MassScale)
            .GetClampedToMaxSize(FMath::Max(1.0f, MaxAirborneAngularDampingTorque * MassScale));
        // GTA5-style mid-air pitch/roll control & upside-down self-righting when occupied.
        if (IsOccupied())
        {
            const FVector BodyRightAir = Body->GetRightVector().GetSafeNormal();
            const bool bUpsideDown = FVector::DotProduct(Up, GravityUp) < 0.25f && BodyVelocity.SizeSquared() < FMath::Square(320.0f);
            const float RollStrength = bUpsideDown ? 420000.0f : 185000.0f;
            AirTorque += Forward * (SmoothedSteeringInput * RollStrength * MassScale);
            if (!bUpsideDown)
            {
                AirTorque += BodyRightAir * (-SmoothedThrottleInput * 145000.0f * MassScale);
            }
        }
        AddVehicleTorqueInRadians(AirTorque);
    }

    if (bCaptureAsyncSnapshotForCurrentRun)
    {
        PendingAsyncSnapshot.GravityUp = GravityUp;
        PendingAsyncSnapshot.BodyExtent = BodyExtent;
        PendingAsyncSnapshot.VehicleMassKg = FMath::Max(10.0f, VehicleMassKg);
        PendingAsyncSnapshot.MassScale = MassScale;
        PendingAsyncSnapshot.Wheelbase = Wheelbase;
        PendingAsyncSnapshot.TrackWidth = FMath::Max(40.0f, BodyExtent.Y * 1.75f);
        PendingAsyncSnapshot.MaxSpeedForward = FMath::Max(500.0f, MaxSpeedForward);
        PendingAsyncSnapshot.SmoothedThrottleInput = SmoothedThrottleInput;
        PendingAsyncSnapshot.SmoothedSteeringInput = SmoothedSteeringInput;
        PendingAsyncSnapshot.GearTorqueMultiplier = GearTorqueMultiplier;
        PendingAsyncSnapshot.DrivenFrontTorqueShare = FrontDriveShare;
        PendingAsyncSnapshot.EngineForce = EngineForce;
        PendingAsyncSnapshot.ReverseForce = ReverseForce;
        PendingAsyncSnapshot.BrakeForce = BrakeForce;
        PendingAsyncSnapshot.EngineBrakingForce = EngineBrakingForce;
        PendingAsyncSnapshot.RollingResistance = RollingResistance;
        PendingAsyncSnapshot.TireLongitudinalFriction = TireLongitudinalFriction;
        PendingAsyncSnapshot.TireLateralFriction = TireLateralFriction;
        PendingAsyncSnapshot.TireCorneringStiffness = TireCorneringStiffness;
        PendingAsyncSnapshot.LateralGrip = LateralGrip;
        PendingAsyncSnapshot.MaxLateralGripForce = MaxLateralGripForce;
        PendingAsyncSnapshot.TireSlipReferenceSpeed = TireSlipReferenceSpeed;
        PendingAsyncSnapshot.TireLateralForceScale = FMath::Clamp(TireLateralForceScale, 0.0f, 1.0f);
        PendingAsyncSnapshot.FrontSteeringGripMultiplier = FrontSteeringGripMultiplier;
        PendingAsyncSnapshot.RearSteeringGripMultiplier = RearSteeringGripMultiplier;
        PendingAsyncSnapshot.SpeedLateralGripScale = SpeedLateralGripScale;
        PendingAsyncSnapshot.HighSpeedGripAlpha = HighSpeedGripAlpha;
        PendingAsyncSnapshot.HighSpeedSteeringAuthority = HighSpeedSteeringAuthority;
        PendingAsyncSnapshot.HighSpeedFrontGripBoost = HighSpeedFrontGripBoost;
        PendingAsyncSnapshot.SteeringLateralGripReserve = SteeringLateralGripReserve;
        PendingAsyncSnapshot.DriveForceCenterOfMassHeightBlend = DriveForceCenterOfMassHeightBlend;
        PendingAsyncSnapshot.LateralForceCenterOfMassHeightBlend = LateralForceCenterOfMassHeightBlend;
        PendingAsyncSnapshot.AntiRollBarStiffness = AntiRollBarStiffness;
        PendingAsyncSnapshot.MaxAntiRollForce = MaxAntiRollForce;
        PendingAsyncSnapshot.GroundedPitchRollDampingTorque = GroundedPitchRollDampingTorque;
        PendingAsyncSnapshot.MaxGroundedPitchRollDampingTorque = MaxGroundedPitchRollDampingTorque;
        PendingAsyncSnapshot.TerrainAttitudeTorqueStrength = TerrainAttitudeTorqueStrength;
        PendingAsyncSnapshot.TerrainAttitudeTorqueDamping = TerrainAttitudeTorqueDamping;
        PendingAsyncSnapshot.MaxTerrainAttitudeTorque = MaxTerrainAttitudeTorque;
        PendingAsyncSnapshot.SteeringYawRateAssist = SteeringYawRateAssist;
        PendingAsyncSnapshot.SteeringYawDamping = SteeringYawDamping;
        PendingAsyncSnapshot.MaxSteeringAssistTorque = MaxSteeringAssistTorque;
        PendingAsyncSnapshot.BaseSteeringAngleRad = BaseSteeringAngle;
        PendingAsyncSnapshot.LowSpeedSteeringYawAssistSpeed = LowSpeedSteeringYawAssistSpeed;
        PendingAsyncSnapshot.HighSpeedYawAssistStartSpeed = HighSpeedYawAssistStartSpeed;
        PendingAsyncSnapshot.HighSpeedYawAssistStrength = HighSpeedYawAssistStrength;
        PendingAsyncSnapshot.SteeringSpeedForFullAssist = SteeringSpeedForFullAssist;
        PendingAsyncSnapshot.MaxAngularVelocityRadians = MaxAngularVelocityRadians;
        PendingAsyncSnapshot.AirborneAngularDampingTorque = AirborneAngularDampingTorque;
        PendingAsyncSnapshot.MaxAirborneAngularDampingTorque = MaxAirborneAngularDampingTorque;
        PendingAsyncSnapshot.bStraightLineDrive = bStraightLineDrive;
        PendingAsyncSnapshot.bHandbrakeInput = bHandbrakeInput;
        PendingAsyncSnapshot.bIsOccupied = IsOccupied();
        PendingAsyncSnapshot.bValid = (PendingAsyncSnapshot.PhysicsObject != nullptr);
    }
}

void AVehiclePawn::ApplyAeroDownforce(int32 GroundedWheels)
{
    const FVector GravityUp = GetGravityUp();
    if (!IsValid(Body) || !Body->IsSimulatingPhysics())
    {
        return;
    }

    const FVector LinearVelocity = Body->GetPhysicsLinearVelocity();
    const float Speed = LinearVelocity.Size();
    const bool bGrounded = GroundedWheels > 0;
    const float ClearanceScale = GetDownforceClearanceScale();
    const float MassScale = GetVehicleMassScale();

    if (Speed > 50.0f && MaxAerodynamicDrag > 0.0f && AerodynamicDragCoefficient > 0.0f)
    {
        const float DragMagnitude = FMath::Clamp(Speed * Speed * FMath::Max(0.0f, AerodynamicDragCoefficient) * MassScale, 0.0f, MaxAerodynamicDrag * MassScale);
        AddVehicleForce(-LinearVelocity.GetSafeNormal() * DragMagnitude);
    }

    const float DownforceSpeedAlpha = ComputeVehicleAeroSpeedAlpha(Speed, MinimumDownforceSpeed);
    if (DownforceSpeedAlpha > 0.0f)
    {
        const float Coefficient = bGrounded ? GroundedDownforceCoefficient : AirborneDownforceCoefficient;
        const float MaxForce = (bGrounded ? MaxGroundedDownforce : MaxAirborneDownforce) * MassScale;
        if (Coefficient > 0.0f && MaxForce > 0.0f)
        {
            const FVector BodyUp = Body->GetUpVector();
            const float UprightAlpha = FMath::Clamp(FVector::DotProduct(BodyUp, GravityUp), 0.0f, 1.0f);
            const FVector ChassisDown = (-BodyUp).GetSafeNormal();
            const FVector DownDirection = FMath::Lerp(-GravityUp, ChassisDown, UprightAlpha).GetSafeNormal();
            const float Downforce = FMath::Clamp(Speed * Speed * Coefficient * MassScale, 0.0f, MaxForce) * ClearanceScale * DownforceSpeedAlpha;

            if (Downforce > KINDA_SMALL_NUMBER)
            {
                AddVehicleForce(DownDirection * Downforce);
            }
        }
    }

    const FVector GroundedDownDir = (-Body->GetUpVector()).GetSafeNormal();
    const FVector SafeDownDir = GroundedDownDir.IsNearlyZero() ? -GravityUp : GroundedDownDir;

    if (bGrounded && DownforceSpeedAlpha > 0.0f && SmoothedThrottleInput > 0.02f && ThrottleFrontDownforce > 0.0f)
    {
        // Apply downforce normal to the chassis/road so uphill driving gains tire traction rather than downhill drag.
        const float ThrottleCenterDownforce = FMath::Clamp(SmoothedThrottleInput * ThrottleFrontDownforce * 0.65f * MassScale, 0.0f, MaxGroundedDownforce * 0.45f * MassScale) * DownforceSpeedAlpha;
        AddVehicleForce(SafeDownDir * ThrottleCenterDownforce);
    }

    if (bGrounded && DownforceSpeedAlpha > 0.0f && MaxFrontDownforce > 0.0f)
    {
        const float ForwardSpeed = FMath::Abs(FVector::DotProduct(LinearVelocity, Body->GetForwardVector()));
        const float ForwardSpeedAlpha = ComputeVehicleAeroSpeedAlpha(ForwardSpeed, MinimumDownforceSpeed);
        const float SpeedFrontForce = ForwardSpeed * ForwardSpeed * FMath::Max(0.0f, FrontDownforceCoefficient) * MassScale * ForwardSpeedAlpha;
        const float ThrottleFrontForce = FMath::Max(0.0f, SmoothedThrottleInput) * FMath::Max(0.0f, ThrottleFrontDownforce) * MassScale * DownforceSpeedAlpha;
        const float GroundedRatio = static_cast<float>(GroundedWheels) / static_cast<float>(FMath::Max(1, WheelOffsets.Num()));
        const float FrontForce = FMath::Clamp((SpeedFrontForce + ThrottleFrontForce) * FMath::Clamp(GroundedRatio, 0.25f, 1.0f), 0.0f, MaxFrontDownforce * MassScale) * ClearanceScale;

        if (FrontForce > KINDA_SMALL_NUMBER)
        {
            AddVehicleForceAtLocation(SafeDownDir * FrontForce, GetFrontAxleForceLocation());
        }
    }
}

FVector AVehiclePawn::GetFrontAxleForceLocation() const
{
    if (!IsValid(Body))
    {
        return GetActorLocation() + GetActorForwardVector() * BodyExtent.X * 0.75f;
    }

    FVector LocalFrontOffset(BodyExtent.X * 0.75f, 0.0f, 0.0f);
    float FrontX = 0.0f;
    bool bHasWheelOffset = false;
    for (const FVector& Offset : WheelOffsets)
    {
        FrontX = bHasWheelOffset ? FMath::Max(FrontX, Offset.X) : Offset.X;
        bHasWheelOffset = true;
    }

    if (bHasWheelOffset)
    {
        FVector Sum = FVector::ZeroVector;
        int32 Count = 0;
        const float FrontBand = FMath::Max(8.0f, BodyExtent.X * 0.15f);
        for (const FVector& Offset : WheelOffsets)
        {
            if (Offset.X >= FrontX - FrontBand)
            {
                Sum += Offset;
                ++Count;
            }
        }

        if (Count > 0)
        {
            LocalFrontOffset = Sum / static_cast<float>(Count);
            LocalFrontOffset.Z = 0.0f;
        }
    }

    return Body->GetComponentTransform().TransformPosition(LocalFrontOffset);
}

void AVehiclePawn::ApplyGroundedPitchRollDamping(int32 GroundedWheels, float DeltaSeconds)
{
    const FVector GravityUp = GetGravityUp();
    if (!IsValid(Body) || !Body->IsSimulatingPhysics() || GroundedWheels <= 0 || DeltaSeconds <= 0.0f)
    {
        return;
    }

    const float GroundedRatio = static_cast<float>(GroundedWheels) / static_cast<float>(FMath::Max(1, WheelOffsets.Num()));
    const float DampingAlpha = FMath::Clamp(
        1.0f - FMath::Exp(-FMath::Max(0.0f, GroundedPitchRollAngularDamping) * FMath::Clamp(GroundedRatio, 0.25f, 1.0f) * DeltaSeconds),
        0.0f,
        1.0f);

    FVector AngularVelocity = Body->GetPhysicsAngularVelocityInRadians();
    if (AngularVelocity.ContainsNaN() || AngularVelocity.SizeSquared() > 900.0)
    {
        AngularVelocity = AngularVelocity.ContainsNaN() ? FVector::ZeroVector : AngularVelocity.GetClampedToMaxSize(30.0);
        Body->SetPhysicsAngularVelocityInRadians(AngularVelocity);
    }
    FVector YawAxis = Body->GetUpVector().GetSafeNormal();
    if (YawAxis.ContainsNaN() || YawAxis.IsNearlyZero())
    {
        YawAxis = GravityUp;
    }

    const FVector YawAngularVelocity = YawAxis * FVector::DotProduct(AngularVelocity, YawAxis);
    FVector PitchRollAngularVelocity = AngularVelocity - YawAngularVelocity;

    // Under Async Physics, native Chaos AngularDamping(4.2) damps pitch/roll directly on the
    // Physics Thread without GT->PT latency; skip discrete GT angular velocity snaps.
    const UPhysicsSettings* DampPhysSettings = UPhysicsSettings::Get();
    if (DampPhysSettings && DampPhysSettings->bTickPhysicsAsync)
    {
        return;
    }
    const FVector TargetPitchRoll = (PitchRollAngularVelocity * FMath::Clamp(1.0f - DampingAlpha, 0.0f, 1.0f))
        .GetClampedToMaxSize(FMath::Max(0.05f, MaxGroundedPitchRollAngularVelocity));
    const FVector PitchRollDelta = (TargetPitchRoll - PitchRollAngularVelocity).GetClampedToMaxSize(12.0);
    if (!PitchRollDelta.ContainsNaN() && !PitchRollDelta.IsNearlyZero())
    {
        Body->AddAngularImpulseInRadians(PitchRollDelta, NAME_None, true);
    }
}

float AVehiclePawn::GetDesiredCenterHeightAboveGround() const
{
    const float SafeRideHeightOffset = FMath::Clamp(RideHeightOffset, -30.0f, 30.0f);

    // The tire bottoms are the ride-height authority. Use a robust median rather than the maximum:
    // one wheel mesh with an oversized AABB/pivot must not raise the entire chassis and leave the
    // other tires in the air. Each rendered wheel is subsequently aligned to its own traced contact.
    TArray<float, TInlineAllocator<16>> RequiredCenterHeights;
    RequiredCenterHeights.Reserve(WheelOffsets.Num());
    for (int32 WheelIndex = 0; WheelIndex < WheelOffsets.Num(); ++WheelIndex)
    {
        const float LocalWheelBottomZ = WheelOffsets[WheelIndex].Z
            - GetTargetWheelSpringLength(WheelIndex)
            - GetEffectiveWheelRadius(WheelIndex);
        const float RequiredHeight = -LocalWheelBottomZ
            + LoadedWheelGroundContactBuffer
            + SafeRideHeightOffset;
        if (FMath::IsFinite(RequiredHeight) && RequiredHeight > 0.0f)
        {
            RequiredCenterHeights.Add(RequiredHeight);
        }
    }

    if (RequiredCenterHeights.Num() > 0)
    {
        RequiredCenterHeights.Sort();
        const int32 UpperMiddleIndex = RequiredCenterHeights.Num() / 2;
        const int32 LowerMiddleIndex = (RequiredCenterHeights.Num() - 1) / 2;
        const float DesiredHeight = 0.5f * (
            RequiredCenterHeights[LowerMiddleIndex] + RequiredCenterHeights[UpperMiddleIndex]);
        if (FMath::IsFinite(DesiredHeight))
        {
            return FMath::Max(1.0f, DesiredHeight);
        }
    }

    // Malformed/no-wheel fallback only. It is never combined with a valid authored tire pose.
    const float FallbackHeight = (LoadedBodyVisualBounds.IsValid
        ? -LoadedBodyVisualBounds.Min.Z + LoadedVisualBodyGroundClearance
        : BodyExtent.Z + GetPhysicsBodyGroundClearance()) + SafeRideHeightOffset;
    return FMath::Max(1.0f, FallbackHeight);
}

float AVehiclePawn::GetDownforceClearanceScale() const
{
    const FVector GravityUp = GetGravityUp();
    if (!IsValid(Body))
    {
        return 1.0f;
    }

    UWorld* World = GetWorld();
    if (!World)
    {
        return 1.0f;
    }

    FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(VehicleDownforceClearanceTrace), false, this);
    QueryParams.AddIgnoredActor(this);

    const FVector BodyLocation = Body->GetComponentLocation();
    const float DesiredCenterHeight = GetDesiredCenterHeightAboveGround();
    const float TraceUp = FMath::Max(80.0f, BodyExtent.Z + 80.0f);
    const FVector Start = BodyLocation + GravityUp * TraceUp;
    const FVector End = BodyLocation - GravityUp * (DesiredCenterHeight + TraceUp + 160.0f);

    FHitResult Hit;
    if (!FPhysicsHelper::Raycast(this, Start, End, QueryParams, Hit))
    {
        return 1.0f;
    }

    const float CurrentCenterHeight = FVector::DotProduct(BodyLocation - Hit.ImpactPoint, GravityUp);
    const float FadeRange = FMath::Max(12.0f, GetPhysicsBodyGroundClearance());
    const float LowHeight = DesiredCenterHeight - FadeRange;
    return FMath::Clamp((CurrentCenterHeight - LowHeight) / FadeRange, 0.0f, 1.0f);
}

void AVehiclePawn::UpdatePlayerControlCameraAndFadeState(const bool bPlayerControlled)
{
    if (IsValid(Body))
    {
        // Keep camera collision enabled on parked vehicles; while driving, ignore the vehicle's
        // own collider on ECC_Camera so world walls can push the camera close and trigger fade-out.
        Body->SetCollisionResponseToChannel(ECC_Camera, bPlayerControlled ? ECR_Ignore : ECR_Block);
    }
    if (IsValid(SpringArm))
    {
        SpringArm->bDoCollisionTest = true;
        if (bPlayerControlled)
        {
            SetCameraDistanceStage(CameraDistanceStage, true);
        }
    }
    if (InstancedRenderRegistrationId != INDEX_NONE)
    {
        if (UInstancedEntitySubsystem* InstancedEntities = UInstancedEntitySubsystem::Get(this))
        {
            InstancedEntities->SetEntityNearCameraFade(
                InstancedRenderRegistrationId,
                bPlayerControlled,
                v3d_runtime::material_fade_distance(true));
        }
    }
}

void AVehiclePawn::ComputeCameraStageParameters(const int32 Stage, float& OutArmLength, FVector& OutSocketOffset) const
{
    const float SafeHalfDiag = FMath::Max(
        210.0f,
        static_cast<float>(FVector2D(FMath::Max(1.0, BodyExtent.X), FMath::Max(1.0, BodyExtent.Y)).Size()));
    const float SizeScale = FMath::Clamp(SafeHalfDiag / 210.0f, 1.0f, 2.5f);

    switch (FMath::Clamp(Stage, 0, 2))
    {
    case 0: // Close
        OutArmLength = 680.0f * SizeScale;
        OutSocketOffset = FVector(0.0, 0.0, 125.0 * static_cast<double>(SizeScale));
        break;
    case 2: // Far
        OutArmLength = 1160.0f * SizeScale;
        OutSocketOffset = FVector(0.0, 0.0, 220.0 * static_cast<double>(SizeScale));
        break;
    case 1: // Medium (Default)
    default:
        OutArmLength = 880.0f * SizeScale;
        OutSocketOffset = FVector(0.0, 0.0, 165.0 * static_cast<double>(SizeScale));
        break;
    }
}

void AVehiclePawn::SetCameraDistanceStage(const int32 NewStage, const bool bImmediate)
{
    CameraDistanceStage = ((NewStage % 3) + 3) % 3;
    ComputeCameraStageParameters(CameraDistanceStage, TargetCameraArmLength, TargetCameraSocketOffset);
    if (bImmediate && IsValid(SpringArm))
    {
        SpringArm->TargetArmLength = TargetCameraArmLength;
        SpringArm->SocketOffset = TargetCameraSocketOffset;
    }
}

int32 AVehiclePawn::CycleCameraDistanceStage()
{
    SetCameraDistanceStage((CameraDistanceStage + 1) % 3, false);
    return CameraDistanceStage;
}

void AVehiclePawn::RestoreStoredPawnCamera(APlayerController* PlayerController, APawn* PawnToRestore) const
{
    if (!bResetCharacterCameraOnExit || !IsValid(PlayerController) || !IsValid(PawnToRestore))
    {
        return;
    }

    // Do not keep the vehicle camera's spring-arm pitch/roll after repossessing the character.
    // Align yaw to the restored character and reset pitch/roll to the normal character camera state.
    FRotator CleanCharacterRotation = PawnToRestore->GetActorRotation();
    CleanCharacterRotation = V3DGravityMath::UprightRotation(CleanCharacterRotation.Quaternion(), GetGravityUp()).Rotator();

    PlayerController->SetViewTarget(PawnToRestore);
    PlayerController->SetControlRotation(CleanCharacterRotation);
    PlayerController->ClientSetRotation(CleanCharacterRotation, true);
}

void AVehiclePawn::UpdateWheelVisuals(float DeltaSeconds)
{
    const FVector GravityUp = GetGravityUp();
    const bool bHasValidBody = IsValid(Body);
    const FTransform BodyTransform = bHasValidBody ? Body->GetComponentTransform() : GetActorTransform();
    const FVector Forward = bHasValidBody ? Body->GetForwardVector() : GetActorForwardVector();
    const FVector VisualLinearVelocity = bHasValidBody ? Body->GetPhysicsLinearVelocity() : FVector::ZeroVector;
    const float AbsForwardSpeed = FMath::Abs(FVector::DotProduct(VisualLinearVelocity, Forward));
    float VisualWheelbase = 240.0f;
    if (WheelOffsets.Num() >= 2)
    {
        float FrontX = WheelOffsets[0].X;
        float RearX = FrontX;
        for (const FVector& Offset : WheelOffsets)
        {
            FrontX = FMath::Max(FrontX, Offset.X);
            RearX = FMath::Min(RearX, Offset.X);
        }
        VisualWheelbase = FMath::Max(80.0f, FrontX - RearX);
    }
    const float SafeMaxSteerDeg = FMath::Max(1.0f, MaxSteeringAngleDegrees);
    const float VisualCoastingAlpha = 1.0f - FMath::Clamp(FMath::Abs(SmoothedThrottleInput) / 0.25f, 0.0f, 1.0f);
    const float VisualHighSpeedDeg = FMath::Clamp(FMath::Max(HighSpeedSteeringAngleDegrees, 7.5f) * FMath::Lerp(1.0f, 1.20f, VisualCoastingAlpha), 1.0f, SafeMaxSteerDeg);
    const float VisualCharSpeed = FMath::Max(950.0f, SteeringSpeedForFullAssist * 0.50f) * FMath::Lerp(1.0f, 1.18f, VisualCoastingAlpha);
    const float VisualEffSpeed = FMath::Max(0.0f, AbsForwardSpeed - 280.0f);
    const float VisualSteerAlpha = FMath::Clamp(1.0f - 1.0f / (1.0f + FMath::Square(VisualEffSpeed / VisualCharSpeed)), 0.0f, 1.0f);
    const float VisualJsonDeg = FMath::Lerp(SafeMaxSteerDeg, VisualHighSpeedDeg, VisualSteerAlpha);
    const float VisualPhysDeg = FMath::RadiansToDegrees(FMath::Atan((VisualWheelbase * FMath::Lerp(1350.0f, 1750.0f, VisualCoastingAlpha)) / FMath::Max(AbsForwardSpeed * AbsForwardSpeed, 260.0f * 260.0f)));
    const float VisualAbsSteer = FMath::Abs(SmoothedSteeringInput);
    const float VisualProgressiveSteer = FMath::Sign(SmoothedSteeringInput) * (0.38f * VisualAbsSteer + 0.62f * VisualAbsSteer * VisualAbsSteer);
    const float SteeringDegrees = VisualProgressiveSteer * FMath::Clamp(FMath::Min(VisualJsonDeg, VisualPhysDeg), FMath::Min(7.5f, SafeMaxSteerDeg), SafeMaxSteerDeg);
    WheelSpinDegrees.SetNum(WheelOffsets.Num());
    WheelVisualSpringLengths.SetNum(WheelOffsets.Num());

    UWorld* World = GetWorld();
    FCollisionQueryParams VisualQueryParams(SCENE_QUERY_STAT(VehicleWheelVisualGroundClampTrace), false, this);
    VisualQueryParams.AddIgnoredActor(this);

    auto CalculateWheelVisual = [&](int32 WheelIndex, FVector& OutLocalCenter, FRotator& OutRelativeRotation)
    {
        const float SafeWheelRadius = GetEffectiveWheelRadius(WheelIndex);
        const FVector MountWorld = BodyTransform.TransformPosition(WheelOffsets[WheelIndex]);
        const float MinSpringLength = GetMinimumWheelSpringLength(WheelIndex);
        const float MaxSpringLength = GetEffectiveSuspensionRestLength(WheelIndex);
        const float TargetRideSpringLength = GetTargetWheelSpringLength(WheelIndex);
        const float PhysicalSpringLength = WheelSpringLengths.IsValidIndex(WheelIndex)
            ? FMath::Clamp(WheelSpringLengths[WheelIndex], MinSpringLength, MaxSpringLength)
            : TargetRideSpringLength;
        const float VisualTravelScale = FMath::Clamp(WheelVisualSuspensionTravelScale, 0.1f, 1.0f);
        float TargetVisualSpringLength = FMath::Clamp(
            TargetRideSpringLength + (PhysicalSpringLength - TargetRideSpringLength) * VisualTravelScale,
            FMath::Min(TargetRideSpringLength, MinSpringLength),
            FMath::Max(TargetRideSpringLength, MaxSpringLength));

        const FVector WheelUp = BodyTransform.GetUnitAxis(EAxis::Z).GetSafeNormal();
        if (bPreventWheelVisualGroundPenetration && World && !WheelUp.IsNearlyZero())
        {
            const FVector VisualTraceAxis = FMath::Lerp(WheelUp, GravityUp, 0.32f).GetSafeNormal();
            const FVector SafeVisualTraceAxis = VisualTraceAxis.IsNearlyZero() ? WheelUp : VisualTraceAxis;
            const FVector VisualTraceStart = MountWorld + SafeVisualTraceAxis * FMath::Max(4.0f, SafeWheelRadius * 0.28f);
            const FVector VisualTraceEnd = MountWorld - SafeVisualTraceAxis * (MaxSpringLength + SuspensionTraceExtra + SafeWheelRadius + 16.0f);
            FHitResult VisualHit;
            bool bHasVisualGround = false;
            if (bUseSuspensionSweep)
            {
                const float VisualSweepRadius = FMath::Clamp(
                    SafeWheelRadius * FMath::Clamp(WheelVisualGroundSweepRadiusScale, 0.1f, 1.0f),
                    2.0f,
                    SafeWheelRadius * 0.98f);
                bHasVisualGround = World->SweepSingleByChannel(
                    VisualHit,
                    VisualTraceStart,
                    VisualTraceEnd,
                    FQuat::Identity,
                    ECC_Visibility,
                    FCollisionShape::MakeSphere(VisualSweepRadius),
                    VisualQueryParams);
            }
            if (!bHasVisualGround)
            {
                bHasVisualGround = FPhysicsHelper::Raycast(this, VisualTraceStart, VisualTraceEnd, VisualQueryParams, VisualHit);
            }

            if (bHasVisualGround
                && VisualHit.bBlockingHit
                && !VisualHit.bStartPenetrating
                && FMath::Max(
                    FVector::DotProduct(VisualHit.ImpactNormal.GetSafeNormal(), WheelUp),
                    FVector::DotProduct(VisualHit.ImpactNormal.GetSafeNormal(), GravityUp)) >= FMath::Clamp(MinSuspensionHitNormalDot, 0.0f, 1.0f))
            {
                const float MountToGround = FVector::DotProduct(MountWorld - VisualHit.ImpactPoint, WheelUp);
                const float GroundContactSpringLength = FMath::Clamp(
                    MountToGround - SafeWheelRadius - FMath::Max(0.0f, WheelVisualGroundContactBuffer),
                    0.0f,
                    MaxSpringLength);
                if (FMath::IsFinite(GroundContactSpringLength))
                {
                    // Align the tire bottom to the traced surface in both directions. The previous
                    // code only shortened the spring to prevent penetration; it never extended a
                    // hovering wheel down to the road, so a valid contact could still render a gap.
                    TargetVisualSpringLength = GroundContactSpringLength;
                }
            }
        }

        float& VisualSpringLength = WheelVisualSpringLengths[WheelIndex];
        if (VisualSpringLength <= 0.0f || DeltaSeconds <= 0.0f || (VisualSpringLength - TargetVisualSpringLength) > 4.0f)
        {
            // Snap immediately only on initialization or deep (>4 cm) road penetration.
            VisualSpringLength = TargetVisualSpringLength;
        }
        else
        {
            const float InterpSpeed = (VisualSpringLength > TargetVisualSpringLength)
                ? FMath::Max(0.1f, WheelVisualSuspensionInterpSpeed * 3.0f)
                : FMath::Max(0.1f, WheelVisualSuspensionInterpSpeed);
            VisualSpringLength = FMath::FInterpTo(
                VisualSpringLength,
                TargetVisualSpringLength,
                DeltaSeconds,
                InterpSpeed);
        }
        const FVector WheelCenterWorld = MountWorld - WheelUp * VisualSpringLength;
        OutLocalCenter = BodyTransform.InverseTransformPosition(WheelCenterWorld);
        const FVector Velocity = (Body ? Body->GetPhysicsLinearVelocityAtPoint(WheelCenterWorld) : FVector::ZeroVector);
        const float ForwardSpeed = FVector::DotProduct(Velocity, Forward);
        const FVector AuthoredWheelScale = LoadedWheelBaseScales.IsValidIndex(WheelIndex)
            ? LoadedWheelBaseScales[WheelIndex]
            : FVector::OneVector;
        const float MirrorSign = (AuthoredWheelScale.X * AuthoredWheelScale.Y * AuthoredWheelScale.Z) < 0.0f
            ? -1.0f
            : 1.0f;
        const float AuthoredSpinSign = WheelSpinDirection > 0.0f ? 1.0f : -1.0f;
        WheelSpinDegrees[WheelIndex] = FMath::UnwindDegrees(
            WheelSpinDegrees[WheelIndex]
            + FMath::RadiansToDegrees((ForwardSpeed / SafeWheelRadius) * DeltaSeconds)
                * AuthoredSpinSign
                * MirrorSign);

        const bool bFrontWheel = WheelOffsets[WheelIndex].X > 0.0f;
        OutRelativeRotation = FRotator(WheelSpinDegrees[WheelIndex], bFrontWheel ? SteeringDegrees : 0.0f, 0.0f);
    };

    UInstancedEntitySubsystem* InstancedEntities = UInstancedEntitySubsystem::Get(this);
    if (!InstancedEntities || InstancedRenderRegistrationId == INDEX_NONE)
    {
        return;
    }

    for (int32 WheelIndex = 0;
         WheelIndex < LoadedWheelRenderPartIndices.Num() && WheelIndex < WheelOffsets.Num();
         ++WheelIndex)
    {
        FVector LocalWheelCenter;
        FRotator RelativeRotation;
        CalculateWheelVisual(WheelIndex, LocalWheelCenter, RelativeRotation);

        const FQuat BaseRotation = LoadedWheelBaseRotations.IsValidIndex(WheelIndex)
            ? LoadedWheelBaseRotations[WheelIndex]
            : FQuat::Identity;
        const FVector BaseScale = LoadedWheelBaseScales.IsValidIndex(WheelIndex)
            ? LoadedWheelBaseScales[WheelIndex]
            : FVector::OneVector;
        const FVector MeshCenterOffset = LoadedWheelVisualCenterOffsets.IsValidIndex(WheelIndex)
            ? LoadedWheelVisualCenterOffsets[WheelIndex]
            : FVector::ZeroVector;
        const FQuat VisualRotation = (RelativeRotation.Quaternion() * BaseRotation).GetNormalized();
        const FVector RelativeLocation = LocalWheelCenter - VisualRotation.RotateVector(MeshCenterOffset * BaseScale);
        const FTransform WheelLocalTransform(VisualRotation, RelativeLocation, BaseScale);

        InstancedEntities->UpdateEntityPartLocalTransform(
            InstancedRenderRegistrationId,
            LoadedWheelRenderPartIndices[WheelIndex],
            WheelLocalTransform);
    }
}

FVector AVehiclePawn::GetGravityUp() const
{
    FVector Acceleration;
    if (GetWorld())
    {
        if (const auto* Fields = GetWorld()->GetSubsystem<UGravityFieldSubsystem>())
            if (Fields->Sample(GetActorLocation(), this, Acceleration))
                return Acceleration.IsNearlyZero() ? GetActorUpVector() : -Acceleration.GetSafeNormal();
        if (GetWorld()->GetGravityZ() > 0.0f) return FVector::DownVector;
    }
    return FVector::UpVector;
}

float AVehiclePawn::GetGravityMagnitude() const
{
    if (GetWorld())
        if (const auto* Fields = GetWorld()->GetSubsystem<UGravityFieldSubsystem>())
            return static_cast<float>(Fields->GetGravityAtLocation(GetActorLocation(), const_cast<AVehiclePawn*>(this)).Size());
    return 980.0f;
}

void AVehiclePawn::ComputeTrainBogieAxles(
    float& OutFrontAxleX,
    float& OutRearAxleX,
    float& OutWheelBottomLocalZ) const
{
    OutWheelBottomLocalZ = LoadedWheelVisualRestBounds.IsValid
        ? static_cast<float>(LoadedWheelVisualRestBounds.Min.Z)
        : -static_cast<float>(BodyExtent.Z);

    if (WheelOffsets.Num() >= 2)
    {
        float MinX = FLT_MAX;
        float MaxX = -FLT_MAX;
        for (const FVector& Offset : WheelOffsets)
        {
            MinX = FMath::Min(MinX, static_cast<float>(Offset.X));
            MaxX = FMath::Max(MaxX, static_cast<float>(Offset.X));
        }
        const float MidX = 0.5f * (MinX + MaxX);
        float FrontSum = 0.0f, RearSum = 0.0f;
        int32 FrontCount = 0, RearCount = 0;
        for (int32 WheelIdx = 0; WheelIdx < WheelOffsets.Num(); ++WheelIdx)
        {
            const float X = static_cast<float>(WheelOffsets[WheelIdx].X);
            if (X >= MidX) { FrontSum += X; ++FrontCount; }
            else { RearSum += X; ++RearCount; }
        }
        if (FrontCount > 0 && RearCount > 0)
        {
            OutFrontAxleX = FrontSum / static_cast<float>(FrontCount);
            OutRearAxleX = RearSum / static_cast<float>(RearCount);
            if ((OutFrontAxleX - OutRearAxleX) >= 20.0f)
            {
                return;
            }
        }
    }

    const float HalfBase = TrainBogieWheelbase > 20.0f
        ? (TrainBogieWheelbase * 0.5f)
        : FMath::Max(static_cast<float>(BodyExtent.X) * 0.65f, 80.0f);
    OutFrontAxleX = HalfBase;
    OutRearAxleX = -HalfBase;
}

void AVehiclePawn::UpdateTrainSimulation(float DeltaSeconds)
{
    if (!IsValid(Body) || DeltaSeconds <= 0.0f) return;
    if (Body->IsSimulatingPhysics())
    {
        Body->SetSimulatePhysics(false);
        Body->SetEnableGravity(false);
    }

    URailTrackSubsystem* RailTracks = URailTrackSubsystem::Get(this);
    if (!RailTracks || !RailTracks->HasTracks())
    {
        return;
    }

    if (!bTrainLockedToRail)
    {
        FVector SnapPos = FVector::ZeroVector;
        FVector SnapTan = FVector::ForwardVector;
        FVector SnapUp = FVector::UpVector;
        if (!RailTracks->FindNearestTrack(
            GetActorLocation(), TrainRailSnapDistance,
            ActiveRailTrackId, TrainTrackDistanceCm,
            SnapPos, SnapTan, SnapUp))
        {
            return;
        }
        TrainRailDirectionSign = (FVector::DotProduct(GetActorForwardVector(), SnapTan) >= 0.0f) ? 1.0f : -1.0f;
        bTrainLockedToRail = true;
    }

    const bool bDriverPresent = IsValid(GetController()) && GetController()->IsPlayerController();
    const float InterpSpeed = FMath::Max(0.5f, ThrottleInputInterpSpeed);
    SmoothedThrottleInput = FMath::FInterpTo(SmoothedThrottleInput, ThrottleInput, DeltaSeconds, InterpSpeed);

    if (bDriverPresent || !bTrainAutoCruise)
    {
        TrainEndpointDwellRemaining = 0.0f;
        if (bHandbrakeInput)
        {
            TrainSpeedCmPerSec = FMath::FInterpConstantTo(TrainSpeedCmPerSec, 0.0f, DeltaSeconds, TrainBrakeDeceleration * 1.4f);
        }
        else if (FMath::Abs(SmoothedThrottleInput) > 0.02f)
        {
            if (SmoothedThrottleInput * TrainSpeedCmPerSec < -10.0f)
            {
                const float BrakeRate = TrainBrakeDeceleration * FMath::Abs(SmoothedThrottleInput);
                TrainSpeedCmPerSec = FMath::FInterpConstantTo(TrainSpeedCmPerSec, 0.0f, DeltaSeconds, BrakeRate);
            }
            else
            {
                TrainSpeedCmPerSec += SmoothedThrottleInput * TrainAcceleration * DeltaSeconds;
                TrainSpeedCmPerSec = FMath::Clamp(TrainSpeedCmPerSec, -TrainMaxSpeed * 0.5f, TrainMaxSpeed);
            }
        }
        else
        {
            TrainSpeedCmPerSec = FMath::FInterpConstantTo(TrainSpeedCmPerSec, 0.0f, DeltaSeconds, TrainCoastDeceleration);
        }
    }
    else
    {
        // Autonomous rail cruising: glide smoothly along rail tracks, dwell briefly at open endpoints, then reverse.
        if (TrainEndpointDwellRemaining > 0.0f)
        {
            TrainEndpointDwellRemaining = FMath::Max(0.0f, TrainEndpointDwellRemaining - DeltaSeconds);
            TrainSpeedCmPerSec = FMath::FInterpConstantTo(TrainSpeedCmPerSec, 0.0f, DeltaSeconds, TrainBrakeDeceleration);
            if (TrainEndpointDwellRemaining <= 0.0f)
            {
                TrainRailDirectionSign = -TrainRailDirectionSign;
            }
        }
        else
        {
            const float TargetCruiseSpeed = FMath::Clamp(TrainMaxSpeed * TrainAutoCruiseSpeedRatio, 250.0f, TrainMaxSpeed);
            TrainSpeedCmPerSec = FMath::FInterpConstantTo(TrainSpeedCmPerSec, TargetCruiseSpeed, DeltaSeconds, TrainAcceleration * 0.75f);
        }
    }

    TrainTrackDistanceCm += TrainSpeedCmPerSec * TrainRailDirectionSign * DeltaSeconds;

    FVector CenterPos = FVector::ZeroVector;
    FVector CenterTan = FVector::ForwardVector;
    FVector CenterUp = FVector::UpVector;
    bool bReachedOpenEnd = false;
    if (!RailTracks->SampleTrackAtDistance(
        ActiveRailTrackId, TrainTrackDistanceCm, TrainRailDirectionSign,
        CenterPos, CenterTan, CenterUp, bReachedOpenEnd))
    {
        bTrainLockedToRail = false;
        ActiveRailTrackId = INDEX_NONE;
        TrainSpeedCmPerSec = 0.0f;
        return;
    }
    if (bReachedOpenEnd)
    {
        TrainSpeedCmPerSec = 0.0f;
        if (!bDriverPresent && bTrainAutoCruise && TrainEndpointDwellRemaining <= 0.0f)
        {
            TrainEndpointDwellRemaining = 2.5f;
        }
    }

    float FrontAxleX = 100.0f;
    float RearAxleX = -100.0f;
    float WheelBottomLocalZ = -static_cast<float>(BodyExtent.Z);
    ComputeTrainBogieAxles(FrontAxleX, RearAxleX, WheelBottomLocalZ);

    FVector PosFront = CenterPos, TanFront = CenterTan, UpFront = CenterUp;
    FVector PosRear = CenterPos, TanRear = CenterTan, UpRear = CenterUp;
    const bool bHasFront = RailTracks->SampleTrackOffset(
        ActiveRailTrackId, TrainTrackDistanceCm, FrontAxleX * TrainRailDirectionSign,
        PosFront, TanFront, UpFront);
    const bool bHasRear = RailTracks->SampleTrackOffset(
        ActiveRailTrackId, TrainTrackDistanceCm, RearAxleX * TrainRailDirectionSign,
        PosRear, TanRear, UpRear);

    FVector ChordForward = (bHasFront && bHasRear)
        ? (PosFront - PosRear).GetSafeNormal()
        : (CenterTan * TrainRailDirectionSign).GetSafeNormal();
    if (ChordForward.IsNearlyZero())
    {
        ChordForward = (CenterTan * TrainRailDirectionSign).GetSafeNormal();
    }
    if (ChordForward.IsNearlyZero())
    {
        ChordForward = FVector::ForwardVector;
    }

    FVector BodyUp = (bHasFront && bHasRear) ? (UpFront + UpRear).GetSafeNormal() : CenterUp;
    if (BodyUp.IsNearlyZero()) BodyUp = FVector::UpVector;
    FVector BodyRight = FVector::CrossProduct(BodyUp, ChordForward).GetSafeNormal();
    if (BodyRight.IsNearlyZero()) BodyRight = FVector::RightVector;
    BodyUp = FVector::CrossProduct(ChordForward, BodyRight).GetSafeNormal();

    const FMatrix BodyBasis(ChordForward, BodyRight, BodyUp, FVector::ZeroVector);
    const FQuat BodyQuat = BodyBasis.ToQuat().GetNormalized();

    FVector RailOrigin = CenterPos;
    if (bHasFront && bHasRear)
    {
        const float Span = FMath::Max(FrontAxleX - RearAxleX, 1.0f);
        const float OriginAlpha = FMath::Clamp(-RearAxleX / Span, 0.0f, 1.0f);
        RailOrigin = FMath::Lerp(PosRear, PosFront, OriginAlpha);
    }

    const FVector TargetLocation = RailOrigin + BodyUp * (-WheelBottomLocalZ + TrainRailHeightOffset);
    SetActorLocationAndRotation(TargetLocation, BodyQuat.Rotator(), false, nullptr, ETeleportType::None);

    // Compute front & rear bogie swivel yaw relative to the train body chord
    const FVector LocalFrontTan = BodyQuat.UnrotateVector(TanFront * TrainRailDirectionSign);
    const FVector LocalRearTan = BodyQuat.UnrotateVector(TanRear * TrainRailDirectionSign);
    TrainFrontBogieYawDeg = FMath::Clamp(
        FMath::RadiansToDegrees(FMath::Atan2(LocalFrontTan.Y, FMath::Max(LocalFrontTan.X, 0.01))),
        -25.0f, 25.0f);
    TrainRearBogieYawDeg = FMath::Clamp(
        FMath::RadiansToDegrees(FMath::Atan2(LocalRearTan.Y, FMath::Max(LocalRearTan.X, 0.01))),
        -25.0f, 25.0f);
}

void AVehiclePawn::UpdateTrainWheelVisuals(float DeltaSeconds)
{
    UInstancedEntitySubsystem* InstancedEntities = UInstancedEntitySubsystem::Get(this);
    if (!InstancedEntities || InstancedRenderRegistrationId == INDEX_NONE)
    {
        return;
    }

    WheelSpinDegrees.SetNum(WheelOffsets.Num());
    float MinX = FLT_MAX, MaxX = -FLT_MAX;
    for (const FVector& Offset : WheelOffsets)
    {
        MinX = FMath::Min(MinX, static_cast<float>(Offset.X));
        MaxX = FMath::Max(MaxX, static_cast<float>(Offset.X));
    }
    const float MidX = WheelOffsets.IsEmpty() ? 0.0f : 0.5f * (MinX + MaxX);
    const float AuthoredSpinSign = WheelSpinDirection > 0.0f ? 1.0f : -1.0f;

    for (int32 WheelIndex = 0;
         WheelIndex < LoadedWheelRenderPartIndices.Num() && WheelIndex < WheelOffsets.Num();
         ++WheelIndex)
    {
        const float SafeWheelRadius = FMath::Max(5.0f, GetEffectiveWheelRadius(WheelIndex));
        const FVector BaseScale = LoadedWheelBaseScales.IsValidIndex(WheelIndex)
            ? LoadedWheelBaseScales[WheelIndex] : FVector::OneVector;
        const float MirrorSign = (BaseScale.X * BaseScale.Y * BaseScale.Z) < 0.0f ? -1.0f : 1.0f;

        WheelSpinDegrees[WheelIndex] = FMath::UnwindDegrees(
            WheelSpinDegrees[WheelIndex]
            + FMath::RadiansToDegrees((TrainSpeedCmPerSec / SafeWheelRadius) * DeltaSeconds)
                * AuthoredSpinSign * MirrorSign);

        const float BogieYaw = (WheelOffsets[WheelIndex].X >= MidX)
            ? TrainFrontBogieYawDeg : TrainRearBogieYawDeg;
        const FRotator RelativeRot(WheelSpinDegrees[WheelIndex], BogieYaw, 0.0f);

        const FQuat BaseRotation = LoadedWheelBaseRotations.IsValidIndex(WheelIndex)
            ? LoadedWheelBaseRotations[WheelIndex] : FQuat::Identity;
        const FVector MeshCenterOffset = LoadedWheelVisualCenterOffsets.IsValidIndex(WheelIndex)
            ? LoadedWheelVisualCenterOffsets[WheelIndex] : FVector::ZeroVector;
        const float TargetSpring = GetTargetWheelSpringLength(WheelIndex);
        const FVector LocalWheelCenter = WheelOffsets[WheelIndex] - FVector(0.0, 0.0, TargetSpring);

        const FQuat VisualRotation = (RelativeRot.Quaternion() * BaseRotation).GetNormalized();
        const FVector RelativeLocation = LocalWheelCenter - VisualRotation.RotateVector(MeshCenterOffset * BaseScale);
        const FTransform WheelLocalTransform(VisualRotation, RelativeLocation, BaseScale);

        InstancedEntities->UpdateEntityPartLocalTransform(
            InstancedRenderRegistrationId,
            LoadedWheelRenderPartIndices[WheelIndex],
            WheelLocalTransform);
    }
}

bool AVehiclePawn::IsAutonomousDriving() const
{
    if (const UWorld* World = GetWorld())
    {
        if (const UV3DAINavigationSubsystem* NavSys = World->GetSubsystem<UV3DAINavigationSubsystem>())
        {
            return NavSys->IsActorNavigating(this);
        }
    }
    return false;
}
