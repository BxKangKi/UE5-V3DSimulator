// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file CharacterController.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Character/CharacterController.h"
#include "Weapon/WeaponActor.h"
#include "Animation/MorphTarget.h"
#include "Character/CharacterAnimInstance.h"
#include "Animation/AnimSequence.h"
#include "System/WorldSurfaceSubsystem.h"
#include "Character/CharacterControllerMovementComponent.h"
#include "Character/CharacterComponent.h"
#include "Character/CharacterFunctionLibrary.h"
#include "Character/PlayerCharacterController.h"
#include "GameFramework/SpringArmComponent.h"
#include "System/GameManagerSubSystem.h"
#include "System/V3DSimulatorGameInstance.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/GameUpdateSubSystem.h"
#include "System/SafeFileIO.h"
#include "System/SimulatorFileServices.h"
#include "Components/CapsuleComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Camera/CameraComponent.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "AI/Navigation/NavigationTypes.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "NiagaraFunctionLibrary.h"
#include "Character/CharacterLoadAsyncAction.h"
#include "World/WaterActor.h"
#include "World/WaterQuerySubsystem.h"
#include "World/BuoyancyComponent.h"
#include "World/WorldData.h"
#include "World/PlayerData.h"
#include "World/WorldEnvironmentSubsystem.h"
#include "Components/AudioComponent.h"
#include "System/MacroLibrary.h"
#include "Components/PrimitiveComponent.h"
#include "Animation/Skeleton.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "WorldCollision.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "System/V3DRuntimeSafety.h"

namespace CharacterControllerTuning
{
    static const FVector MeshDefaultRelativeLocation(0.0f, 0.0f, -90.0f);
    static const FRotator MeshDefaultRelativeRotation(0.0f, 270.0f, 0.0f);

    constexpr float DefaultThirdPersonArmLength = 350.0f;
    constexpr float WaterLevelChangeToleranceCm = 1.0f;

    constexpr float DefaultCharacterMassKg = 80.0f;
    constexpr float MinCharacterMassKg = 1.0f;
    constexpr float MaxCharacterMassKg = 10000.0f;
    constexpr float DefaultPushTractionCoefficient = 0.30f;
    constexpr float MaxPushTractionCoefficient = 2.0f;
    constexpr float DefaultCharacterStrength = 1.0f;
    constexpr float MaxCharacterStrength = 100.0f;
    constexpr float DefaultGravityAccelerationCm = 980.0f;
    constexpr float InitialPushMomentumTransferRatio = 0.01f;
    constexpr float PushForcePointZOffsetFactor = -0.75f;
    constexpr float PhysicsInteractionRefreshIntervalSeconds = 0.25f;

    constexpr float MinPhysicsObjectImpactSpeed = 90.0f;
    constexpr float PhysicsObjectImpactVelocityScale = 0.65f;
    constexpr float MaxPhysicsObjectImpactVelocityChange = 1400.0f;
    constexpr float PhysicsObjectImpactUpwardRatio = 0.10f;
    constexpr float MaxPhysicsObjectImpactUpwardVelocity = 220.0f;
    constexpr float PhysicsObjectImpactCooldownSeconds = 0.08f;
}

ACharacterController::ACharacterController(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer.SetDefaultSubobjectClass<UCharacterControllerMovementComponent>(ACharacter::CharacterMovementComponentName))
{
    PrimaryActorTick.bCanEverTick = false;
    // 1. Create gameplay components.
    Component = CreateDefaultSubobject<UCharacterComponent>(TEXT("CharacterComponent"));
    // Camera setup.
    SpringArm = CreateDefaultSubobject<USpringArmComponent>(TEXT("SpringArm"));
    SpringArm->SetupAttachment(RootComponent);
    SpringArm->SetUsingAbsoluteRotation(true);
    SpringArm->bUsePawnControlRotation = true;
    SpringArm->bInheritPitch = false;
    SpringArm->bInheritYaw = false;
    SpringArm->bInheritRoll = false;
    // Tick SpringArm in TG_PostPhysics after CharacterMovementComponent, PlayerController, and physics
    // so capsule movement stays phase-locked with zero positional jitter while camera rotation lags smoothly.
    SpringArm->PrimaryComponentTick.TickGroup = TG_PostPhysics;
    SpringArm->bEnableCameraLag = false;
    SpringArm->bUseCameraLagSubstepping = true;
    SpringArm->CameraLagMaxTimeStep = 1.0f / 120.0f;
    SpringArm->CameraLagMaxDistance = 0.0f;
    // Keep camera rotation lag disabled so fast mouse spins track ControlRotation 1:1
    // without USpringArmComponent's RInterpTo shortest-path +/-180 deg stall/reversal.
    SpringArm->bEnableCameraRotationLag = false;
    FollowCamera = CreateDefaultSubobject<UCameraComponent>(TEXT("FollowCamera"));
    FollowCamera->SetupAttachment(SpringArm);
    FollowCamera->bUsePawnControlRotation = false;

    // Match the movement defaults authored in the original BP_CharacterController.
    // Keeping these native defaults aligned with the Blueprint makes dynamically created
    // characters behave the same even when a Blueprint subclass does not override them.
    bUseControllerRotationYaw = false;

    if (UCapsuleComponent* Capsule = GetCapsuleComponent())
    {
        Capsule->InitCapsuleSize(35.0f, 90.0f);
    }

    // ACharacter's crouch callbacks restore offsets from the class default mesh.
    // Establish the same frame used by runtime loading/recovery before BeginPlay,
    // animation initialization, or network smoothing caches those defaults.
    if (USkeletalMeshComponent* MeshComponent = GetMesh())
    {
        MeshComponent->SetRenderCustomDepth(true);
        MeshComponent->SetRelativeLocationAndRotation(
            CharacterControllerTuning::MeshDefaultRelativeLocation,
            CharacterControllerTuning::MeshDefaultRelativeRotation);
    }

    if (UCharacterMovementComponent* MovementDefaults = GetCharacterMovement())
    {
        MovementDefaults->GravityScale = 1.75f;
        MovementDefaults->JumpZVelocity = 700.0f;
        MovementDefaults->SetWalkableFloorAngle(35.0f);
        MovementDefaults->MaxWalkSpeed = 200.0f;
        MovementDefaults->MaxWalkSpeedCrouched = 100.0f;
        MovementDefaults->MaxAcceleration = 1000.0f;
        MovementDefaults->MinAnalogWalkSpeed = 20.0f;
        MovementDefaults->BrakingFrictionFactor = 1.0f;
        MovementDefaults->BrakingFriction = 0.01f;
        MovementDefaults->BrakingDecelerationWalking = 1000.0f;
        MovementDefaults->BrakingDecelerationFalling = 2.0f;
        MovementDefaults->BrakingDecelerationSwimming = 200.0f;
        MovementDefaults->BrakingDecelerationFlying = 10000.0f;
        MovementDefaults->AirControl = 0.35f;
        MovementDefaults->FallingLateralFriction = 0.02f;
        MovementDefaults->PerchRadiusThreshold = 15.0f;
        MovementDefaults->RotationRate = FRotator(0.0f, 500.0f, 0.0f);
        MovementDefaults->bOrientRotationToMovement = true;
        MovementDefaults->bUseControllerDesiredRotation = false;
        if (FNavMovementProperties* NavMovementProps = MovementDefaults->GetNavMovementProperties())
        {
            NavMovementProps->bUseAccelerationForPaths = true;
            NavMovementProps->bUseFixedBrakingDistanceForPaths = true;
            NavMovementProps->FixedPathBrakingDistance = 200.0f;
        }

        FNavAgentProperties& NavAgentProps = MovementDefaults->GetNavAgentPropertiesRef();
        NavAgentProps.bCanCrouch = true;
        NavAgentProps.bCanFly = true;
        // Swimming is selected by UWaterQuerySubsystem rather than PhysicsVolume, but
        // keep the engine capability bit enabled so no CharacterMovement workflow can
        // reject MOVE_Swimming on capability grounds.
        NavAgentProps.bCanSwim = true;
    }

    SkeletalMeshBuoyancyComponent = CreateDefaultSubobject<UBuoyancyComponent>(TEXT("SkeletalMeshBuoyancy"));
    if (SkeletalMeshBuoyancyComponent)
    {
        if (USkeletalMeshComponent* MeshComponent = GetMesh())
        {
            SkeletalMeshBuoyancyComponent->SetTargetComponentName(MeshComponent->GetFName());
        }

        FBuoyancyPhysicsSettings CharacterBuoyancyPhysics;
        CharacterBuoyancyPhysics.BuoyancyAccelerationScale = 0.70f;
        CharacterBuoyancyPhysics.WaterLinearDragCoefficient = 2.35f;
        CharacterBuoyancyPhysics.WaterQuadraticDragCoefficient = 0.00175f;
        CharacterBuoyancyPhysics.LinearWaterDamping = 3.25f;
        CharacterBuoyancyPhysics.AngularWaterDamping = 4.10f;
        CharacterBuoyancyPhysics.MaxDragForcePerPoint = 135000.0f;
        CharacterBuoyancyPhysics.HighSpeedDragStartSpeed = 480.0f;
        CharacterBuoyancyPhysics.HighSpeedDragFullSpeed = 2200.0f;
        CharacterBuoyancyPhysics.HighSpeedDragMultiplier = 3.35f;
        CharacterBuoyancyPhysics.MaxImpulseVelocityChangePerStep = 185.0f;
        CharacterBuoyancyPhysics.bClampLinearVelocity = true;
        CharacterBuoyancyPhysics.MaxLinearSpeed = 950.0f;
        CharacterBuoyancyPhysics.SurfaceEntryDragAlphaPower = 0.82f;
        CharacterBuoyancyPhysics.WaterDragMultiplier = 3.25f;
        CharacterBuoyancyPhysics.WaterDragMultiplierMinSubmergedAlpha = 0.03f;
        CharacterBuoyancyPhysics.DownwardWaterDragMultiplier = 3.90f;
        CharacterBuoyancyPhysics.bLimitDownwardSinkSpeed = true;
        CharacterBuoyancyPhysics.MaxDownwardSinkSpeed = 75.0f;
        CharacterBuoyancyPhysics.SinkSpeedSoftClampInterpSpeed = 8.5f;
        CharacterBuoyancyPhysics.SinkSpeedClampMinSubmergedAlpha = 0.18f;
        CharacterBuoyancyPhysics.bClampAngularVelocity = true;
        CharacterBuoyancyPhysics.MaxAngularSpeed = 4.8f;
        SkeletalMeshBuoyancyComponent->SetCommonPhysicsSettings(CharacterBuoyancyPhysics);

        FSkeletalBuoyancySettings SkeletalBuoyancySettings = SkeletalMeshBuoyancyComponent->GetSkeletalMeshSettings();
        for (FSkeletalBuoyancyBoneRule& Rule : SkeletalBuoyancySettings.BoneRules)
        {
            if (Rule.RuleName == FName(TEXT("DistalLimbs")))
            {
                Rule.PhysicsSettings = CharacterBuoyancyPhysics;
                Rule.PhysicsSettings.BuoyancyAccelerationScale *= 0.78f;
                Rule.PhysicsSettings.WaterLinearDragCoefficient *= 0.95f;
                Rule.PhysicsSettings.WaterQuadraticDragCoefficient *= 0.95f;
                Rule.PhysicsSettings.WaterDragMultiplier *= 0.90f;
                Rule.PhysicsSettings.LinearWaterDamping = 2.85f;
                Rule.PhysicsSettings.AngularWaterDamping = 3.80f;
                Rule.PhysicsSettings.MaxImpulseVelocityChangePerStep = 165.0f;
                Rule.PhysicsSettings.bClampLinearVelocity = true;
                Rule.PhysicsSettings.MaxLinearSpeed = 1050.0f;
                Rule.PhysicsSettings.DownwardWaterDragMultiplier = 3.20f;
                Rule.PhysicsSettings.MaxDownwardSinkSpeed = 95.0f;
                Rule.PhysicsSettings.SinkSpeedSoftClampInterpSpeed = 7.0f;
                Rule.PhysicsSettings.bClampAngularVelocity = true;
                Rule.PhysicsSettings.MaxAngularSpeed = 6.0f;
            }
        }
        SkeletalMeshBuoyancyComponent->SetSkeletalMeshSettings(SkeletalBuoyancySettings);
    }

    if (UCapsuleComponent* Capsule = GetCapsuleComponent())
    {
        Capsule->SetNotifyRigidBodyCollision(true);
        Capsule->SetGenerateOverlapEvents(true);
    }
}

void ACharacterController::BeginPlay()
{
    const FScopedSimulatorLoadCheckpoint Checkpoint(TEXT("Character.BeginPlay: ") + GetName());
    Super::BeginPlay();
    if (IsValid(SpringArm))
    {
        SpringArm->SetUsingAbsoluteRotation(true);
        SpringArm->bInheritPitch = false;
        SpringArm->bInheritYaw = false;
        SpringArm->bInheritRoll = false;
        SpringArm->PrimaryComponentTick.TickGroup = TG_PostPhysics;
        if (UCharacterMovementComponent* MoveComp = GetCharacterMovement())
        {
            SpringArm->AddTickPrerequisiteComponent(MoveComp);
        }
        SpringArm->bEnableCameraLag = false;
        SpringArm->bUseCameraLagSubstepping = true;
        SpringArm->CameraLagMaxTimeStep = 1.0f / 120.0f;
        SpringArm->CameraLagMaxDistance = 0.0f;
        SpringArm->bEnableCameraRotationLag = false;
    }
    if (USkeletalMeshComponent* SkelMesh = GetMesh())
    {
        SkelMesh->SetReceivesDecals(false);
    }
    if (UWaterQuerySubsystem* WaterQuery = UWaterQuerySubsystem::Get(this))
    {
        WaterQuery->RegisterWaterInteractActor(this);
    }
    if (UV3DSimulatorAssetRegistry* Registry = UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this))
    {
        // These authored pawn defaults can also load before GameMode's BeginPlay. Record each
        // boundary separately so a package/AnimBP stall is visible without the editor's log UI.
        const auto LoadDefault = [](const auto& Reference)
        {
            const FScopedSimulatorLoadCheckpoint AssetCheckpoint(
                TEXT("Character.DefaultAsset: ") + Reference.ToSoftObjectPath().ToString());
            return Reference.IsNull() ? nullptr : Reference.LoadSynchronous();
        };
        DefaultPhysicsAsset = LoadDefault(Registry->DefaultCharacterPhysicsAsset);
        DefaultSkeleton = LoadDefault(Registry->DefaultCharacterSkeleton);
        DefaultSkeletalMesh = LoadDefault(Registry->DefaultCharacterSkeletalMesh);

        UClass* ResolvedAnimClass = LoadDefault(Registry->DefaultCharacterAnimInstanceClass);
        DefaultAnimInstanceClass = FV3DRuntimeSafety::IsInstantiableClass(ResolvedAnimClass, UAnimInstance::StaticClass())
            ? ResolvedAnimClass : UCharacterAnimInstance::StaticClass();
    }
    if (!DefaultAnimInstanceClass)
    {
        DefaultAnimInstanceClass = UCharacterAnimInstance::StaticClass();
    }

    // The central registry is the authoritative default presentation. Apply it once before any
    // asynchronous glTF character swap so PrepareForMeshReload captures the configured AnimBP.
    if (USkeletalMeshComponent* MeshComp = GetMesh())
    {
        if (IsValid(DefaultSkeletalMesh) && MeshComp->GetSkinnedAsset() != DefaultSkeletalMesh.Get())
        {
            MeshComp->SetSkinnedAssetAndUpdate(DefaultSkeletalMesh, true);
            if (auto* Surfaces = UWorldSurfaceSubsystem::Get(this))
            {
                Surfaces->ApplyToMesh(MeshComp);
                Surfaces->ApplyToPrimitive(GetCapsuleComponent());
            }
        }
        if (IsValid(DefaultPhysicsAsset) && MeshComp->GetPhysicsAsset() != DefaultPhysicsAsset.Get())
        {
            MeshComp->SetPhysicsAsset(DefaultPhysicsAsset, true);
        }
        if (DefaultAnimInstanceClass)
        {
            MeshComp->SetAnimationMode(EAnimationMode::AnimationBlueprint);
            MeshComp->SetAnimInstanceClass(DefaultAnimInstanceClass);
        }

        // Default characters need the same secondary-body activation as runtime glTF characters.
        // Otherwise hair physics is only enabled after OnLoadCompleted() and the startup mesh stays rigid.
        UCharacterFunctionLibrary::DisableRagdollPhysicsButKeepSecondary(*MeshComp);
    }
    bIsLoaded = false;
    SavedThirdPersonArmLength = SpringArm->TargetArmLength > 1.0f ? SpringArm->TargetArmLength : CharacterControllerTuning::DefaultThirdPersonArmLength;
    SavedThirdPersonSocketOffset = SpringArm->SocketOffset;
    // Initialize Component
    SubSystem = UGameManagerSubSystem::GetSubSystem(this);
    Movement = GetCharacterMovement();
    RefreshMassAwarePhysicsInteraction(true);
    if (UCapsuleComponent* Capsule = GetCapsuleComponent())
    {
        Capsule->SetNotifyRigidBodyCollision(true);
        Capsule->OnComponentHit.RemoveDynamic(this, &ACharacterController::HandleCapsulePhysicsHit);
        Capsule->OnComponentHit.AddDynamic(this, &ACharacterController::HandleCapsulePhysicsHit);
    }
    // Initialize a usable stable water reference for the currently installed default mesh as well.
    // If a runtime glTF load starts before the deferred sample executes, Load() invalidates this
    // request and the final runtime mesh completion schedules a fresh sample. This prevents a
    // default/no-load character from being permanently rejected by ShouldUseDirectWaterState().
    if (IsValid(Component.Get()))
    {
        Component->RequestWaterReferenceRefreshForCurrentMesh();
    }

    // PlayerCharacterController::OnPossess performs primary-player registration. BeginPlay can run
    // before possession, when this Pawn cannot yet be distinguished from remote or secondary Pawns.
    Activate(false);

    if (UGameUpdateSubSystem* GameUpdate = UGameUpdateSubSystem::Get(this))
    {
        GameUpdateTickHandle = GameUpdate->RegisterUpdate(
            this,
            [WeakThis = TWeakObjectPtr<ACharacterController>(this)](const float DeltaSeconds)
            {
                if (ACharacterController* StrongThis = WeakThis.Get())
                {
                    StrongThis->UpdateFromGameUpdate(DeltaSeconds);
                }
            },
            0);
    }

}

void ACharacterController::Load(const FString &Path)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("ACharacterController::Load must run on the game thread")))
    {
        TWeakObjectPtr<ACharacterController> WeakThis(this);
        const FString DeferredPath = Path;
        FSafeFileIO::DispatchTrackedGameThread([WeakThis, DeferredPath]()
        {
            if (ACharacterController* StrongThis = WeakThis.Get())
            {
                StrongThis->Load(DeferredPath);
            }
        });
        return;
    }

    if (Path.IsEmpty())
    {
        UE_LOG(LogTemp, Warning, TEXT("Character load ignored because the GLB path is empty."));
        bLastMeshLoadSucceeded = false;
        LoadProgress = 1.0f;
        bIsLoaded = true;
        return;
    }

    bIsLoaded = false;
    bLastMeshLoadSucceeded = false;
    LoadProgress = 0.0f;

    if (IsValid(ActiveLoadAction.Get()))
    {
        // glTFRuntime cannot be force-stopped once mesh construction/finalization is in flight.
        // Keep only the latest requested path and start it after the cancelled action reports that
        // its callback has drained. This guarantees at most one character build at a time.
        QueuedCharacterPath = Path;
        ActiveLoadAction->CancelAndRelease();
        return;
    }

    QueuedCharacterPath.Reset();

    // Snapshot full pre-load state (position, movement mode, velocity, underwater/water level, crouch)
    // when switching characters so position never shifts before loading finishes and underwater state
    // transfers seamlessly to the newly loaded character.
    const bool bIsCharacterSwitch = bHasCompletedInitialLoad && !PendingSwitchState.bValid;
    if (bIsCharacterSwitch)
    {
        PendingSwitchState.bValid = true;
        PendingSwitchState.ActorLocation = GetActorLocation();
        PendingSwitchState.ActorRotation = GetActorRotation();
        PendingSwitchState.Velocity = IsValid(Movement) ? Movement->Velocity : FVector::ZeroVector;
        PendingSwitchState.MovementMode = IsValid(Movement) ? Movement->MovementMode.GetValue() : MOVE_Walking;
        PendingSwitchState.CustomMovementMode = IsValid(Movement) ? Movement->CustomMovementMode : 0;
        PendingSwitchState.CharacterStateBit = CharacterStateBit;
        PendingSwitchState.WaterLevel = WaterLevel;
        PendingSwitchState.bWaterStateFromOverlap = bWaterStateFromOverlap;
        PendingSwitchState.bIsCrouched = bIsCrouched;
    }

    if (IsValid(Component.Get()))
    {
        if (PendingSwitchState.bValid)
        {
            Component->PreserveWaterReferenceDuringMeshLoad();
            Component->SetStreamingMovementSuspended(true);
        }
        else
        {
            Component->InvalidateWaterReferenceForPendingMeshLoad();
        }
    }
    if (PendingSwitchState.bValid && IsValid(Movement))
    {
        Movement->StopMovementImmediately();
    }

    // Only one generated character is kept resident. Detach the old runtime mesh before
    // the next GLB is parsed, then keep the default character animated during the async load.
    ReleaseRuntimeCharacterResources(true);

    UCharacterLoadAsyncAction *LoadAction = UCharacterLoadAsyncAction::LoadCharacterAsync(this, this, Path);
    if (LoadAction)
    {
        ActiveLoadAction = LoadAction;
        LoadAction->OnCompleted.AddDynamic(this, &ACharacterController::OnLoadCompleted);
        LoadAction->OnProgress.AddDynamic(this, &ACharacterController::OnLoadProgress);
        LoadAction->Activate();
    }
    else
    {
        if (PendingSwitchState.bValid)
        {
            const FPendingCharacterSwitchState Saved = PendingSwitchState;
            PendingSwitchState = FPendingCharacterSwitchState();
            SetActorLocationAndRotation(Saved.ActorLocation, Saved.ActorRotation, false, nullptr, ETeleportType::TeleportPhysics);
            CharacterStateBit = Saved.CharacterStateBit;
            WaterLevel = Saved.WaterLevel;
            bWaterStateFromOverlap = Saved.bWaterStateFromOverlap;
            if (IsValid(Component.Get()))
            {
                Component->SetStreamingMovementSuspended(false);
            }
            if (IsValid(Movement))
            {
                Movement->SetMovementMode(Saved.MovementMode, Saved.CustomMovementMode);
                Movement->Velocity = Saved.Velocity;
            }
        }
        LoadProgress = 1.0f;
        bLastMeshLoadSucceeded = false;
        bIsLoaded = true;
    }
}

void ACharacterController::CancelCharacterLoad(bool bRestoreDefaultMesh)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("ACharacterController::CancelCharacterLoad must run on the game thread")))
    {
        TWeakObjectPtr<ACharacterController> WeakThis(this);
        FSafeFileIO::DispatchTrackedGameThread([WeakThis, bRestoreDefaultMesh]()
        {
            if (ACharacterController* StrongThis = WeakThis.Get())
            {
                StrongThis->CancelCharacterLoad(bRestoreDefaultMesh);
            }
        });
        return;
    }

    QueuedCharacterPath.Reset();
    if (IsValid(ActiveLoadAction.Get()))
    {
        ActiveLoadAction->CancelAndRelease();
    }

    ReleaseRuntimeCharacterResources(bRestoreDefaultMesh);
    bLastMeshLoadSucceeded = false;
    LoadProgress = 1.0f;
    bIsLoaded = true;
}

void ACharacterController::HandleCharacterLoadActionReleased(
    UCharacterLoadAsyncAction* ReleasedAction)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("Character load release notification must run on the game thread")))
    {
        return;
    }

    if (ActiveLoadAction.Get() != ReleasedAction)
    {
        return;
    }

    ActiveLoadAction = nullptr;
    if (QueuedCharacterPath.IsEmpty() || IsActorBeingDestroyed())
    {
        QueuedCharacterPath.Reset();
        return;
    }

    FString NextPath = MoveTemp(QueuedCharacterPath);
    QueuedCharacterPath.Reset();
    Load(NextPath);
}

bool ACharacterController::CommitRuntimeCharacterResources(
    USkeletalMesh* SkeletalMesh,
    UPhysicsAsset* PhysicsAsset,
    USkeleton* InRuntimeSkeleton, const TMap<FName, TObjectPtr<UAnimSequence>>& Animations)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("CommitRuntimeCharacterResources must run on the game thread")))
    {
        return false;
    }

    USkeletalMeshComponent* MeshComp = GetMesh();
    if (!IsValid(MeshComp) || !IsValid(SkeletalMesh) || SkeletalMesh->GetRefSkeleton().GetNum() <= 0)
    {
        return false;
    }

    PrepareForMeshReload();

    MeshComp->SetAllBodiesSimulatePhysics(false);
    MeshComp->SetSimulatePhysics(false);
    MeshComp->PutAllRigidBodiesToSleep();

    // Clear placeholder component overrides before assigning imported material slots.
    // Component overrides survive SetSkinnedAssetAndUpdate(), so leaving it in place masks the
    // texture-bearing MIDs reconstructed for the runtime glTF mesh and makes the whole character
    // render with the plain/default material. The generated mesh already owns its correct MIDs.
    MeshComp->EmptyOverrideMaterials();
    MeshComp->SetSkinnedAssetAndUpdate(SkeletalMesh, true);
    if (auto* Surfaces = UWorldSurfaceSubsystem::Get(this))
    {
        Surfaces->ApplyToMesh(MeshComp);
        Surfaces->ApplyToPrimitive(GetCapsuleComponent());
    }

    UPhysicsAsset* PhysicsToUse = IsValid(PhysicsAsset) ? PhysicsAsset : DefaultPhysicsAsset.Get();
    if (IsValid(PhysicsToUse))
    {
        MeshComp->SetPhysicsAsset(PhysicsToUse, true);
    }

    MeshComp->SetCollisionProfileName(TEXT("CharacterMesh"));
    MeshComp->SetGenerateOverlapEvents(false);

    RuntimeModelAnimations = Animations;
    RuntimeSkeletalMesh = SkeletalMesh;
    RuntimePhysicsAsset = IsValid(PhysicsAsset) ? PhysicsAsset : nullptr;
    RuntimeSkeleton = IsValid(SkeletalMesh->GetSkeleton())
        ? SkeletalMesh->GetSkeleton()
        : InRuntimeSkeleton;

    // OnLoadCompleted restores animation/physics exactly once after the async action broadcasts
    // completion. Keeping the swap itself minimal reduces the game-thread spike.
    return true;
}

void ACharacterController::ReleaseRuntimeCharacterResources(bool bRestoreDefaultMesh)
{
    if (!ensureMsgf(IsInGameThread(), TEXT("ReleaseRuntimeCharacterResources must run on the game thread")))
    {
        return;
    }
    RuntimeModelAnimations.Reset();

    USkeletalMeshComponent* MeshComp = GetMesh();
    if (!IsValid(MeshComp))
    {
        RuntimeSkeletalMesh = nullptr;
        RuntimePhysicsAsset = nullptr;
        RuntimeSkeleton = nullptr;
        return;
    }

    const bool bHasRuntimeResources =
        IsValid(RuntimeSkeletalMesh) || IsValid(RuntimePhysicsAsset) || IsValid(RuntimeSkeleton);
    const bool bDefaultMeshAlreadyInstalled =
        !IsValid(DefaultSkeletalMesh) ||
        MeshComp->GetSkinnedAsset() == DefaultSkeletalMesh.Get();
    const bool bDefaultPhysicsAlreadyInstalled =
        !IsValid(DefaultPhysicsAsset) ||
        MeshComp->GetPhysicsAsset() == DefaultPhysicsAsset.Get();

    // Initial world entry normally starts on the directly assigned default character. Avoid an
    // unnecessary animation reset and physics-state recreation when there is nothing to release.
    if (!bHasRuntimeResources && bDefaultMeshAlreadyInstalled && bDefaultPhysicsAlreadyInstalled)
    {
        return;
    }

    PrepareForMeshReload();

    USkeletalMesh* OldRuntimeMesh = RuntimeSkeletalMesh.Get();
    UPhysicsAsset* OldRuntimePhysics = RuntimePhysicsAsset.Get();
    USkeleton* OldRuntimeSkeleton = RuntimeSkeleton.Get();

    MeshComp->SetAllBodiesSimulatePhysics(false);
    MeshComp->SetSimulatePhysics(false);
    MeshComp->PutAllRigidBodiesToSleep();

    // Never install a null skinned asset while an AnimBP/ControlRig may still own worker tasks.
    // The directly assigned default mesh is the stable placeholder during the next async load.
    if (IsValid(DefaultSkeletalMesh))
    {
        MeshComp->EmptyOverrideMaterials();
        MeshComp->SetSkinnedAssetAndUpdate(DefaultSkeletalMesh, true);
        if (auto* Surfaces = UWorldSurfaceSubsystem::Get(this))
        {
            Surfaces->ApplyToMesh(MeshComp);
            Surfaces->ApplyToPrimitive(GetCapsuleComponent());
        }
    }
    if (IsValid(DefaultPhysicsAsset))
    {
        MeshComp->SetPhysicsAsset(DefaultPhysicsAsset, true);
    }
    RuntimeSkeletalMesh = nullptr;
    RuntimePhysicsAsset = nullptr;
    RuntimeSkeleton = nullptr;

    auto ReleaseTransientObject = [](UObject* Object)
    {
        if (IsValid(Object) && !Object->IsAsset())
        {
            Object->ClearFlags(RF_Public | RF_Standalone);
            Object->SetFlags(RF_Transient);
        }
    };
    ReleaseTransientObject(OldRuntimePhysics);
    ReleaseTransientObject(OldRuntimeSkeleton);
    ReleaseTransientObject(OldRuntimeMesh);

    // Do not call CollectGarbage here. Once references are detached, Unreal's normal incremental
    // GC can reclaim the old mesh/material/texture graph without a character-switch hitch.
    if (bRestoreDefaultMesh)
    {
        RestoreAfterMeshReload();
    }
}

void ACharacterController::OnLoadProgress(float Progress)
{
    ensureMsgf(IsInGameThread(), TEXT("Character load progress must be delivered on the game thread"));
    LoadProgress = FMath::Max(LoadProgress, FMath::Clamp(Progress, 0.0f, 1.0f));
}

void ACharacterController::OnLoadCompleted(bool Result)
{
    ensureMsgf(IsInGameThread(), TEXT("Character load completion must be delivered on the game thread"));
    bLastMeshLoadSucceeded = Result;

    if (!Result)
    {
        // The old runtime character was intentionally released before loading. Keep the directly
        // assigned default mesh as the stable fallback rather than attempting to retain every GLB.
        if (USkeletalMeshComponent* MeshComp = GetMesh())
        {
            if (IsValid(DefaultSkeletalMesh) &&
                MeshComp->GetSkinnedAsset() != DefaultSkeletalMesh.Get())
            {
                MeshComp->EmptyOverrideMaterials();
                MeshComp->SetSkinnedAssetAndUpdate(DefaultSkeletalMesh, true);
                if (auto* Surfaces = UWorldSurfaceSubsystem::Get(this))
                {
                    Surfaces->ApplyToMesh(MeshComp);
                    Surfaces->ApplyToPrimitive(GetCapsuleComponent());
                }
            }
            if (IsValid(DefaultPhysicsAsset))
            {
                MeshComp->SetPhysicsAsset(DefaultPhysicsAsset, true);
            }
        }
        UE_LOG(LogTemp, Warning, TEXT("Character glTF load failed. The default character remains active."));
    }

    RestoreAfterMeshReload();
    if (USkeletalMeshComponent* MeshComp = GetMesh())
    {
        MeshComp->SetRenderCustomDepth(true);
        if (auto* Animation = Cast<UCharacterAnimInstance>(MeshComp->GetAnimInstance()))
            Animation->InstallModelAnimations(RuntimeModelAnimations);
    }

    if (Result)
    {
        if (USkeletalMeshComponent* MeshComp = GetMesh())
        {
            UCharacterFunctionLibrary::BlendRagdoll(*MeshComp, 0.0f);
        }
    }

    const bool bRestoringSwitchState = PendingSwitchState.bValid;
    if (bRestoringSwitchState)
    {
        const FPendingCharacterSwitchState Saved = PendingSwitchState;
        PendingSwitchState = FPendingCharacterSwitchState();

        SetActorLocationAndRotation(Saved.ActorLocation, Saved.ActorRotation, false, nullptr, ETeleportType::TeleportPhysics);
        CharacterStateBit = Saved.CharacterStateBit;
        WaterLevel = Saved.WaterLevel;
        bWaterStateFromOverlap = Saved.bWaterStateFromOverlap;

        if (IsValid(Component.Get()))
        {
            Component->RequestWaterReferenceRefreshForCurrentMesh(true);
            Component->SetStreamingMovementSuspended(false);
        }
        if (IsValid(Movement))
        {
            Movement->SetMovementMode(Saved.MovementMode, Saved.CustomMovementMode);
            Movement->Velocity = Saved.Velocity;
            if (Saved.bIsCrouched && !bIsCrouched)
            {
                Crouch();
            }
        }
    }
    else if (IsValid(Component.Get()))
    {
        Component->RequestWaterReferenceRefreshForCurrentMesh(false);
    }

    bHasCompletedInitialLoad = true;
    LoadProgress = 1.0f;
    bIsLoaded = true;
}

void ACharacterController::PrepareForMeshReload()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("PrepareForMeshReload must run on the game thread"))) return;
    ResetFootstepRequests();
    USkeletalMeshComponent* MeshComp = GetMesh();
    if (!IsValid(MeshComp))
    {
        return;
    }

    // Dynamically loaded player meshes are generated from glTFRuntime and can temporarily have a
    // different USkeleton/bone layout while the async load is still in progress. Disable
    // the AnimBP/ControlRig graph before the swap so worker-thread CacheBones cannot build
    // mappings against a half-replaced runtime mesh.
    if (!bHasSavedAnimationState)
    {
        SavedAnimationMode = MeshComp->GetAnimationMode();
        SavedAnimClass = MeshComp->GetAnimClass();
        bHasSavedAnimationState = true;
    }

    MeshComp->bPauseAnims = true;
    MeshComp->SetComponentTickEnabled(false);
    // Disabling future ticks does not join work already queued this frame.
    // Drain it before animation instances, bone maps or physics bodies change;
    // otherwise their storage can be replaced while a worker still reads it.
    MeshComp->HandleExistingParallelEvaluationTask(true, true);
    if (!IsValid(MeshComp)) return;
    MeshComp->SetAllBodiesSimulatePhysics(false);
    MeshComp->SetSimulatePhysics(false);
    MeshComp->PutAllRigidBodiesToSleep();
    MeshComp->SetAnimationMode(EAnimationMode::AnimationSingleNode);
}

void ACharacterController::RestoreAfterMeshReload()
{
    USkeletalMeshComponent* MeshComp = GetMesh();
    if (!IsValid(MeshComp))
    {
        return;
    }

    const bool bWasMeshReloadPrepared = bHasSavedAnimationState;
    if (bHasSavedAnimationState)
    {
        if (SavedAnimationMode == EAnimationMode::AnimationBlueprint && SavedAnimClass)
        {
            MeshComp->SetAnimInstanceClass(SavedAnimClass);
        }
        else
        {
            MeshComp->SetAnimationMode(SavedAnimationMode.GetValue());
        }
        bHasSavedAnimationState = false;
    }

    MeshComp->SetComponentTickEnabled(true);
    MeshComp->bPauseAnims = false;
    if (bWasMeshReloadPrepared)
    {
        MeshComp->RecreatePhysicsState();
    }

    // Re-establish Chaos secondary-body simulation after every runtime mesh/PhysicsAsset swap.
    UCharacterFunctionLibrary::DisableRagdollPhysicsButKeepSecondary(*MeshComp);
    bNeedsPostRagdollCleanup = true;
    PhysicsStateAuditAccumulator = 0.0f;
}

void ACharacterController::PrepareForPawnReplacement()
{
    QueuedCharacterPath.Reset();
    if (IsValid(ActiveLoadAction.Get()))
    {
        ActiveLoadAction->CancelAndRelease();
        ActiveLoadAction = nullptr;
    }

    Activate(false);
    ReleaseRuntimeCharacterResources(false);

    USkeletalMeshComponent* MeshComp = GetMesh();
    if (IsValid(MeshComp))
    {
        // Do not restore the animation graph on a pawn that is about to be destroyed.
        // This keeps ControlRig/PoseDriver from evaluating while the PlayerController is
        // being moved to the freshly spawned runtime character.
        MeshComp->bPauseAnims = true;
        MeshComp->SetComponentTickEnabled(false);
        MeshComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        MeshComp->SetGenerateOverlapEvents(false);
    }

    if (UCapsuleComponent* Capsule = GetCapsuleComponent())
    {
        Capsule->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Capsule->SetGenerateOverlapEvents(false);
    }
}



void ACharacterController::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    ResetFootstepRequests();
    QueuedCharacterPath.Reset();
    if (IsValid(ActiveLoadAction.Get()))
    {
        ActiveLoadAction->CancelAndRelease();
        ActiveLoadAction = nullptr;
    }
    ReleaseRuntimeCharacterResources(false);

    if (UGameUpdateSubSystem* GameUpdate = UGameUpdateSubSystem::Get(this))
    {
        GameUpdate->UnregisterUpdate(GameUpdateTickHandle);
    }
    GameUpdateTickHandle = INDEX_NONE;

    if (UWaterQuerySubsystem* WaterQuery = UWaterQuerySubsystem::Get(this))
    {
        WaterQuery->UnregisterWaterInteractActor(this);
    }

    Super::EndPlay(EndPlayReason);
}

void ACharacterController::RestoreControlAfterRagdollRecovery()
{
    // Ragdoll recovery disables movement for several frames while the mesh is being reattached.
    // Always restore the authoritative movement/input/collision state in one place so a missed
    // animation frame, water-state transition, or repeated deactivate request cannot leave the pawn unresponsive.
    bIsMoveable = true;
    SetActorHiddenInGame(false);
    SetActorEnableCollision(true);

    if (UCapsuleComponent* Capsule = GetCapsuleComponent())
    {
        Capsule->SetActive(true);
        Capsule->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
        Capsule->SetGenerateOverlapEvents(true);
    }

    if (USkeletalMeshComponent* MeshComp = GetMesh())
    {
        // This call disables ragdoll bodies, re-enables/wakes only the hair/dynamic chains, and
        // leaves the component itself non-ragdoll. Do not call SetSimulatePhysics(false) or
        // PutAllRigidBodiesToSleep() after it: either can immediately suppress secondary motion.
        MeshComp->SetCollisionProfileName(TEXT("CharacterMesh"));
        UCharacterFunctionLibrary::DisableRagdollPhysicsButKeepSecondary(*MeshComp);
        MeshComp->SetGenerateOverlapEvents(false);
        MeshComp->SetComponentTickEnabled(true);
        MeshComp->bPauseAnims = false;
        MeshComp->SetVisibility(true, true);

        if (UCapsuleComponent* Capsule = GetCapsuleComponent())
        {
            if (MeshComp->GetAttachParent() != Capsule)
            {
                MeshComp->AttachToComponent(Capsule, FAttachmentTransformRules::KeepWorldTransform);
            }
            MeshComp->SetRelativeLocation(CharacterControllerTuning::MeshDefaultRelativeLocation);
            MeshComp->SetRelativeRotation(CharacterControllerTuning::MeshDefaultRelativeRotation);
        }
    }

    if (IsValid(Movement))
    {
        Movement->SetActive(true);
        Movement->Activate(true);
        Movement->ConsumeInputVector();
        Movement->StopMovementImmediately();
        Movement->bOrientRotationToMovement = false;

        if (Movement->MovementMode == MOVE_None)
        {
            const bool bHasWalkableSupport = Movement->IsMovingOnGround()
                || (IsValid(Component.Get()) && Component->IsCharacterSupportedByWalkableGround());
            Movement->SetMovementMode(bHasWalkableSupport ? MOVE_Walking : MOVE_Falling);
        }
    }

    CharacterStateBit &= ~(STATE_JUMPING | STATE_SPRINT | STATE_CROUCH);
    RawMoveInput = FVector::ZeroVector;
    StopJumping();
    UnCrouch();

    if (APlayerController* PlayerController = Cast<APlayerController>(GetController()))
    {
        // PlayerCharacterController::ApplyGameInputMode resets the complete ignore-input stack.
        // Do not pop a single layer here; a partial pop can leave packaged builds with LMB-only input.
        PlayerController->SetViewTarget(this);

        if (APlayerCharacterController* PlayerCharacterController = Cast<APlayerCharacterController>(PlayerController))
        {
            // Avoid tearing down viewport keyboard focus when already in gameplay mode so
            // physically held movement keys keep driving the character immediately on recovery.
            if (PlayerCharacterController->IsUIInputMode()
                || PlayerCharacterController->IsMoveInputIgnored()
                || PlayerCharacterController->IsLookInputIgnored())
            {
                PlayerCharacterController->ApplyGameInputMode();
            }
            else
            {
                PlayerCharacterController->SetGameplayInputSuppressed(false);
            }
            PlayerCharacterController->ClearLatchedMovementInput();
        }
        else
        {
            // Generic controllers do not own the project recovery helper, so clear their complete
            // ignore stacks directly instead of leaving ragdoll recovery input locked.
            PlayerController->ResetIgnoreMoveInput();
            PlayerController->ResetIgnoreLookInput();
        }
    }
}

void ACharacterController::RefreshMassAwarePhysicsInteraction(bool bForce)
{
    if (!IsValid(Movement))
    {
        Movement = GetCharacterMovement();
    }
    if (!IsValid(Movement))
    {
        return;
    }

    if (!IsValid(SubSystem))
    {
        SubSystem = UGameManagerSubSystem::GetSubSystem(this);
    }

    float NewMassKg = CharacterControllerTuning::DefaultCharacterMassKg;
    float NewTractionCoefficient = CharacterControllerTuning::DefaultPushTractionCoefficient;
    float NewWorldStrength = CharacterControllerTuning::DefaultCharacterStrength;
    float NewPlayerStrength = CharacterControllerTuning::DefaultCharacterStrength;
    if (const UWorldData* WorldData = IsValid(SubSystem) ? SubSystem->GetActiveWorldData() : nullptr)
    {
        NewMassKg = WorldData->Gameplay.PlayerMassKg;
        NewTractionCoefficient = WorldData->Gameplay.PlayerPushTractionCoefficient;
        NewWorldStrength = WorldData->Gameplay.PlayerStrength;
    }
    if (const UPlayerData* PlayerData = IsValid(SubSystem) ? SubSystem->GetPlayerData() : nullptr)
    {
        if (const FWorldPlayerRecord* Record = PlayerData->FindPlayer(SubSystem->GetActivePlayerId()))
        {
            NewPlayerStrength = Record->Strength;
        }
    }

    NewMassKg = FMath::Clamp(
        FMath::IsFinite(NewMassKg) ? NewMassKg : CharacterControllerTuning::DefaultCharacterMassKg,
        CharacterControllerTuning::MinCharacterMassKg,
        CharacterControllerTuning::MaxCharacterMassKg);
    NewTractionCoefficient = FMath::Clamp(
        FMath::IsFinite(NewTractionCoefficient) ? NewTractionCoefficient : CharacterControllerTuning::DefaultPushTractionCoefficient,
        0.0f,
        CharacterControllerTuning::MaxPushTractionCoefficient);
    NewWorldStrength = FMath::Clamp(
        FMath::IsFinite(NewWorldStrength) ? NewWorldStrength : CharacterControllerTuning::DefaultCharacterStrength,
        0.0f,
        CharacterControllerTuning::MaxCharacterStrength);
    NewPlayerStrength = FMath::Clamp(
        FMath::IsFinite(NewPlayerStrength) ? NewPlayerStrength : CharacterControllerTuning::DefaultCharacterStrength,
        0.0f,
        CharacterControllerTuning::MaxCharacterStrength);
    const float NewStrength = FMath::Clamp(NewWorldStrength * NewPlayerStrength, 0.0f, CharacterControllerTuning::MaxCharacterStrength);

    const float GravityAcceleration = FMath::IsFinite(Movement->GetGravityZ())
        ? FMath::Abs(Movement->GetGravityZ()) : CharacterControllerTuning::DefaultGravityAccelerationCm;
    const bool bSettingsChanged = !FMath::IsNearlyEqual(CharacterMassKg, NewMassKg, 0.01f)
        || !FMath::IsNearlyEqual(CharacterPushTractionCoefficient, NewTractionCoefficient, 0.001f)
        || !FMath::IsNearlyEqual(CharacterStrength, NewStrength, 0.001f);
    if (!bForce && !bSettingsChanged)
    {
        CharacterPushForceLimit = CharacterMassKg * GravityAcceleration * CharacterPushTractionCoefficient * CharacterStrength;
        Movement->PushForceFactor = CharacterPushForceLimit;
        return;
    }

    CharacterMassKg = NewMassKg;
    CharacterPushTractionCoefficient = NewTractionCoefficient;
    CharacterStrength = NewStrength;

    // Derive sustained horizontal push force from mass, gravity, traction, and player strength:
    // F = mass * gravity * traction * strength.
    CharacterPushForceLimit = CharacterMassKg * GravityAcceleration * CharacterPushTractionCoefficient * CharacterStrength;

    Movement->Mass = CharacterMassKg;
    if (UCharacterControllerMovementComponent* CustomMove = Cast<UCharacterControllerMovementComponent>(Movement))
    {
        CustomMove->SetPushStrengthMultiplier(CharacterStrength);
    }
    Movement->bEnablePhysicsInteraction = true;
    // Never multiply push/touch force by the target body mass. A fixed applied force naturally
    // gives a heavy body less acceleration through F = m*a.
    Movement->bPushForceScaledToMass = false;
    Movement->bTouchForceScaledToMass = false;
    Movement->bScalePushForceToVelocity = true;
    Movement->bPushForceUsingZOffset = true;
    Movement->PushForcePointZOffsetFactor = CharacterControllerTuning::PushForcePointZOffsetFactor;

    const float ReferencePushSpeed = FMath::Max(0.0f, Movement->MaxWalkSpeed);
    Movement->InitialPushForceFactor = CharacterMassKg * ReferencePushSpeed
        * CharacterControllerTuning::InitialPushMomentumTransferRatio * CharacterStrength;
    Movement->PushForceFactor = CharacterPushForceLimit;

    // Touch and overlap forces are non-directional and can keep creeping a parked heavy body even
    // when the character is not actively walking into it. Blocking contact and the directional
    // push force remain enabled; incidental touch/repulsion forces are disabled.
    Movement->TouchForceFactor = 0.0f;
    Movement->MinTouchForce = 0.0f;
    Movement->MaxTouchForce = 0.0f;
    Movement->RepulsionForce = 0.0f;
    Movement->StandingDownwardForceScale = 1.0f;

    UE_LOG(LogTemp, Log,
        TEXT("Character physics interaction configured. MassKg=%.2f Strength=%.3f Traction=%.3f PushForce=%.2f InitialPushImpulse=%.2f"),
        CharacterMassKg,
        CharacterStrength,
        CharacterPushTractionCoefficient,
        CharacterPushForceLimit,
        Movement->InitialPushForceFactor);
}

void ACharacterController::HandleCapsulePhysicsHit(UPrimitiveComponent* HitComponent, AActor* OtherActor, UPrimitiveComponent* OtherComp, FVector NormalImpulse, const FHitResult& Hit)
{
    if (!bReceivePhysicsObjectImpacts || !IsValid(OtherActor) || OtherActor == this || !IsValid(OtherComp) || !IsValid(Movement) || !IsValid(Component.Get()))
    {
        return;
    }

    if (Component->IsStreamingMovementSuspended() || Component->IsRagdollActive() || !OtherComp->IsSimulatingPhysics())
    {
        return;
    }

    UWorld* World = GetWorld();
    const double Now = World ? World->GetTimeSeconds() : 0.0;
    if (LastPhysicsObjectImpactTime >= 0.0 && Now - LastPhysicsObjectImpactTime < CharacterControllerTuning::PhysicsObjectImpactCooldownSeconds)
    {
        return;
    }

    const FVector ActorLocation = GetActorLocation();
    const FVector HitImpactPoint(Hit.ImpactPoint.X, Hit.ImpactPoint.Y, Hit.ImpactPoint.Z);
    const FVector HitNormal(Hit.Normal.X, Hit.Normal.Y, Hit.Normal.Z);

    if (NormalImpulse.ContainsNaN() || ActorLocation.ContainsNaN()
        || HitImpactPoint.ContainsNaN() || HitNormal.ContainsNaN()) return;

    FVector PushDirection = (ActorLocation - OtherComp->GetComponentLocation()).GetSafeNormal();
    if (PushDirection.IsNearlyZero() && !HitImpactPoint.IsNearlyZero())
    {
        PushDirection = (ActorLocation - HitImpactPoint).GetSafeNormal();
    }
    if (PushDirection.IsNearlyZero())
    {
        PushDirection = (-HitNormal).GetSafeNormal();
    }

    const FVector GravityUp = -Movement->GetGravityDirection();
    FVector HorizontalDirection = FVector::VectorPlaneProject(PushDirection, GravityUp);
    if (!HorizontalDirection.Normalize())
    {
        HorizontalDirection = FVector::VectorPlaneProject(-HitNormal, GravityUp);
        if (!HorizontalDirection.Normalize())
        {
            return;
        }
    }

    const FVector ImpactPoint = HitImpactPoint.IsNearlyZero() ? OtherComp->GetComponentLocation() : HitImpactPoint;
    const FVector OtherVelocity = OtherComp->GetPhysicsLinearVelocityAtPoint(ImpactPoint);
    const FVector CharacterVelocity = GetVelocity();
    if (OtherVelocity.ContainsNaN() || CharacterVelocity.ContainsNaN()) return;

    // Only treat this as an incoming-object impact when the simulated body itself is moving into
    // the character. Previously a stationary car also knocked the player backwards simply because
    // the player walked into it, which mixed the push and impact responses.
    const float ObjectTowardCharacterSpeed = FMath::Max(
        0.0f,
        FVector::DotProduct(OtherVelocity, HorizontalDirection));
    if (ObjectTowardCharacterSpeed < CharacterControllerTuning::MinPhysicsObjectImpactSpeed)
    {
        return;
    }

    const float CharacterTowardObjectSpeed = FMath::Max(
        0.0f,
        FVector::DotProduct(CharacterVelocity, -HorizontalDirection));
    const float ClosingSpeedDrivenByObject = ObjectTowardCharacterSpeed
        + FMath::Min(ObjectTowardCharacterSpeed, CharacterTowardObjectSpeed);

    const float SafeCharacterMassKg = FMath::Clamp(
        CharacterMassKg,
        CharacterControllerTuning::MinCharacterMassKg,
        CharacterControllerTuning::MaxCharacterMassKg);
    const float RawOtherMassKg = OtherComp->GetMass();
    const float OtherMassKg = FMath::IsFinite(RawOtherMassKg) && RawOtherMassKg > UE_SMALL_NUMBER
        ? RawOtherMassKg
        : 1.0f;
    // One-dimensional two-body momentum transfer. Light props impart only a small velocity change;
    // a vehicle much heavier than the character transfers most of its incoming contact speed.
    const float TwoBodyMassTransfer = OtherMassKg / (OtherMassKg + SafeCharacterMassKg);
    const float RelativeImpactSpeed = ClosingSpeedDrivenByObject * TwoBodyMassTransfer;
    const float ImpulseSpeed = NormalImpulse.Size() / SafeCharacterMassKg;
    const float BoundedImpulseSpeed = FMath::Min(
        ImpulseSpeed,
        RelativeImpactSpeed * 1.5f + CharacterControllerTuning::MinPhysicsObjectImpactSpeed);
    float ImpactSpeed = FMath::Max(RelativeImpactSpeed, BoundedImpulseSpeed);

    if (ImpactSpeed < CharacterControllerTuning::MinPhysicsObjectImpactSpeed)
    {
        return;
    }

    ImpactSpeed = FMath::Clamp(ImpactSpeed * CharacterControllerTuning::PhysicsObjectImpactVelocityScale, 0.0f, CharacterControllerTuning::MaxPhysicsObjectImpactVelocityChange);

    FVector VelocityDelta = HorizontalDirection * ImpactSpeed;
    const float UpwardVelocity = FMath::Clamp(ImpactSpeed * CharacterControllerTuning::PhysicsObjectImpactUpwardRatio, 0.0f, CharacterControllerTuning::MaxPhysicsObjectImpactUpwardVelocity);
    if (UpwardVelocity > 0.0f)
    {
        VelocityDelta += GravityUp * UpwardVelocity;
    }

    VelocityDelta = VelocityDelta.GetClampedToMaxSize(2500.0);
    if (!VelocityDelta.ContainsNaN() && !VelocityDelta.IsNearlyZero())
    {
        Movement->AddImpulse(VelocityDelta, true);
        LastPhysicsObjectImpactTime = Now;
    }
}


void ACharacterController::UpdateFromGameUpdate(float DeltaSeconds)
{
    if (!IsValid(Component.Get()) || !IsValid(Movement))
    {
        return;
    }
    if (PendingSwitchState.bValid)
    {
        // Freeze actor location and preserve pre-load underwater state until the replacement mesh finishes loading.
        if (FVector::DistSquared(GetActorLocation(), PendingSwitchState.ActorLocation) > 0.01)
        {
            SetActorLocationAndRotation(PendingSwitchState.ActorLocation, PendingSwitchState.ActorRotation, false, nullptr, ETeleportType::TeleportPhysics);
        }
        Movement->Velocity = FVector::ZeroVector;
        CharacterStateBit = PendingSwitchState.CharacterStateBit;
        WaterLevel = PendingSwitchState.WaterLevel;
        return;
    }
    if (Component->IsStreamingMovementSuspended()) return;
    if (!IsValid(SubSystem))
    {
        SubSystem = UGameManagerSubSystem::GetSubSystem(this);
    }

    SyncEquippedWeaponUsability();

    if (bBlendShapeTransitionActive)
    {
        UpdateBlendShapeTransitions(DeltaSeconds);
    }

    PhysicsInteractionRefreshAccumulator += FMath::Max(0.0f, DeltaSeconds);
    if (PhysicsInteractionRefreshAccumulator >= CharacterControllerTuning::PhysicsInteractionRefreshIntervalSeconds)
    {
        PhysicsInteractionRefreshAccumulator = 0.0f;
        RefreshMassAwarePhysicsInteraction(false);
    }

    // Unified global physics velocity ceiling (12000 cm/s) across all characters, vehicles, and props.
    if (Movement->Velocity.ContainsNaN())
    {
        Movement->Velocity = FVector::ZeroVector;
    }
    else if (Movement->Velocity.SizeSquared() > FMath::Square(12000.0))
    {
        Movement->Velocity = Movement->Velocity.GetClampedToMaxSize(12000.0);
    }

    if (FVector::DotProduct(GetVelocity(), -Movement->GetGravityDirection()) <= 0.0f)
    {
        CharacterStateBit &= ~STATE_JUMPING;
    }
    if (JumpBufferRemaining > 0.0f)
    {
        JumpBufferRemaining = FMath::Max(0.0f, JumpBufferRemaining - DeltaSeconds);
    }
    if ((bJumpHeld || JumpBufferRemaining > 0.0f) && Movement->IsMovingOnGround()
        && !Movement->IsFlying() && !Movement->IsSwimming()
        && (!IsValid(Component.Get()) || !Component->IsRagdollActive()))
    {
        // Clear any latched bPressedJump from the previous airborne cycle so continuous hold
        // always registers a fresh jump immediately upon landing (keyboard & touch parity).
        if (bPressedJump)
        {
            StopJumping();
        }
        Jump();
        CharacterStateBit |= STATE_JUMPING;
        JumpBufferRemaining = 0.0f;
    }
    // Global ocean has no overlap volume. Refresh ordinary character water state from the
    // authoritative query service every gameplay update so walking/falling into the ocean enters
    // Swimming even when no BeginOverlap can fire. Ragdoll uses its own per-body water probes.
    if (!Component->IsRagdollTransitionInProgress())
    {
        RefreshWaterStateFromQuery();
    }
    SyncRagdollWaterStateFromPhysics();
    Component->UpdateComponent(DeltaSeconds, RawMoveInput, CharacterStateBit, WaterLevel);
    UpdateAimFacing(DeltaSeconds);
    UpdateThirdPersonAimCamera(DeltaSeconds);

    const bool bRagdollTransitionInProgress = Component->IsRagdollTransitionInProgress();

    // Buoyancy is only allowed to touch simulated ragdoll bodies. While ragdoll/get-up is
    // transitioning, do not reattach or reset the mesh here; the animation snapshot blend
    // owns the mesh transform until the component clears the ragdoll weight.
    if (bRagdollTransitionInProgress)
    {
        bNeedsPostRagdollCleanup = true;
        PhysicsStateAuditAccumulator = 0.0f;
    }
    else
    {
        if (USkeletalMeshComponent* MeshCompForHair = GetMesh(); IsValid(MeshCompForHair))
        {
            UCharacterFunctionLibrary::StabilizeSecondaryPhysicsBodies(*MeshCompForHair, GetVelocity(), DeltaSeconds);
        }

        constexpr float PhysicsStateAuditIntervalSeconds = 5.0f;
        PhysicsStateAuditAccumulator += FMath::Max(0.0f, DeltaSeconds);
        const bool bRunSafetyAudit = PhysicsStateAuditAccumulator >= PhysicsStateAuditIntervalSeconds;
        if (bNeedsPostRagdollCleanup || bRunSafetyAudit)
        {
            PhysicsStateAuditAccumulator = 0.0f;
            if (USkeletalMeshComponent* MeshComp = GetMesh())
            {
                const bool bUnexpectedRagdollPhysics =
                    UCharacterFunctionLibrary::HasNonSecondarySimulatingPhysicsBodies(*MeshComp);
                if (bUnexpectedRagdollPhysics)
                {
                    UCharacterFunctionLibrary::DisableRagdollPhysicsButKeepSecondary(*MeshComp);
                }
                else if (bNeedsPostRagdollCleanup)
                {
                    // Reassert the secondary-chain split after ragdoll transitions without
                    // mutating every body/constraint on healthy frames.
                    UCharacterFunctionLibrary::KeepSecondaryPhysicsBodies(*MeshComp);
                }

                // Full attachment/pose restoration is required once per transition. The periodic
                // audit above only reasserts secondary body state and does not touch mesh attachment.
                if (bNeedsPostRagdollCleanup)
                {
                    MeshComp->SetVisibility(true, true);
                    if (!bFirstPersonMode)
                    {
                        MeshComp->SetOwnerNoSee(false);
                    }
                    if (UCapsuleComponent* Capsule = GetCapsuleComponent())
                    {
                        if (MeshComp->GetAttachParent() != Capsule)
                        {
                            MeshComp->AttachToComponent(Capsule, FAttachmentTransformRules::KeepRelativeTransform);
                        }
                        if (!bIsCrouched)
                        {
                            MeshComp->SetRelativeLocation(CharacterControllerTuning::MeshDefaultRelativeLocation);
                            MeshComp->SetRelativeRotation(CharacterControllerTuning::MeshDefaultRelativeRotation);
                        }
                    }
                }
            }
            bNeedsPostRagdollCleanup = false;
        }
    }

    if (!bRagdollTransitionInProgress && (Component->IsRagdollDamage() || Component->ShouldEnterHighSpeedFallRagdoll()))
    {
        float DirectWaterLevel = WaterLevel;
        if (!FindDirectWaterLevel(DirectWaterLevel))
        {
            // Fall-damage ragdoll is starting from dry air/ground. Drop stale water state
            // before ActiveRagdoll() snapshots bRagdollInWater.
            ClearDryWaterState(DirectWaterLevel, false);
        }
        else
        {
            WaterLevel = DirectWaterLevel;
        }

        Component->SetRagdollActive(true);
    }

    if (IsValid(SubSystem))
    {
        SubSystem->SetPlayerLocation(GetActorLocation(), this);
    }
}

void ACharacterController::EnterWater(const float Level)
{
    // Component overlap can stay true while only the capsule radius touches the water box.
    // For normal character swimming, the capsule center column must be inside the water
    // BoxComponent.  Otherwise moving out through the side of the box can leave stale
    // overlap/state bits that keep MOVE_Swimming alive.
    float DirectWaterLevel = Level;
    if (!FindDirectWaterLevel(DirectWaterLevel))
    {
        bWaterStateFromOverlap = false;
        if (!bWaterStateForcedByRagdoll)
        {
            ClearDryWaterState(Level, true);
        }
        return;
    }

    bWaterStateFromOverlap = true;
    WaterLevel = DirectWaterLevel;

    if (IsValid(Movement) && Movement->IsFlying())
    {
        // Flying is an explicit player override.  Keep the latest water level for
        // Fly-off rechecks, but do not re-enter STATE_WATER while the mode is Flying.
        CharacterStateBit &= ~STATE_WATER;
        bWaterStateForcedByRagdoll = false;
        if (IsValid(Component.Get()))
        {
            Component->ClearSwimmingSurfaceConstraintState();
        }
        return;
    }

    const bool bCurrentlySwimming = IsValid(Movement) && Movement->MovementMode == MOVE_Swimming;
    if (IsValid(Component.Get()) && !Component->ShouldUseDirectWaterState(DirectWaterLevel, bCurrentlySwimming))
    {
        // Touching only the top of the water volume is not enough to enter Swimming.
        // Keep the overlap memory, because the next direct probe can still enable water
        // once the capsule is actually immersed past the enter threshold.
        CharacterStateBit &= ~STATE_WATER;
        return;
    }

    SetWaterState(true, DirectWaterLevel);
}

void ACharacterController::ExitWater(const float Level)
{
    bWaterStateFromOverlap = false;
    if (!bWaterStateForcedByRagdoll)
    {
        SetWaterState(false, Level);
    }
    else
    {
        WaterLevel = Level;
    }
}

bool ACharacterController::FindDirectWaterLevel(float& OutLevel) const
{
    // This is the authoritative non-ragdoll water check. Global ocean intentionally has no
    // collision overlap, so both capsule reference points go through UWaterQuerySubsystem.
    UWaterQuerySubsystem* WaterQuery = UWaterQuerySubsystem::Get(this);
    if (!WaterQuery)
    {
        return false;
    }

    const FVector ActorLocation = GetActorLocation();
    const float CapsuleHalfHeight = GetCapsuleComponent()
        ? GetCapsuleComponent()->GetScaledCapsuleHalfHeight()
        : 0.0f;
    const FVector BottomLocation(ActorLocation.X, ActorLocation.Y, ActorLocation.Z - CapsuleHalfHeight);

    FWaterQueryResult ActorResult;
    FWaterQueryResult BottomResult;
    const bool bActorPointInWater = WaterQuery->QueryWaterAtLocation(
        ActorLocation,
        EWaterQueryMode::Strict,
        EWaterQueryPurpose::Interaction,
        ActorResult);
    const bool bBottomPointInWater = WaterQuery->QueryWaterAtLocation(
        BottomLocation,
        EWaterQueryMode::Strict,
        EWaterQueryPurpose::Interaction,
        BottomResult);

    if (!bActorPointInWater && !bBottomPointInWater)
    {
        return false;
    }

    float DetectedLevel = -TNumericLimits<float>::Max();
    if (bActorPointInWater)
    {
        DetectedLevel = FMath::Max(DetectedLevel, ActorResult.SurfaceZ);
    }
    if (bBottomPointInWater)
    {
        DetectedLevel = FMath::Max(DetectedLevel, BottomResult.SurfaceZ);
    }

    OutLevel = DetectedLevel;
    const bool bCurrentlySwimming = IsValid(Movement)
        && Movement->MovementMode == MOVE_Swimming
        && !Movement->IsFlying();
    return !IsValid(Component.Get()) || Component->ShouldUseDirectWaterState(DetectedLevel, bCurrentlySwimming);
}

void ACharacterController::RefreshWaterStateFromQuery()
{
    if (!IsValid(Movement) || Movement->IsFlying())
    {
        return;
    }

    float DirectWaterLevel = WaterLevel;
    const bool bDirectlyInWater = FindDirectWaterLevel(DirectWaterLevel);
    const bool bHasWaterState = UCharacterFunctionLibrary::IsStateActive(CharacterStateBit, STATE_WATER);
    const bool bSwimming = Movement->MovementMode == MOVE_Swimming;

    if (bDirectlyInWater)
    {
        // Keep this legacy flag as the ordinary/non-ragdoll water-state latch. It is now driven by
        // common water queries as well as local overlap events.
        bWaterStateFromOverlap = true;
        const bool bLevelChanged = !FMath::IsNearlyEqual(
            WaterLevel,
            DirectWaterLevel,
            CharacterControllerTuning::WaterLevelChangeToleranceCm);
        if (!bHasWaterState || bLevelChanged)
        {
            SetWaterState(true, DirectWaterLevel);
        }
        else
        {
            WaterLevel = DirectWaterLevel;
        }

        // FindDirectWaterLevel() has already passed the CharacterComponent immersion/shore
        // gate here. Synchronize the gameplay bit and movement mode in the same update instead
        // of waiting for CharacterComponent::UpdateComponent() to notice it later. The custom
        // movement component keeps MOVE_Swimming stable without a PhysicsVolume water flag.
        if (!Component->IsRagdollTransitionInProgress() && Movement->MovementMode != MOVE_Swimming)
        {
            Movement->SetMovementMode(MOVE_Swimming);
        }
        return;
    }

    if (!bWaterStateForcedByRagdoll && (bWaterStateFromOverlap || bHasWaterState || bSwimming))
    {
        ClearDryWaterState(DirectWaterLevel, true);
    }
}


void ACharacterController::ClearDryWaterState(float Level, bool bUpdateMovementMode)
{
    // A dry movement probe wins over stale overlap/state bits.  This is especially important
    // before fall-damage ragdoll starts, because ActiveRagdoll() can otherwise preserve
    // a previous swimming intent and classify a dry ground impact as water recovery.
    bWaterStateFromOverlap = false;
    bWaterStateForcedByRagdoll = false;
    CharacterStateBit &= ~STATE_WATER;
    WaterLevel = Level;

    if (IsValid(Component.Get()))
    {
        Component->SetRagdollWaterState(false, true);
    }

    if (IsValid(SkeletalMeshBuoyancyComponent))
    {
        SkeletalMeshBuoyancyComponent->ExitWater(Level);
    }

    if (bUpdateMovementMode && IsValid(Movement) && Movement->MovementMode == MOVE_Swimming)
    {
        // Drying out at the surface should not zero horizontal momentum; otherwise Fly-off
        // or surface exit feels like the character gets stuck in slow swimming for a frame.
        const FVector PreservedVelocity = Movement->Velocity;
        const bool bHasWalkableSupport = Movement->IsMovingOnGround()
            || (IsValid(Component.Get()) && Component->IsCharacterSupportedByWalkableGround());
        Movement->SetMovementMode(bHasWalkableSupport ? MOVE_Walking : MOVE_Falling);
        Movement->Velocity = FVector(PreservedVelocity.X, PreservedVelocity.Y, FMath::Min(PreservedVelocity.Z, 0.0f));
    }
}

void ACharacterController::Activate(bool bValue)
{
    if (!bValue) ResetFootstepRequests();
    if (IsValid(Movement)) Movement->SetActive(bValue);
    if (UCapsuleComponent* Capsule = GetCapsuleComponent(); IsValid(Capsule)) Capsule->SetActive(bValue);
    AWaterActor::CheckOverlappingWater(this);
    if (bValue)
    {
        RefreshWaterStateFromQuery();
    }
}

// --- Input handling ---

void ACharacterController::MovementInput(const float X, const float Y)
{
    constexpr float MovementInputDeadZone = 0.01f;
    const float ClampedX = FMath::IsFinite(X) ? FMath::Clamp(X, -1.0f, 1.0f) : 0.0f;
    const float ClampedY = FMath::IsFinite(Y) ? FMath::Clamp(Y, -1.0f, 1.0f) : 0.0f;
    RawMoveInput.X = FMath::IsNearlyZero(ClampedX, MovementInputDeadZone) ? 0.0f : ClampedX;
    RawMoveInput.Y = FMath::IsNearlyZero(ClampedY, MovementInputDeadZone) ? 0.0f : ClampedY;

    // Do not zero CharacterMovement velocity when input is released. Ground movement uses the
    // movement component's normal braking, while flying intentionally eases out over time.
}

FVector ACharacterController::GetMeasuredVelocity() const
{
    if (IsValid(Component.Get()))
    {
        return Component->GetEffectiveVelocity();
    }
    return GetVelocity();
}

void ACharacterController::ClearTransientInputStatePreservingVelocity()
{
    RawMoveInput = FVector::ZeroVector;
    bJumpHeld = false;
    JumpBufferRemaining = 0.0f;
    AimFaceHoldRemaining = 0.0f;
    bHasAimFaceTarget = false;
    CharacterStateBit &= ~(STATE_JUMPING | STATE_SPRINT);

    StopJumping();

    if (IsValid(Movement))
    {
        Movement->ConsumeInputVector();
    }
}

void ACharacterController::ClearTransientInputState()
{
    ClearTransientInputStatePreservingVelocity();
    CharacterStateBit &= ~STATE_CROUCH;
    UnCrouch();

    if (IsValid(Component.Get()))
    {
        Component->ResetMovementState();
    }

    if (IsValid(Movement))
    {
        Movement->ConsumeInputVector();
        Movement->StopMovementImmediately();
    }
}

bool ACharacterController::IsAiming() const
{
    if (IsValid(Component.Get()) && Component->IsRagdollTransitionInProgress())
    {
        return false;
    }
    const bool bAimActive = IsValid(SubSystem) && SubSystem->IsPlacementAimActive() && IsLocallyControlled();
    return bAimActive || AimCameraAlpha > 0.05f;
}

bool ACharacterController::CanUseEquippedWeapon() const
{
    if (!IsValid(Component.Get()) || !IsValid(Movement))
    {
        return false;
    }
    if (IsHidden() || GetAttachParentActor() != nullptr)
    {
        return false;
    }
    if (Component->IsRagdollTransitionInProgress()
        || Component->IsWaterRagdollAnimationState()
        || Movement->IsSwimming())
    {
        return false;
    }
    return true;
}

void ACharacterController::SyncEquippedWeaponUsability()
{
    if (!IsValid(SubSystem))
    {
        return;
    }
    AWeaponActor* Weapon = SubSystem->GetEquippedWeaponActor();
    if (IsValid(Weapon) && Weapon->GetOwner() == this)
    {
        Weapon->SetTemporarilyStowed(!CanUseEquippedWeapon());
    }
}

bool ACharacterController::IsGazeLocked() const
{
    return bFirstPersonMode || IsAiming() || bUseControllerRotationYaw;
}

bool ACharacterController::IsFirstPersonRagdollCameraLocked() const
{
    return bFirstPersonMode && IsValid(Component.Get()) && Component->IsRagdollTransitionInProgress();
}

bool ACharacterController::IsRagdollActive() const
{
    return IsValid(Component.Get()) && (Component->IsRagdollActive() || Component->IsRagdollTransitionInProgress());
}

void ACharacterController::CameraInput(const float X, const float Y, const float Sensitive)
{
    if (IsFirstPersonRagdollCameraLocked())
    {
        return;
    }
    if (!FMath::IsFinite(X) || !FMath::IsFinite(Y) || !FMath::IsFinite(Sensitive)
        || !FMath::IsFinite(X * Sensitive) || !FMath::IsFinite(Y * Sensitive))
    {
        return;
    }
    // Clamp per-frame look delta below half-turn (InputYawScale 2.5x -> max 80 deg/frame)
    // to reject OS focus/cursor-recenter spikes without hindering ultra-fast spins.
    const float ClampedYawDelta = FMath::Clamp(X * Sensitive, -32.0f, 32.0f);
    const float ClampedPitchDelta = FMath::Clamp(Y * Sensitive, -28.0f, 28.0f);
    AddControllerYawInput(ClampedYawDelta);
    AddControllerPitchInput(ClampedPitchDelta);
}

void ACharacterController::Jumping(bool bDoJump)
{
    bJumpHeld = bDoJump;
    if (!IsValid(Movement))
    {
        JumpBufferRemaining = 0.0f;
        return;
    }

    if (bDoJump)
    {
        RawMoveInput.Z = 1.0f;
        if (Movement->IsMovingOnGround())
        {
            Jump();
            CharacterStateBit |= STATE_JUMPING; // Jumping Bit On
            JumpBufferRemaining = 0.0f;
        }
        else if (!Movement->IsFlying() && !Movement->IsSwimming())
        {
            // Buffer jump slightly before landing so consecutive jumps always register.
            JumpBufferRemaining = 0.16f;
        }
    }
    else
    {
        RawMoveInput.Z = FMath::Min(0.0f, RawMoveInput.Z);
        StopJumping();
        CharacterStateBit &= ~STATE_JUMPING;
        JumpBufferRemaining = 0.0f;
    }
}

void ACharacterController::MaintainJumpHold()
{
    if (!IsValid(Movement))
    {
        return;
    }
    bJumpHeld = true;
    RawMoveInput.Z = 1.0f;
    if (Movement->IsMovingOnGround() && !Movement->IsFlying() && !Movement->IsSwimming()
        && (!IsValid(Component.Get()) || !Component->IsRagdollActive()))
    {
        if (bPressedJump)
        {
            StopJumping();
        }
        Jump();
        CharacterStateBit |= STATE_JUMPING;
        JumpBufferRemaining = 0.0f;
    }
}

void ACharacterController::SetAimShoulderSide(const int32 InSide)
{
    AimShoulderSide = (InSide < 0) ? -1 : 1;
}

void ACharacterController::ToggleAimShoulderSide()
{
    AimShoulderSide = (AimShoulderSide < 0) ? 1 : -1;
}

void ACharacterController::FaceWorldLocation(const FVector& TargetLocation, const float HoldDurationSeconds)
{
    if (TargetLocation.ContainsNaN())
    {
        return;
    }
    const FVector Delta = TargetLocation - GetActorLocation();
    const FVector Planar(Delta.X, Delta.Y, 0.0);
    if (Planar.SizeSquared() > 1.0)
    {
        FaceAimDirection(Planar, HoldDurationSeconds);
        return;
    }
    if (const AController* Ctrl = GetController(); IsValid(Ctrl))
    {
        FaceAimDirection(Ctrl->GetControlRotation().Vector(), HoldDurationSeconds);
    }
}

void ACharacterController::FaceAimDirection(const FVector& WorldDirection, const float HoldDurationSeconds)
{
    if (WorldDirection.ContainsNaN() || !IsValid(Movement))
    {
        return;
    }
    if (IsValid(Component.Get()) && (Component->IsRagdollActive() || Component->IsRagdollTransitionInProgress()))
    {
        return;
    }
    const FVector Planar(WorldDirection.X, WorldDirection.Y, 0.0);
    if (Planar.SizeSquared() <= KINDA_SMALL_NUMBER)
    {
        return;
    }
    AimFaceTargetYaw = Planar.Rotation().Yaw;
    AimFaceHoldRemaining = FMath::Max(AimFaceHoldRemaining, FMath::Clamp(HoldDurationSeconds, 0.05f, 1.5f));
    bHasAimFaceTarget = true;
}

void ACharacterController::UpdateAimFacing(const float DeltaSeconds)
{
    if (!bHasAimFaceTarget || AimFaceHoldRemaining <= 0.0f)
    {
        bHasAimFaceTarget = false;
        AimFaceHoldRemaining = 0.0f;
        return;
    }
    if (!IsValid(Movement) || (IsValid(Component.Get()) && (Component->IsRagdollActive() || Component->IsRagdollTransitionInProgress())))
    {
        bHasAimFaceTarget = false;
        AimFaceHoldRemaining = 0.0f;
        return;
    }

    const float SafeDt = FMath::Clamp(FMath::IsFinite(DeltaSeconds) ? DeltaSeconds : 0.0f, 0.0f, 0.1f);
    AimFaceHoldRemaining = FMath::Max(0.0f, AimFaceHoldRemaining - SafeDt);

    const FRotator CurrentRot = GetActorRotation();
    const FRotator TargetRot(CurrentRot.Pitch, AimFaceTargetYaw, CurrentRot.Roll);
    const FRotator NewRot = (SafeDt > KINDA_SMALL_NUMBER)
        ? FMath::RInterpTo(CurrentRot, TargetRot, SafeDt, 16.0f)
        : TargetRot;
    if (!NewRot.ContainsNaN())
    {
        SetActorRotation(NewRot);
    }
    if (AimFaceHoldRemaining <= 0.0f)
    {
        bHasAimFaceTarget = false;
    }
}

void ACharacterController::UpdateThirdPersonAimCamera(const float DeltaSeconds)
{
    if (bFirstPersonMode || !IsValid(SpringArm))
    {
        return;
    }
    const bool bRagdollInProgress = IsValid(Component.Get()) && Component->IsRagdollTransitionInProgress();
    if (bRagdollInProgress && AimCameraAlpha <= KINDA_SMALL_NUMBER)
    {
        return;
    }

    constexpr float AimShoulderLateralOffsetCm = 58.0f;
    constexpr float AimShoulderVerticalOffsetCm = 18.0f;
    constexpr float AimArmLengthScale = 0.72f;
    constexpr float AimMinArmLengthCm = 160.0f;
    constexpr float AimBlendSpeed = 12.0f;

    const bool bAimActive = !bRagdollInProgress && IsValid(SubSystem) && SubSystem->IsPlacementAimActive() && IsLocallyControlled();
    const float TargetAlpha = bAimActive ? 1.0f : 0.0f;
    const float SafeDt = FMath::Clamp(FMath::IsFinite(DeltaSeconds) ? DeltaSeconds : 0.0f, 0.0f, 0.1f);
    const float PrevAlpha = AimCameraAlpha;
    AimCameraAlpha = (SafeDt > KINDA_SMALL_NUMBER)
        ? FMath::FInterpTo(AimCameraAlpha, TargetAlpha, SafeDt, AimBlendSpeed)
        : TargetAlpha;
    if (FMath::Abs(AimCameraAlpha - TargetAlpha) < 0.001f)
    {
        AimCameraAlpha = TargetAlpha;
    }

    // Avoid mutating SpringArm on completely idle non-aiming frames.
    if (PrevAlpha <= KINDA_SMALL_NUMBER && AimCameraAlpha <= KINDA_SMALL_NUMBER)
    {
        return;
    }

    const FVector ShoulderOffset(
        0.0f,
        static_cast<float>(AimShoulderSide) * AimShoulderLateralOffsetCm,
        AimShoulderVerticalOffsetCm);
    const float AimArmLength = FMath::Max(AimMinArmLengthCm, SavedThirdPersonArmLength * AimArmLengthScale);
    SpringArm->SocketOffset = SavedThirdPersonSocketOffset + ShoulderOffset * AimCameraAlpha;
    SpringArm->TargetArmLength = FMath::Lerp(SavedThirdPersonArmLength, AimArmLength, AimCameraAlpha);
}

void ACharacterController::Sprinting(bool Value)
{
    if (Value)
        CharacterStateBit |= STATE_SPRINT;
    else
        CharacterStateBit &= ~STATE_SPRINT;
}

void ACharacterController::Crouching(bool Value)
{
    if (!IsValid(Movement))
    {
        return;
    }

    if (Value && !Movement->IsFalling())
    {
        RawMoveInput.Z = -1.0f;
        CharacterStateBit |= STATE_CROUCH;
    }
    else
    {
        RawMoveInput.Z = FMath::Max(0.0f, RawMoveInput.Z);
        CharacterStateBit &= ~STATE_CROUCH;
    }
}

void ACharacterController::Flying()
{
    if (!IsValid(Movement))
    {
        return;
    }

    if (IsValid(Component.Get()) && Component->IsRagdollTransitionInProgress())
    {
        // Flying is intentionally blocked during active ragdoll and during the get-up/blend-out window.
        // Otherwise the movement mode can be changed while the mesh/actor transform is still being restored.
        return;
    }

    if (IsValid(Component.Get()) && !Component->IsRagdollActive() && !Component->IsGettingUp() && Component->GetRagdollWeight() <= KINDA_SMALL_NUMBER)
    {
        // A short post-water-ragdoll swim lock is only meant to protect the animation transition.
        // Explicit Flying input must override it immediately. Also drop the forced-by-ragdoll
        // controller flag so the next water sync cannot put the movement mode back to Swimming.
        Component->ClearRagdollSwimmingRecoveryLock(true);
        bWaterStateForcedByRagdoll = false;
    }

    const bool bWasFlying = Movement->IsFlying();
    Movement->StopMovementImmediately();
    if (IsValid(Component.Get()))
    {
        Component->ClearSwimmingSurfaceConstraintState();
    }

    float DirectWaterLevel = WaterLevel;
    const bool bDirectlyInWater = FindDirectWaterLevel(DirectWaterLevel);

    if (bWasFlying)
    {
        CharacterStateBit &= ~STATE_FLYING;

        if (bDirectlyInWater)
        {
            WaterLevel = DirectWaterLevel;
            CharacterStateBit |= STATE_WATER;
            bWaterStateFromOverlap = true;
            bWaterStateForcedByRagdoll = false;
            if (IsValid(SkeletalMeshBuoyancyComponent))
            {
                SkeletalMeshBuoyancyComponent->EnterWater(WaterLevel);
            }
            Movement->SetMovementMode(MOVE_Swimming);
        }
        else
        {
            // Leaving Fly over dry ground/air must not reuse an old STATE_WATER bit.
            // If a raised self-ignored ground probe already sees support, land directly
            // in Walking instead of spending a frame in slow water/fall control.
            ClearDryWaterState(DirectWaterLevel, false);
            const bool bHasWalkableSupport = Movement->IsMovingOnGround()
                || (IsValid(Component.Get()) && Component->IsCharacterSupportedByWalkableGround());
            Movement->SetMovementMode(bHasWalkableSupport ? MOVE_Walking : MOVE_Falling);
        }
    }
    else
    {
        // Starting Fly always leaves swim control immediately.  The direct water
        // probe is kept only to refresh WaterLevel; Fly-off performs a fresh check
        // and will choose Swimming again only when the character is actually deep enough.
        WaterLevel = DirectWaterLevel;

        CharacterStateBit &= ~STATE_WATER;
        bWaterStateFromOverlap = false;
        bWaterStateForcedByRagdoll = false;
        if (IsValid(SkeletalMeshBuoyancyComponent))
        {
            SkeletalMeshBuoyancyComponent->ExitWater(WaterLevel);
        }

        Movement->SetMovementMode(MOVE_Flying);
        CharacterStateBit |= STATE_FLYING;
    }
}

bool ACharacterController::TriggerPunch()
{
    if (IsValid(Component.Get()) && Component->IsRagdollTransitionInProgress())
    {
        return false;
    }
    USkeletalMeshComponent* MeshComp = GetMesh();
    if (!IsValid(MeshComp))
    {
        return false;
    }
    if (UCharacterAnimInstance* CharAnim = Cast<UCharacterAnimInstance>(MeshComp->GetAnimInstance()))
    {
        return CharAnim->TriggerPunch();
    }
    return false;
}

void ACharacterController::ToggleRagdoll()
{
    const bool bNewState = !Component->IsRagdollActive();
    if (bNewState)
    {
        float DirectWaterLevel = WaterLevel;
        if (!FindDirectWaterLevel(DirectWaterLevel))
        {
            // Manual ragdoll uses the same dry guard as fall-damage ragdoll.
            ClearDryWaterState(DirectWaterLevel, false);
        }
        else
        {
            WaterLevel = DirectWaterLevel;
        }
    }

    Component->SetRagdollActive(bNewState);
}

void ACharacterController::SetWaterState(bool bValue, float Level, bool bForceRagdollWaterState)
{
    const bool bWasInWater = UCharacterFunctionLibrary::IsStateActive(CharacterStateBit, STATE_WATER);
    const bool bStateChanged = bWasInWater != bValue;
    const bool bLevelChanged = !FMath::IsNearlyEqual(WaterLevel, Level, CharacterControllerTuning::WaterLevelChangeToleranceCm);
    WaterLevel = Level;

    if (bValue)
    {
        CharacterStateBit |= STATE_WATER;
    }
    else
    {
        CharacterStateBit &= ~STATE_WATER;
    }

    const bool bRagdollTransitionActive = IsValid(Component.Get()) && Component->IsRagdollTransitionInProgress();
    const bool bRagdollAcceptsWater = !bRagdollTransitionActive
        || (IsValid(Component.Get())
            && !Component->ShouldTreatRagdollWaterAsGround()
            && (Component->ShouldRecoverRagdollInWaterFromEnvironment() || Component->IsRecoveringRagdollInWater() || Component->ShouldKeepSwimmingAfterWaterRagdoll()));

    if (IsValid(Component.Get()) && (bStateChanged || bLevelChanged || bForceRagdollWaterState || bRagdollTransitionActive))
    {
        // During ragdoll, an overlap bit alone is not enough to enter water state.  The filtered
        // ragdoll environment snapshot must agree first, otherwise SetRagdollWaterState(true)
        // would immediately force MOVE_Swimming from a stale Fly/Fall water flag.
        const bool bComponentInWater = bValue && bRagdollAcceptsWater;
        Component->SetRagdollWaterState(bComponentInWater, bForceRagdollWaterState || (bValue && bRagdollTransitionActive && !bRagdollAcceptsWater));
    }

    if (bValue && IsValid(Movement) && bRagdollTransitionActive && bRagdollAcceptsWater)
    {
        Movement->StopMovementImmediately();
        if (Movement->MovementMode != MOVE_Swimming)
        {
            Movement->SetMovementMode(MOVE_Swimming);
        }
    }

    if (IsValid(SkeletalMeshBuoyancyComponent) && (bStateChanged || bLevelChanged || bForceRagdollWaterState))
    {
        if (bValue)
        {
            SkeletalMeshBuoyancyComponent->EnterWater(Level);
        }
        else
        {
            SkeletalMeshBuoyancyComponent->ExitWater(Level);
        }
    }
}

bool ACharacterController::RefreshWaterStateForRagdollRecovery(bool bRagdollBodyInWater, float Level)
{
    const bool bCommittedWaterRecovery = IsValid(Component.Get())
        && (bRagdollBodyInWater || Component->ShouldRecoverRagdollInWaterFromEnvironment() || Component->IsRecoveringRagdollInWater() || Component->ShouldKeepSwimmingAfterWaterRagdoll());

    if (IsValid(Component.Get()) && Component->ShouldTreatRagdollWaterAsGround() && !bCommittedWaterRecovery)
    {
        bWaterStateFromOverlap = false;
        bWaterStateForcedByRagdoll = false;
        SetWaterState(false, Level, true);
        return false;
    }

    float EffectiveLevel = bRagdollBodyInWater ? Level : WaterLevel;
    bool bActorPointInWater = false;
    const bool bUseRagdollProbeOnly = IsValid(Component.Get()) && Component->IsRagdollTransitionInProgress();

    if (!bRagdollBodyInWater && !bUseRagdollProbeOnly)
    {
        bActorPointInWater = FindDirectWaterLevel(EffectiveLevel);
    }

    // Direct ragdoll recovery must be decided by the current ragdoll body/bone positions, not by
    // the capsule/actor that may already have been moved toward the recovery target.
    const bool bShouldBeInWater = bRagdollBodyInWater || bActorPointInWater;
    if (bShouldBeInWater)
    {
        bWaterStateForcedByRagdoll = !bWaterStateFromOverlap;
        SetWaterState(true, EffectiveLevel, true);
    }
    else
    {
        bWaterStateFromOverlap = false;
        bWaterStateForcedByRagdoll = false;
        SetWaterState(false, EffectiveLevel, true);
    }

    return bShouldBeInWater;
}

void ACharacterController::SyncRagdollWaterStateFromPhysics()
{
    if (!IsValid(Component.Get()))
    {
        return;
    }

    const bool bRagdollLikeState = Component->IsRagdollActive() || Component->IsGettingUp() || Component->GetRagdollWeight() > 0.0f;

    if (Component->IsLandRagdollRecoveryOverridingWater())
    {
        bWaterStateForcedByRagdoll = false;
        CharacterStateBit &= ~STATE_WATER;
        Component->SetRagdollWaterState(false, true);
        if (IsValid(Movement) && Movement->MovementMode == MOVE_Swimming)
        {
            Movement->StopMovementImmediately();
            Movement->DisableMovement();
        }
        return;
    }

    if (!bRagdollLikeState)
    {
        const bool bKeepPostRagdollSwimming = Component->ShouldKeepSwimmingAfterWaterRagdoll();
        const bool bHasAnyWaterState = bWaterStateFromOverlap
            || bWaterStateForcedByRagdoll
            || UCharacterFunctionLibrary::IsStateActive(CharacterStateBit, STATE_WATER)
            || (IsValid(Movement) && Movement->MovementMode == MOVE_Swimming);

        if (!bKeepPostRagdollSwimming && (!IsValid(Movement) || !Movement->IsFlying()))
        {
            float DirectWaterLevel = WaterLevel;
            const bool bDirectWaterIsDeepEnough = FindDirectWaterLevel(DirectWaterLevel);
            if (bDirectWaterIsDeepEnough)
            {
                WaterLevel = DirectWaterLevel;
                bWaterStateFromOverlap = true;
                if (!UCharacterFunctionLibrary::IsStateActive(CharacterStateBit, STATE_WATER))
                {
                    SetWaterState(true, WaterLevel, true);
                }
            }
            else if (bHasAnyWaterState)
            {
                // A shallow surface touch, including Fly-off with only the capsule bottom in water,
                // is treated as dry movement.  Hysteresis inside FindDirectWaterLevel keeps real
                // swimmers from flickering out at the surface.
                ClearDryWaterState(DirectWaterLevel, true);
                return;
            }
        }

        if (bKeepPostRagdollSwimming)
        {
            float LockWaterLevel = WaterLevel;
            const bool bLockStillInWater = FindDirectWaterLevel(LockWaterLevel);

            if (bLockStillInWater)
            {
                bWaterStateForcedByRagdoll = !bWaterStateFromOverlap;
                CharacterStateBit |= STATE_WATER;
                WaterLevel = LockWaterLevel;
                Component->SetRagdollWaterState(true);
                // Do not stop movement or force MOVE_Swimming here.  The post-recovery lock is
                // animation protection only once ragdoll/get-up is over; normal UpdateComponent
                // will choose Swimming when appropriate, and player Flying input must remain valid.
                return;
            }

            bWaterStateFromOverlap = false;
            Component->SetRagdollWaterState(false, true);
            SetWaterState(false, LockWaterLevel, true);
        }

        if (bWaterStateForcedByRagdoll)
        {
            float ActorWaterLevel = WaterLevel;
            const bool bActorStillInWater = FindDirectWaterLevel(ActorWaterLevel);

            if (bActorStillInWater)
            {
                CharacterStateBit |= STATE_WATER;
                WaterLevel = ActorWaterLevel;
                Component->SetRagdollWaterState(true);
                // Keep the water state, but do not force a movement mode now that the ragdoll recovery is done.
                // UpdateComponent will select Swimming unless the user explicitly switched to Flying.
                return;
            }

            bWaterStateForcedByRagdoll = false;
            if (!bWaterStateFromOverlap)
            {
                SetWaterState(false, WaterLevel, true);
            }
        }
        return;
    }

    if (Component->RefreshRagdollWaterStateForAnimation())
    {
        const FCharacterRagdollEnvironmentState RagdollWaterState = Component->GetRagdollEnvironmentState();
        const float DetectedWaterLevel = RagdollWaterState.WaterLevel;
        const bool bWasForcedByRagdoll = bWaterStateForcedByRagdoll;
        bWaterStateForcedByRagdoll = true;
        if (!bWasForcedByRagdoll || !UCharacterFunctionLibrary::IsStateActive(CharacterStateBit, STATE_WATER) || !FMath::IsNearlyEqual(WaterLevel, DetectedWaterLevel, CharacterControllerTuning::WaterLevelChangeToleranceCm))
        {
            SetWaterState(true, DetectedWaterLevel);
        }
        else
        {
            WaterLevel = DetectedWaterLevel;
            Component->SetRagdollWaterState(true);
        }
        return;
    }

    if (bWaterStateForcedByRagdoll)
    {
        bWaterStateForcedByRagdoll = false;
        if (!bWaterStateFromOverlap)
        {
            SetWaterState(false, WaterLevel, true);
        }
    }

    if (bRagdollLikeState)
    {
        // Active ragdoll water state is driven only by the ragdoll mesh/bodies.  The capsule can be
        // far from the simulated pose while get-up positioning is being prepared.
        bWaterStateFromOverlap = false;
        SetWaterState(false, WaterLevel, true);
        if (IsValid(Movement) && Movement->MovementMode == MOVE_Swimming)
        {
            Movement->StopMovementImmediately();
            Movement->DisableMovement();
        }
    }
}

FVector ACharacterController::GetBottomLocation()
{
    const FVector Location = GetActorLocation();
    const UCapsuleComponent* Capsule = GetCapsuleComponent();
    const float HalfHeight = IsValid(Capsule) ? Capsule->GetScaledCapsuleHalfHeight() : 0.0f;
    // Move only the Z value down by half the capsule height.
    return Location - GetActorUpVector() * HalfHeight;
}

void ACharacterController::SetFirstPersonEnabled(bool bEnabled)
{
    if (!IsValid(SpringArm) || !IsValid(FollowCamera))
    {
        return;
    }

    if (!bFirstPersonMode && AimCameraAlpha <= KINDA_SMALL_NUMBER)
    {
        SavedThirdPersonArmLength = SpringArm->TargetArmLength > 1.0f ? SpringArm->TargetArmLength : SavedThirdPersonArmLength;
        SavedThirdPersonSocketOffset = SpringArm->SocketOffset;
    }

    if (USkeletalMeshComponent* MeshComp = GetMesh())
    {
        if (bEnabled && !bFirstPersonMode)
        {
            MeshComp->HandleExistingParallelEvaluationTask(true, true);
            SavedFirstPersonTickOption = MeshComp->VisibilityBasedAnimTickOption;
            bSavedFirstPersonUpdateRate = MeshComp->bEnableUpdateRateOptimizations;
        }
        if (bEnabled)
        {
            // OwnerNoSee must not stop physics-to-bone blending or animation notifies.
            MeshComp->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
            MeshComp->bEnableUpdateRateOptimizations = false;
        }
        else if (bFirstPersonMode)
        {
            MeshComp->VisibilityBasedAnimTickOption = SavedFirstPersonTickOption;
            MeshComp->bEnableUpdateRateOptimizations = bSavedFirstPersonUpdateRate;
        }
    }
    bFirstPersonPhysicsView = false;
    bHasValidFirstPersonView = false;
    FirstPersonPostRagdollBlendRemaining = 0.0f;
    AimCameraAlpha = 0.0f;
    bFirstPersonMode = bEnabled;
    if (bFirstPersonMode)
    {
        SpringArm->TargetArmLength = 0.0f;
        SpringArm->SocketOffset = FVector(0.0f, 0.0f, 0.0f);
        FollowCamera->SetRelativeLocation(FVector::ZeroVector);
        if (USkeletalMeshComponent* MeshComp = GetMesh())
        {
            MeshComp->SetOwnerNoSee(true);
        }
    }
    else
    {
        SpringArm->TargetArmLength = SavedThirdPersonArmLength;
        SpringArm->SocketOffset = SavedThirdPersonSocketOffset;
        FollowCamera->SetRelativeLocation(FVector::ZeroVector);
        if (USkeletalMeshComponent* MeshComp = GetMesh())
        {
            MeshComp->SetOwnerNoSee(false);
        }
    }
}

void ACharacterController::ToggleFirstPersonMode()
{
    SetFirstPersonEnabled(!bFirstPersonMode);
}



bool ACharacterController::CanPlayFootstep() const
{
    const UWorld* World = GetWorld();
    const USkeletalMeshComponent* FootstepMesh = GetMesh();
    const UCharacterMovementComponent* Move = GetCharacterMovement();
    return IsValid(World) && World->IsGameWorld() && World->GetNetMode() != NM_DedicatedServer
        && HasActorBegunPlay() && !IsActorBeingDestroyed()
        && IsValid(FootstepMesh) && IsValid(FootstepMesh->GetSkeletalMeshAsset()) && !FootstepMesh->bPauseAnims
        && IsValid(Move) && Move->IsActive() && Move->IsMovingOnGround()
        && (!IsValid(Component.Get()) || !Component->IsRagdollTransitionInProgress());
}

void ACharacterController::ResetFootstepRequests()
{
    ++FootstepGeneration;
    for (int32 Index = 0; Index < 2; ++Index)
    {
        bFootstepPending[Index] = false;
        LastFootstepFrame[Index] = MAX_uint64;
    }
}

void ACharacterController::TriggerFootstepTrace(EControllerHand FootSide)
{
    if (!IsInGameThread() || !CanPlayFootstep()) return;
    if (FootSide != EControllerHand::Left && FootSide != EControllerHand::Right) return;
    const int32 Index = FootSide == EControllerHand::Left ? 0 : 1;
    // Blend-space/montage notifies and legacy BP calls can describe the same contact.
    if (bFootstepPending[Index] || LastFootstepFrame[Index] == GFrameCounter) return;

    USkeletalMeshComponent* FootstepMesh = GetMesh();
    if (!IsValid(FootstepMesh)) return;
    const FName BoneName = Index == 0 ? FName(BONE_LEFT_FOOT) : FName(BONE_RIGHT_FOOT);
    if (!FootstepMesh->DoesSocketExist(BoneName)) return; // Never trace from the mesh origin for a missing foot.
    const UCharacterMovementComponent* MoveComp = GetCharacterMovement();
    const FVector Up = IsValid(MoveComp) ? -MoveComp->GetGravityDirection() : FVector::UpVector;
    const FVector Start = FootstepMesh->GetSocketLocation(BoneName) + Up * 10.0f;
    const FVector End = Start - Up * 50.0f;
    if (Start.ContainsNaN() || End.ContainsNaN()) return;

    FCollisionQueryParams Params(SCENE_QUERY_STAT(V3DFootstep), true, this);
    Params.bReturnPhysicalMaterial = true;
    Params.bReturnFaceIndex = true;
    const uint64 Token = FootstepGeneration;
    const TWeakObjectPtr<USkeletalMesh> Asset(FootstepMesh->GetSkeletalMeshAsset());
    FTraceDelegate Delegate;
    Delegate.BindWeakLambda(this, [this, Token, Index, Asset](const FTraceHandle& Handle, FTraceDatum& Data)
    {
        if (Token != FootstepGeneration) return;
        bFootstepPending[Index] = false;
        if (!CanPlayFootstep() || !Asset.IsValid() || !IsValid(GetMesh()) || GetMesh()->GetSkeletalMeshAsset() != Asset.Get()) return;
        OnFootstepTraceCompleted(Handle, Data);
    });
    bFootstepPending[Index] = true;
    LastFootstepFrame[Index] = GFrameCounter;
    UWorld* FootstepWorld = GetWorld();
    if (!FootstepWorld) { bFootstepPending[Index] = false; return; }
    FTraceHandle Handle = FootstepWorld->AsyncLineTraceByChannel(EAsyncTraceType::Single,
        Start, End, ECC_Visibility, Params, FCollisionResponseParams::DefaultResponseParam, &Delegate);
    if (!Handle.IsValid()) bFootstepPending[Index] = false;
}

void ACharacterController::OnFootstepTraceCompleted(const FTraceHandle& TraceHandle, FTraceDatum& TraceDatum)
{
    // Nothing was hit, so there is no surface to resolve.
    if (!CanPlayFootstep() || TraceDatum.OutHits.IsEmpty()) return;

    const FHitResult& HitResult = TraceDatum.OutHits[0];
    if (!HitResult.bBlockingHit || HitResult.ImpactPoint.ContainsNaN()) return;

    UWorld* FootstepWorldCheck = GetWorld();
    UWorldEnvironmentSubsystem* EnvWater = FootstepWorldCheck ? FootstepWorldCheck->GetSubsystem<UWorldEnvironmentSubsystem>() : nullptr;
    float WaterLevelAtFoot = 0.0f;
    if (AWaterActor::FindWaterLevelAtLocationStrict(this, HitResult.ImpactPoint, WaterLevelAtFoot)
        && WaterLevelAtFoot > static_cast<float>(HitResult.ImpactPoint.Z) + 4.0f)
    {
        const float WaterDepthCm = WaterLevelAtFoot - static_cast<float>(HitResult.ImpactPoint.Z);
        const float DepthAlpha = FMath::Clamp(WaterDepthCm / 90.0f, 0.15f, 1.0f);
        const float SpeedAlpha = FMath::Clamp(static_cast<float>(GetVelocity().Size2D()) / 420.0f, 0.2f, 1.0f);
        const FVector WaterSurfacePos(HitResult.ImpactPoint.X, HitResult.ImpactPoint.Y, static_cast<double>(WaterLevelAtFoot));
        if (IsValid(EnvWater))
        {
            EnvWater->PlayWaterWadeStep(WaterSurfacePos, SpeedAlpha, DepthAlpha, this);
        }
        // In knee-deep or deeper water, let the water-wade splash replace the dry ground step.
        if (WaterDepthCm >= 25.0f)
        {
            return;
        }
    }

    if (UWorldSurfaceSubsystem* Surfaces = UWorldSurfaceSubsystem::Get(this))
        if (Surfaces->PlayFootstep(HitResult, this)) return;


    UWorld* FootstepWorld = GetWorld();
    auto* Environment = FootstepWorld ? FootstepWorld->GetSubsystem<UWorldEnvironmentSubsystem>() : nullptr;
    // 2. Resolve the physical material weak pointer from the hit result.
    if (HitResult.PhysMaterial.IsValid())
    {
        UPhysicalMaterial* HitPhysMat = HitResult.PhysMaterial.Get();
        if (IsValid(HitPhysMat))
        {
            UV3DSimulatorAssetRegistry* Registry =
                UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
            if (!IsValid(Registry))
            {
                if (Environment) Environment->PlayDefaultFootstep(HitResult.ImpactPoint, this);
                return;
            }

            const FSoftObjectPath HitMaterialPath(HitPhysMat);
            const FString HitAssetName = HitPhysMat->GetName();
            FString LogicalSurfaceName;
            if (const UWorldSurfaceSubsystem* Surfaces = UWorldSurfaceSubsystem::Get(this))
            {
                const FName Resolved = Surfaces->ResolveSurfaceName(HitPhysMat);
                if (!Resolved.IsNone()) LogicalSurfaceName = Resolved.ToString();
            }
            const FString LogicalLower = LogicalSurfaceName.ToLower();
            const FString LogicalPm = LogicalLower.IsEmpty() ? FString() : (TEXT("pm_") + LogicalLower);
            const FV3DSimulatorFootstepBinding* Binding = Registry->AudioDefaults.Footsteps.FindByPredicate(
                [&HitMaterialPath, &HitAssetName, &LogicalLower, &LogicalPm](const FV3DSimulatorFootstepBinding& Candidate)
                {
                    if (Candidate.PhysicalMaterial.IsNull()) return false;
                    if (Candidate.PhysicalMaterial.ToSoftObjectPath() == HitMaterialPath) return true;
                    const FString AssetName = Candidate.PhysicalMaterial.GetAssetName();
                    if (AssetName.Equals(HitAssetName, ESearchCase::IgnoreCase)) return true;
                    if (!LogicalLower.IsEmpty())
                    {
                        const FString AssetLower = AssetName.ToLower();
                        return AssetLower == LogicalLower || AssetLower == LogicalPm || AssetLower.EndsWith(TEXT("_") + LogicalLower);
                    }
                    return false;
                });
            if (!Binding)
            {
                if (Environment) Environment->PlayDefaultFootstep(HitResult.ImpactPoint, this);
                return;
            }

            TArray<USoundBase*, TInlineAllocator<16>> ReadySounds;
            for (const auto& Candidate : Binding->Sounds)
            {
                if (Candidate.IsNull()) continue;
                USoundBase* Loaded = Candidate.Get();
                if (!IsValid(Loaded)) Loaded = Candidate.LoadSynchronous();
                if (IsValid(Loaded)) ReadySounds.AddUnique(Loaded);
            }
            if (USoundBase* Sound = ReadySounds.IsEmpty() ? nullptr : ReadySounds[FMath::RandHelper(ReadySounds.Num())])
            {
                if (Environment) Environment->PlayFootstepSound(Sound, HitResult.ImpactPoint, 1.f, Binding->bLoop, this, HitPhysMat);
            }
            else if (Environment) Environment->PlayDefaultFootstep(HitResult.ImpactPoint, this);

            if (UNiagaraSystem* Effect = Binding->Effect.Get())
            {
                UNiagaraFunctionLibrary::SpawnSystemAtLocation(
                    this, Effect, HitResult.ImpactPoint, HitResult.ImpactNormal.Rotation());
            }
        }
    }
    else
    {
        if (Environment) Environment->PlayDefaultFootstep(HitResult.ImpactPoint, this);
        // Fallback for surfaces that have collision but no physical material, such as default footsteps.
        UE_LOG(LogTemp, Verbose, TEXT("Footstep trace hit a collider, but no PhysMaterial is assigned."));
    }
}

void ACharacterController::CalcCamera(float DeltaTime, FMinimalViewInfo& OutResult)
{
    Super::CalcCamera(DeltaTime, OutResult);
    USkeletalMeshComponent* MeshComp = GetMesh();
    if (!bFirstPersonMode || !IsValid(MeshComp))
    {
        bFirstPersonPhysicsView = false;
        FirstPersonPostRagdollBlendRemaining = 0.0f;
        return;
    }
    const bool bPhysicsPose = IsValid(Component) && Component->IsRagdollTransitionInProgress();
    const FName Socket = MeshComp->DoesSocketExist(FirstPersonHeadSocket)
        ? FirstPersonHeadSocket : FName(BONE_HIPS);
    if (!MeshComp->DoesSocketExist(Socket)) return;
    const FMinimalViewInfo FallbackView = OutResult;
    const FTransform Head = MeshComp->GetSocketTransform(Socket, RTS_World);
    // A bad physics pose must not propagate through the camera into view-dependent
    // streaming, traces or the audio listener. Keep the last finite first-person view.
    if (Head.ContainsNaN() || !Head.IsRotationNormalized() || FirstPersonEyeOffset.ContainsNaN()
        || GetControlRotation().ContainsNaN())
    {
        if (bHasValidFirstPersonView)
        {
            OutResult.Location = LastValidFirstPersonLocation;
            OutResult.Rotation = LastValidFirstPersonRotation;
        }
        bFirstPersonPhysicsView = false;
        return;
    }
    const float SafeDt = FMath::Clamp(DeltaTime, 0.0f, 0.1f);
    OutResult.Location = Head.TransformPosition(FirstPersonEyeOffset);
    if (bPhysicsPose)
    {
        FirstPersonPostRagdollBlendRemaining = 0.0f;
        if (!bFirstPersonPhysicsView)
        {
            const FRotator EntryRot = bHasValidFirstPersonView ? LastValidFirstPersonRotation : GetControlRotation();
            FirstPersonEntryControl = EntryRot.Quaternion();
            FirstPersonHeadToView = Head.GetRotation().Inverse() * FirstPersonEntryControl;
            OutResult.Rotation = (Head.GetRotation() * FirstPersonHeadToView).GetNormalized().Rotator();
        }
        else
        {
            // Lock manual camera rotation during first-person ragdoll and follow the physical head smoothly.
            const FQuat TargetQuat = (Head.GetRotation() * FirstPersonHeadToView).GetNormalized();
            const FQuat CurrentQuat = bHasValidFirstPersonView ? LastValidFirstPersonRotation.Quaternion() : TargetQuat;
            const float Alpha = SafeDt > UE_SMALL_NUMBER ? FMath::Clamp(1.0f - FMath::Exp(-18.0f * SafeDt), 0.0f, 1.0f) : 1.0f;
            OutResult.Rotation = FQuat::Slerp(CurrentQuat, TargetQuat, Alpha).GetNormalized().Rotator();
        }
    }
    else
    {
        if (bFirstPersonPhysicsView && bHasValidFirstPersonView)
        {
            // Preserve the exit viewing direction (zeroing physical roll) so the camera does not snap on recovery.
            if (AController* PawnController = GetController())
            {
                const FRotator ExitRot = LastValidFirstPersonRotation.GetNormalized();
                const FRotator SyncedControl(FMath::Clamp(ExitRot.Pitch, -85.0, 85.0), ExitRot.Yaw, 0.0);
                PawnController->SetControlRotation(SyncedControl);
            }
            FirstPersonPostRagdollBlendRemaining = 0.25f;
        }

        const FRotator TargetControl = GetControlRotation();
        if (bHasValidFirstPersonView && SafeDt > UE_SMALL_NUMBER && FirstPersonPostRagdollBlendRemaining > 0.0f)
        {
            FirstPersonPostRagdollBlendRemaining = FMath::Max(0.0f, FirstPersonPostRagdollBlendRemaining - SafeDt);
            OutResult.Rotation = FMath::RInterpTo(LastValidFirstPersonRotation, TargetControl, SafeDt, 10.0f);
        }
        else
        {
            // Track manual first-person look 1:1 with ControlRotation so fast flicks never wrap or reverse.
            OutResult.Rotation = TargetControl;
        }
    }
    bFirstPersonPhysicsView = bPhysicsPose;
    if (!OutResult.Location.ContainsNaN() && !OutResult.Rotation.ContainsNaN())
    {
        LastValidFirstPersonLocation = OutResult.Location;
        LastValidFirstPersonRotation = OutResult.Rotation;
        bHasValidFirstPersonView = true;
    }
    else
    {
        OutResult = FallbackView;
        if (bHasValidFirstPersonView)
        {
            OutResult.Location = LastValidFirstPersonLocation;
            OutResult.Rotation = LastValidFirstPersonRotation;
        }
        bFirstPersonPhysicsView = false;
    }
}

UAnimSequence* ACharacterController::GetModelAnimation(FName ClipName) const
{
    const auto* Found=RuntimeModelAnimations.Find(ClipName);
    return Found?Found->Get():nullptr;
}

void ACharacterController::ApplyAuthoredBlendShapes(
    const TMap<FString, float>& InDefaults,
    const TMap<FString, TMap<FString, float>>& InEvents)
{
    AuthoredBlendShapeDefaults = InDefaults;
    AuthoredBlendShapeEvents = InEvents;
    BlendShapeTargetWeights.Reset();
    BlendShapeCurrentWeights.Reset();
    bBlendShapeTransitionActive = false;
    BlendShapeInterpSpeed = 0.0f;

    USkeletalMeshComponent* SkelMesh = GetMesh();
    if (IsValid(SkelMesh))
    {
        SkelMesh->ClearMorphTargets();
    }
    for (const TPair<FString, float>& Pair : AuthoredBlendShapeDefaults)
    {
        if (!Pair.Key.IsEmpty())
        {
            SetBlendShapeWeight(FName(*Pair.Key), Pair.Value, 0.0f);
        }
    }
}

bool ACharacterController::SetBlendShapeWeight(const FName MorphName, const float Weight, const float BlendDuration)
{
    if (MorphName.IsNone()) return false;
    USkeletalMeshComponent* SkelMesh = GetMesh();
    if (!IsValid(SkelMesh) || !IsValid(SkelMesh->GetSkeletalMeshAsset())) return false;

    const float Clamped = FMath::IsFinite(Weight) ? FMath::Clamp(Weight, 0.0f, 1.0f) : 0.0f;
    if (BlendDuration <= KINDA_SMALL_NUMBER)
    {
        BlendShapeTargetWeights.Add(MorphName, Clamped);
        BlendShapeCurrentWeights.Add(MorphName, Clamped);
        SkelMesh->SetMorphTarget(MorphName, Clamped, /*bRemoveZeroWeight=*/true);
        return true;
    }

    if (!BlendShapeCurrentWeights.Contains(MorphName))
    {
        BlendShapeCurrentWeights.Add(MorphName, SkelMesh->GetMorphTarget(MorphName));
    }
    BlendShapeTargetWeights.Add(MorphName, Clamped);
    BlendShapeInterpSpeed = FMath::Max(1.0f / FMath::Max(BlendDuration, 0.01f), 0.5f);
    bBlendShapeTransitionActive = true;
    return true;
}

float ACharacterController::GetBlendShapeWeight(const FName MorphName) const
{
    if (MorphName.IsNone()) return 0.0f;
    if (const float* Found = BlendShapeCurrentWeights.Find(MorphName))
    {
        return *Found;
    }
    const USkeletalMeshComponent* SkelMesh = GetMesh();
    return IsValid(SkelMesh) ? SkelMesh->GetMorphTarget(MorphName) : 0.0f;
}

TArray<FString> ACharacterController::GetAvailableBlendShapeNames() const
{
    TArray<FString> Names;
    const USkeletalMeshComponent* SkelMesh = GetMesh();
    if (!IsValid(SkelMesh)) return Names;
    const USkeletalMesh* Asset = SkelMesh->GetSkeletalMeshAsset();
    if (!IsValid(Asset)) return Names;
    const TArray<TObjectPtr<UMorphTarget>>& Targets = Asset->GetMorphTargets();
    Names.Reserve(Targets.Num());
    for (const TObjectPtr<UMorphTarget>& MT : Targets)
    {
        if (IsValid(MT))
        {
            Names.Add(MT->GetName());
        }
    }
    return Names;
}

bool ACharacterController::ClearBlendShapes(const float BlendDuration)
{
    USkeletalMeshComponent* SkelMesh = GetMesh();
    if (!IsValid(SkelMesh)) return false;

    if (BlendDuration <= KINDA_SMALL_NUMBER)
    {
        BlendShapeTargetWeights.Reset();
        BlendShapeCurrentWeights.Reset();
        bBlendShapeTransitionActive = false;
        SkelMesh->ClearMorphTargets();
        return true;
    }

    for (TPair<FName, float>& Pair : BlendShapeTargetWeights)
    {
        Pair.Value = 0.0f;
    }
    for (const TPair<FName, float>& Cur : BlendShapeCurrentWeights)
    {
        BlendShapeTargetWeights.FindOrAdd(Cur.Key) = 0.0f;
    }
    BlendShapeInterpSpeed = FMath::Max(1.0f / FMath::Max(BlendDuration, 0.01f), 0.5f);
    bBlendShapeTransitionActive = !BlendShapeTargetWeights.IsEmpty();
    return true;
}

bool ACharacterController::TriggerBlendShapeEvent(const FString& EventName, const float BlendDuration)
{
    if (EventName.IsEmpty() || AuthoredBlendShapeEvents.IsEmpty()) return false;

    const TMap<FString, float>* Preset = AuthoredBlendShapeEvents.Find(EventName);
    if (!Preset)
    {
        for (const TPair<FString, TMap<FString, float>>& Pair : AuthoredBlendShapeEvents)
        {
            if (Pair.Key.Equals(EventName, ESearchCase::IgnoreCase))
            {
                Preset = &Pair.Value;
                break;
            }
        }
    }
    if (!Preset || Preset->IsEmpty()) return false;

    // Reset previously active weights that are not in the new preset back to defaults (or 0)
    for (const TPair<FName, float>& ActivePair : BlendShapeCurrentWeights)
    {
        const FString KeyStr = ActivePair.Key.ToString();
        if (!Preset->Contains(KeyStr))
        {
            const float* DefVal = AuthoredBlendShapeDefaults.Find(KeyStr);
            SetBlendShapeWeight(ActivePair.Key, DefVal ? *DefVal : 0.0f, BlendDuration);
        }
    }
    bool bApplied = false;
    for (const TPair<FString, float>& Pair : *Preset)
    {
        if (!Pair.Key.IsEmpty())
        {
            bApplied |= SetBlendShapeWeight(FName(*Pair.Key), Pair.Value, BlendDuration);
        }
    }
    return bApplied;
}

void ACharacterController::UpdateBlendShapeTransitions(const float DeltaSeconds)
{
    USkeletalMeshComponent* SkelMesh = GetMesh();
    if (!IsValid(SkelMesh) || !IsValid(SkelMesh->GetSkeletalMeshAsset()))
    {
        bBlendShapeTransitionActive = false;
        return;
    }

    if (!bBlendShapeTransitionActive) return;

    const float SafeDt = FMath::IsFinite(DeltaSeconds) ? FMath::Clamp(DeltaSeconds, 0.0f, 0.1f) : 0.0f;

    const float InterpSpeed = FMath::Max(BlendShapeInterpSpeed, 1.0f);
    bool bAnyRemaining = false;
    for (const TPair<FName, float>& TargetPair : BlendShapeTargetWeights)
    {
        float& Cur = BlendShapeCurrentWeights.FindOrAdd(TargetPair.Key);
        const float Next = FMath::FInterpConstantTo(Cur, TargetPair.Value, SafeDt, InterpSpeed);
        Cur = FMath::Clamp(Next, 0.0f, 1.0f);
        SkelMesh->SetMorphTarget(TargetPair.Key, Cur, /*bRemoveZeroWeight=*/true);
        if (!FMath::IsNearlyEqual(Cur, TargetPair.Value, 0.002f))
        {
            bAnyRemaining = true;
        }
        else if (Cur != TargetPair.Value)
        {
            Cur = TargetPair.Value;
            SkelMesh->SetMorphTarget(TargetPair.Key, Cur, /*bRemoveZeroWeight=*/true);
        }
    }
    bBlendShapeTransitionActive = bAnyRemaining;
}
