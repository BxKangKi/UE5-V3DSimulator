// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file InstancedEntitySubsystem.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Model/InstancedEntitySubsystem.h"
#include "System/V3DTransformInterpolation.h"
#include "System/WorldSurfaceSubsystem.h"
#include "Gravity/GravityFieldComponent.h"

#include "Async/ParallelFor.h"
#include "Misc/ScopeExit.h"
#include "Templates/UnrealTemplate.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/World.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Model/InstancedEntityRenderActor.h"
#include "System/GameUpdateSubSystem.h"
#include "System/WorldArchive.h"

namespace
{
    constexpr int32 ParallelInterpolationThreshold = 4;
    constexpr int32 ParallelPartTransformThreshold = 16;
    constexpr float PhysicsReactivateHysteresis = 0.85f;

    // Analytical critically-damped tracking spring evaluator for delta-time entity root smoothing.
    template <typename TWorkItem>
    static void StepEntityRootSpring(TWorkItem& Work)
    {
        const FV3DTransformSpringResult Step = FV3DTransformSpring::StepTransform(
            Work.CurrentRootTransform,
            Work.CurrentLinearVelocity,
            Work.CurrentAngularVelocity,
            Work.TargetRootTransform,
            Work.TargetLinearVelocity,
            Work.TargetAngularVelocity,
            Work.InterpolationSpeed,
            Work.TeleportDistance,
            Work.DeltaSeconds,
            true,
            Work.MaxFeedforwardDeltaTime);
        Work.ResultRootTransform = Step.Transform;
        Work.ResultLinearVelocity = Step.LinearVelocity;
        Work.ResultAngularVelocity = Step.AngularVelocity;
        Work.bAtTarget = Step.bAtTarget;
    }
}

UInstancedEntitySubsystem* UInstancedEntitySubsystem::Get(const UObject* WorldContextObject)
{
    if (!IsValid(WorldContextObject))
    {
        return nullptr;
    }

    UWorld* World = WorldContextObject->GetWorld();
    return World ? World->GetSubsystem<UInstancedEntitySubsystem>() : nullptr;
}

void UInstancedEntitySubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
    check(IsInGameThread());
    Super::Initialize(Collection);
    bDeinitializing = false;
    // Register lazily after the first successful entity registration.
}

void UInstancedEntitySubsystem::RegisterGameUpdate()
{
    check(IsInGameThread());
    if (GameUpdateHandle != INDEX_NONE)
    {
        return;
    }

    if (UGameUpdateSubSystem* GameUpdate = UGameUpdateSubSystem::Get(this))
    {
        TWeakObjectPtr<UInstancedEntitySubsystem> WeakThis(this);
        GameUpdateHandle = GameUpdate->RegisterUpdate(
            this,
            [WeakThis](const float DeltaSeconds)
            {
                if (UInstancedEntitySubsystem* StrongThis = WeakThis.Get())
                {
                    StrongThis->UpdateFromGameUpdate(DeltaSeconds);
                }
            },
            80);
    }
}

void UInstancedEntitySubsystem::UnregisterGameUpdate()
{
    check(IsInGameThread());
    if (GameUpdateHandle == INDEX_NONE)
    {
        return;
    }

    if (UGameUpdateSubSystem* GameUpdate = UGameUpdateSubSystem::Get(this))
    {
        GameUpdate->UnregisterUpdate(GameUpdateHandle);
    }
    GameUpdateHandle = INDEX_NONE;
}

void UInstancedEntitySubsystem::Deinitialize()
{
    check(IsInGameThread());
    bDeinitializing = true;

    UnregisterGameUpdate();

    TArray<int32> RegistrationIds;
    Registrations.GetKeys(RegistrationIds);
    for (const int32 RegistrationId : RegistrationIds)
    {
        UnregisterEntity(RegistrationId);
    }

    auto RemainingRenderActors = MoveTemp(RenderActors);
    RenderActors.Reset();
    for (TPair<FString, TObjectPtr<AInstancedEntityRenderActor>>& Pair : RemainingRenderActors)
    {
        if (AInstancedEntityRenderActor* Actor = Pair.Value.Get(); IsValid(Actor))
        {
            Actor->ReleaseRuntimeResources();
            Actor->Destroy();
        }
    }
    RenderActors.Empty();
    ResourceStates.Empty();
    Registrations.Empty();
    ScratchInvalidRegistrationIds.Empty();
    ScratchObserverLocations.Empty();
    ScratchRegistrationIds.Empty();
    ScratchWorkItems.Empty();
    ScratchPartWorkItems.Empty();

    Super::Deinitialize();
}

FString UInstancedEntitySubsystem::MakeResourceKey(const FString& ModelReference) const
{
    FGuid ModelUUID;
    return FGWorldArchive::ParseModelReference(ModelReference, ModelUUID)
        ? FGWorldArchive::MakeModelReference(ModelUUID)
        : FString();
}

AInstancedEntityRenderActor* UInstancedEntitySubsystem::GetOrCreateRenderActor(const FString& ResourceKey)
{
    if (ResourceKey.IsEmpty())
    {
        return nullptr;
    }

    if (TObjectPtr<AInstancedEntityRenderActor>* Existing = RenderActors.Find(ResourceKey))
    {
        if (IsValid(Existing->Get()))
        {
            return Existing->Get();
        }
        RenderActors.Remove(ResourceKey);
    }

    UWorld* World = GetWorld();
    if (!World)
    {
        return nullptr;
    }

    FActorSpawnParameters SpawnParameters;
    SpawnParameters.ObjectFlags |= RF_Transient;
    SpawnParameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
    AInstancedEntityRenderActor* Actor = World->SpawnActor<AInstancedEntityRenderActor>(
        AInstancedEntityRenderActor::StaticClass(),
        FTransform::Identity,
        SpawnParameters);
    if (!IsValid(Actor))
    {
        return nullptr;
    }

    Actor->InitializeResource(ResourceKey);
    RenderActors.Add(ResourceKey, Actor);
    ResourceStates.FindOrAdd(ResourceKey);
    return Actor;
}

int32 UInstancedEntitySubsystem::RegisterEntity(
    const FString& ModelReference,
    AActor* Owner,
    UPrimitiveComponent* PhysicsRoot,
    const TArray<FInstancedEntityMeshPart>& MeshParts,
    const FInstancedEntityRegistrationOptions& Options,
    const FBox& LocalBounds)
{
    check(IsInGameThread());

    if (bDeinitializing || !IsValid(Owner) || Owner->IsActorBeingDestroyed() || MeshParts.Num() == 0
        || !FMath::IsFinite(Options.InterpolationSpeed) || !FMath::IsFinite(Options.TeleportDistance)
        || !FMath::IsFinite(Options.MidDistance) || !FMath::IsFinite(Options.PhysicsSuspendDistance)
        || !FMath::IsFinite(Options.EndCullDistance) || !FMath::IsFinite(Options.MidUpdateInterval)
        || !FMath::IsFinite(Options.FarUpdateInterval))
    {
        return INDEX_NONE;
    }

    const FString ResourceKey = MakeResourceKey(ModelReference);
    if (ResourceKey.IsEmpty())
    {
        UE_LOG(LogTemp, Warning,
            TEXT("InstancedEntitySubsystem: non-.v3d model reference rejected. Reference=%s"),
            *ModelReference);
        return INDEX_NONE;
    }

    // Validate the complete descriptor first. Part order is a public contract used by vehicles to
    // update wheel transforms, so registration is all-or-nothing rather than silently compacting it.
    for (const FInstancedEntityMeshPart& Part : MeshParts)
    {
        if (Part.MeshKey == INDEX_NONE || !IsValid(Part.Mesh) || Part.LocalTransform.ContainsNaN() || !Part.LocalTransform.GetRotation().IsNormalized())
        {
            return INDEX_NONE;
        }
    }

    AInstancedEntityRenderActor* RenderActor = GetOrCreateRenderActor(ResourceKey);
    if (!IsValid(RenderActor))
    {
        return INDEX_NONE;
    }

    const FTransform RootTransform = IsValid(PhysicsRoot)
        ? PhysicsRoot->GetComponentTransform()
        : Owner->GetActorTransform();
    if (RootTransform.ContainsNaN())
    {
        ReleaseResourceIfUnused(ResourceKey);
        return INDEX_NONE;
    }

    FEntityRegistration Registration;
    // Avoid signed overflow and reusing a live/removing registration on long sessions.
    do
    {
        Registration.Id = NextRegistrationId;
        NextRegistrationId = NextRegistrationId == MAX_int32 ? 1 : NextRegistrationId + 1;
    } while (Registrations.Contains(Registration.Id) || UnregisteringIds.Contains(Registration.Id));
    Registration.ResourceKey = ResourceKey;
    Registration.Owner = Owner;
    Registration.PhysicsRoot = PhysicsRoot;
    Registration.Options = Options;
    Registration.LastRootTransform = RootTransform;
    Registration.bOriginalSimulatePhysics = IsValid(PhysicsRoot) && PhysicsRoot->IsSimulatingPhysics();
    Registration.OriginalCollisionEnabled = IsValid(PhysicsRoot)
        ? PhysicsRoot->GetCollisionEnabled()
        : ECollisionEnabled::NoCollision;
    Registration.bRenderAtTarget = true;
    Registration.Parts.Reserve(MeshParts.Num());

    // Clamp in double precision before converting an authored distance to int32.
    const auto CullDistance = [](float Distance)
    {
        return FMath::RoundToInt32(FMath::Clamp(static_cast<double>(Distance), 0.0, static_cast<double>(MAX_int32)));
    };
    const int32 StartCullDistance = CullDistance(Options.MidDistance);
    const int32 EndCullDistance = FMath::Max(StartCullDistance,
        CullDistance(FMath::Max(Options.EndCullDistance, Options.PhysicsSuspendDistance)));

    for (const FInstancedEntityMeshPart& Part : MeshParts)
    {
        const FTransform WorldTransform = Part.LocalTransform * RootTransform;
        const int32 InstanceIndex = RenderActor->AddMeshInstance(
            Part.MeshKey,
            Part.Mesh,
            WorldTransform,
            StartCullDistance,
            EndCullDistance,
            Options.bEnableNearCameraFade);
        if (InstanceIndex == INDEX_NONE)
        {
            for (const FEntityPartBinding& AddedBinding : Registration.Parts)
            {
                RenderActor->RemoveMeshInstance(AddedBinding.MeshKey, AddedBinding.InstanceIndex);
            }
            RenderActor->FlushDirtyTransforms();
            ReleaseResourceIfUnused(ResourceKey);
            return INDEX_NONE;
        }

        FEntityPartBinding& Binding = Registration.Parts.AddDefaulted_GetRef();
        Binding.MeshKey = Part.MeshKey;
        Binding.InstanceIndex = InstanceIndex;
        Binding.LocalTransform = Part.LocalTransform;
        Binding.RenderWorldTransform = WorldTransform;
    }
    RenderActor->FlushDirtyTransforms();

    if (UWorldSurfaceSubsystem* Surfaces = UWorldSurfaceSubsystem::Get(this))
        Surfaces->ApplyToPrimitive(PhysicsRoot);

    if (Options.bStoreAsEntityTemplate)
    {
        FResourceState& ResourceState = ResourceStates.FindOrAdd(ResourceKey);
        if (ResourceState.EntityTemplateParts.Num() == 0)
        {
            ResourceState.EntityTemplateParts.Reserve(Registration.Parts.Num());
            for (const FEntityPartBinding& Binding : Registration.Parts)
            {
                FEntityTemplatePart& TemplatePart = ResourceState.EntityTemplateParts.AddDefaulted_GetRef();
                TemplatePart.MeshKey = Binding.MeshKey;
                TemplatePart.LocalTransform = Binding.LocalTransform;
            }
            ResourceState.EntityTemplateBounds = LocalBounds;
        }
    }

    if (Options.bStoreAsVehicleTemplate)
    {
        FResourceState& ResourceState = ResourceStates.FindOrAdd(ResourceKey);
        if (ResourceState.VehicleTemplateParts.Num() == 0)
        {
            ResourceState.VehicleTemplateParts.Reserve(Registration.Parts.Num());
            for (const FEntityPartBinding& Binding : Registration.Parts)
            {
                FEntityTemplatePart& TemplatePart = ResourceState.VehicleTemplateParts.AddDefaulted_GetRef();
                TemplatePart.MeshKey = Binding.MeshKey;
                TemplatePart.LocalTransform = Binding.LocalTransform;
            }
        }
    }

    const int32 RegistrationId = Registration.Id;
    Registrations.Add(RegistrationId, MoveTemp(Registration));
    RegisterGameUpdate();
    return RegistrationId;
}


bool UInstancedEntitySubsystem::TryGetEntityTemplateMeshParts(
    const FString& ModelReference,
    TArray<FInstancedEntityMeshPart>& OutParts,
    FBox& OutLocalBounds) const
{
    check(IsInGameThread());
    OutParts.Reset();
    OutLocalBounds.Init();

    const FString ResourceKey = MakeResourceKey(ModelReference);
    const FResourceState* ResourceState = ResourceStates.Find(ResourceKey);
    const TObjectPtr<AInstancedEntityRenderActor>* RenderActorPtr = RenderActors.Find(ResourceKey);
    AInstancedEntityRenderActor* RenderActor = RenderActorPtr ? RenderActorPtr->Get() : nullptr;
    if (!ResourceState || ResourceState->EntityTemplateParts.Num() == 0 || !IsValid(RenderActor))
    {
        return false;
    }

    OutParts.Reserve(ResourceState->EntityTemplateParts.Num());
    for (const FEntityTemplatePart& TemplatePart : ResourceState->EntityTemplateParts)
    {
        UStaticMesh* Mesh = RenderActor->FindMesh(TemplatePart.MeshKey);
        if (!IsValid(Mesh))
        {
            OutParts.Reset();
            return false;
        }
        FInstancedEntityMeshPart& Part = OutParts.AddDefaulted_GetRef();
        Part.MeshKey = TemplatePart.MeshKey;
        Part.Mesh = Mesh;
        Part.LocalTransform = TemplatePart.LocalTransform;
    }
    OutLocalBounds = ResourceState->EntityTemplateBounds;
    return OutParts.Num() > 0;
}

int32 UInstancedEntitySubsystem::RegisterEntityFromEntityTemplate(
    const FString& ModelReference,
    AActor* Owner,
    UPrimitiveComponent* PhysicsRoot,
    const FInstancedEntityRegistrationOptions& Options,
    FBox& OutLocalBounds)
{
    check(IsInGameThread());
    OutLocalBounds.Init();

    const FString ResourceKey = MakeResourceKey(ModelReference);
    const FResourceState* ResourceState = ResourceStates.Find(ResourceKey);
    const TObjectPtr<AInstancedEntityRenderActor>* RenderActorPtr = RenderActors.Find(ResourceKey);
    AInstancedEntityRenderActor* RenderActor = RenderActorPtr ? RenderActorPtr->Get() : nullptr;
    if (!ResourceState || ResourceState->EntityTemplateParts.Num() == 0 || !IsValid(RenderActor))
    {
        return INDEX_NONE;
    }

    TArray<FInstancedEntityMeshPart> MeshParts;
    MeshParts.Reserve(ResourceState->EntityTemplateParts.Num());
    for (const FEntityTemplatePart& TemplatePart : ResourceState->EntityTemplateParts)
    {
        UStaticMesh* Mesh = RenderActor->FindMesh(TemplatePart.MeshKey);
        if (!IsValid(Mesh))
        {
            return INDEX_NONE;
        }

        FInstancedEntityMeshPart& Part = MeshParts.AddDefaulted_GetRef();
        Part.MeshKey = TemplatePart.MeshKey;
        Part.Mesh = Mesh;
        Part.LocalTransform = TemplatePart.LocalTransform;
    }

    OutLocalBounds = ResourceState->EntityTemplateBounds;
    FInstancedEntityRegistrationOptions TemplateOptions = Options;
    TemplateOptions.bStoreAsEntityTemplate = false;
    return RegisterEntity(ModelReference, Owner, PhysicsRoot, MeshParts, TemplateOptions, OutLocalBounds);
}

int32 UInstancedEntitySubsystem::RegisterVehicleEntityFromTemplate(
    const FString& ModelReference,
    AActor* Owner,
    UPrimitiveComponent* PhysicsRoot,
    const FInstancedEntityRegistrationOptions& Options)
{
    check(IsInGameThread());

    const FString ResourceKey = MakeResourceKey(ModelReference);
    const FResourceState* ResourceState = ResourceStates.Find(ResourceKey);
    const TObjectPtr<AInstancedEntityRenderActor>* RenderActorPtr = RenderActors.Find(ResourceKey);
    AInstancedEntityRenderActor* RenderActor = RenderActorPtr ? RenderActorPtr->Get() : nullptr;
    if (!ResourceState
        || !ResourceState->bHasVehicleTemplateData
        || ResourceState->VehicleTemplateParts.Num() == 0
        || !ResourceState->VehicleTemplateData.HasConsistentWheelData()
        || !IsValid(RenderActor))
    {
        return INDEX_NONE;
    }

    TArray<FInstancedEntityMeshPart> MeshParts;
    MeshParts.Reserve(ResourceState->VehicleTemplateParts.Num());
    for (const FEntityTemplatePart& TemplatePart : ResourceState->VehicleTemplateParts)
    {
        UStaticMesh* Mesh = RenderActor->FindMesh(TemplatePart.MeshKey);
        if (!IsValid(Mesh))
        {
            return INDEX_NONE;
        }

        FInstancedEntityMeshPart& Part = MeshParts.AddDefaulted_GetRef();
        Part.MeshKey = TemplatePart.MeshKey;
        Part.Mesh = Mesh;
        Part.LocalTransform = TemplatePart.LocalTransform;
    }

    FInstancedEntityRegistrationOptions TemplateOptions = Options;
    TemplateOptions.bStoreAsEntityTemplate = false;
    TemplateOptions.bStoreAsVehicleTemplate = false;
    const FBox CombinedLocalBounds = ResourceState->VehicleTemplateData.CombinedLocalBounds;
    return RegisterEntity(
        ModelReference,
        Owner,
        PhysicsRoot,
        MeshParts,
        TemplateOptions,
        CombinedLocalBounds);
}

bool UInstancedEntitySubsystem::GetVehicleTemplateData(
    const FString& ModelReference,
    FInstancedVehicleTemplateData& OutTemplateData) const
{
    OutTemplateData = FInstancedVehicleTemplateData();
    const FString ResourceKey = MakeResourceKey(ModelReference);
    const FResourceState* ResourceState = ResourceStates.Find(ResourceKey);
    const TObjectPtr<AInstancedEntityRenderActor>* RenderActorPtr = RenderActors.Find(ResourceKey);
    if (!ResourceState
        || !ResourceState->bHasVehicleTemplateData
        || ResourceState->VehicleTemplateParts.Num() == 0
        || !ResourceState->VehicleTemplateData.HasConsistentWheelData()
        || !RenderActorPtr
        || !IsValid(RenderActorPtr->Get()))
    {
        return false;
    }

    for (const int32 WheelPartIndex : ResourceState->VehicleTemplateData.WheelPartIndices)
    {
        if (!ResourceState->VehicleTemplateParts.IsValidIndex(WheelPartIndex))
        {
            return false;
        }
    }

    OutTemplateData = ResourceState->VehicleTemplateData;
    return true;
}

bool UInstancedEntitySubsystem::StoreVehicleTemplateData(
    const FString& ModelReference,
    const FInstancedVehicleTemplateData& TemplateData)
{
    check(IsInGameThread());

    if (!TemplateData.HasConsistentWheelData())
    {
        return false;
    }

    const FString ResourceKey = MakeResourceKey(ModelReference);
    FResourceState* ResourceState = ResourceStates.Find(ResourceKey);
    if (!ResourceState || ResourceState->VehicleTemplateParts.Num() == 0)
    {
        return false;
    }

    for (const int32 WheelPartIndex : TemplateData.WheelPartIndices)
    {
        if (!ResourceState->VehicleTemplateParts.IsValidIndex(WheelPartIndex))
        {
            return false;
        }
    }

    ResourceState->VehicleTemplateData = TemplateData;
    ResourceState->bHasVehicleTemplateData = true;
    return true;
}

void UInstancedEntitySubsystem::UnregisterEntity(int32 RegistrationId)
{
    check(IsInGameThread());

    if (UnregisteringIds.Contains(RegistrationId)) return;
    UnregisteringIds.Add(RegistrationId);
    ON_SCOPE_EXIT { UnregisteringIds.Remove(RegistrationId); };
    FEntityRegistration* Registration = Registrations.Find(RegistrationId);
    if (!Registration)
    {
        return;
    }

    const FString ResourceKey = Registration->ResourceKey;
    if ((Registration->bPhysicsSuspended || Registration->bUpdatingPhysics) && Registration->Owner.IsValid())
    {
        // Finish restoration if unregistration happens inside a transition callback.
        Registration->bUpdatingPhysics = false;
        Registration->bPhysicsSuspended = true;
        UpdatePhysicsActivation(RegistrationId, true);
    }

    // Physics setters can broadcast overlaps/transforms and reallocate the registration map.
    Registration = Registrations.Find(RegistrationId);
    if (!Registration) return;
    TArray<FEntityPartBinding> Parts = MoveTemp(Registration->Parts);
    Registrations.Remove(RegistrationId);
    AInstancedEntityRenderActor* RenderActor = RenderActors.FindRef(ResourceKey).Get();
    if (IsValid(RenderActor))
    {
        for (const FEntityPartBinding& Binding : Parts)
        {
            if (Binding.MeshKey != INDEX_NONE && Binding.InstanceIndex != INDEX_NONE)
            {
                RenderActor->RemoveMeshInstance(Binding.MeshKey, Binding.InstanceIndex);
            }
        }
        RenderActor->FlushDirtyTransforms();
    }

    ReleaseResourceIfUnused(ResourceKey);
    if (Registrations.Num() == 0)
    {
        Registrations.Empty();
        UnregisterGameUpdate();
    }
}


bool UInstancedEntitySubsystem::UpdateEntityPartLocalTransform(
    int32 RegistrationId,
    int32 PartIndex,
    const FTransform& LocalTransform)
{
    check(IsInGameThread());
    if (LocalTransform.ContainsNaN() || !LocalTransform.GetRotation().IsNormalized())
    {
        return false;
    }

    FEntityRegistration* Registration = Registrations.Find(RegistrationId);
    if (!Registration || !Registration->Parts.IsValidIndex(PartIndex))
    {
        return false;
    }

    FEntityPartBinding& Binding = Registration->Parts[PartIndex];
    if (Binding.LocalTransform.Equals(LocalTransform, 0.001f))
    {
        return true;
    }

    Binding.LocalTransform = LocalTransform;
    ++Registration->Revision;
    // Keep distance-tier throttling intact. Near/always-relevant entities are due every frame,
    // while mid/far entities consume local animation changes at their configured cadence.
    Registration->bRenderAtTarget = false;
    return true;
}

bool UInstancedEntitySubsystem::UpdateEntityPartLocalTransforms(
    int32 RegistrationId,
    const TArray<FTransform>& LocalTransforms)
{
    check(IsInGameThread());

    FEntityRegistration* Registration = Registrations.Find(RegistrationId);
    if (!Registration || LocalTransforms.Num() != Registration->Parts.Num())
    {
        return false;
    }

    for (int32 Index = 0; Index < LocalTransforms.Num(); ++Index)
    {
        if (LocalTransforms[Index].ContainsNaN() || !LocalTransforms[Index].GetRotation().IsNormalized())
        {
            return false;
        }
    }

    bool bChanged = false;
    for (int32 Index = 0; Index < LocalTransforms.Num(); ++Index)
    {
        FEntityPartBinding& Binding = Registration->Parts[Index];
        if (!Binding.LocalTransform.Equals(LocalTransforms[Index], 0.001f))
        {
            Binding.LocalTransform = LocalTransforms[Index];
            bChanged = true;
        }
    }
    if (!bChanged)
    {
        return true;
    }

    ++Registration->Revision;
    // Do not bypass the distance-tier interval merely because an animated local part changed.
    Registration->bRenderAtTarget = false;
    return true;
}

void UInstancedEntitySubsystem::SetEntityAlwaysRelevant(int32 RegistrationId, bool bAlwaysRelevant)
{
    check(IsInGameThread());

    FEntityRegistration* Registration = Registrations.Find(RegistrationId);
    if (!Registration)
    {
        return;
    }

    if (Registration->Options.bAlwaysRelevant == bAlwaysRelevant)
    {
        return;
    }

    Registration->Options.bAlwaysRelevant = bAlwaysRelevant;
    ++Registration->Revision;
    Registration->bForceUpdate = true;
    if (bAlwaysRelevant)
    {
        UpdatePhysicsActivation(RegistrationId, true);
    }
}

void UInstancedEntitySubsystem::SetEntityNearCameraFade(
    const int32 RegistrationId,
    const bool bEnable,
    const float FadeDistanceOverride)
{
    check(IsInGameThread());

    FEntityRegistration* Registration = Registrations.Find(RegistrationId);
    if (!Registration)
    {
        return;
    }

    Registration->Options.bEnableNearCameraFade = bEnable;
    const TObjectPtr<AInstancedEntityRenderActor>* RenderActorPtr = RenderActors.Find(Registration->ResourceKey);
    AInstancedEntityRenderActor* RenderActor = RenderActorPtr ? RenderActorPtr->Get() : nullptr;
    if (!IsValid(RenderActor))
    {
        return;
    }

    TSet<int32> UpdatedMeshKeys;
    UpdatedMeshKeys.Reserve(Registration->Parts.Num());
    for (const FEntityPartBinding& Binding : Registration->Parts)
    {
        if (Binding.MeshKey == INDEX_NONE || UpdatedMeshKeys.Contains(Binding.MeshKey))
        {
            continue;
        }
        UpdatedMeshKeys.Add(Binding.MeshKey);
        RenderActor->SetMeshNearCameraFade(Binding.MeshKey, bEnable, FadeDistanceOverride);
    }
}

bool UInstancedEntitySubsystem::IsEntityPhysicsActive(int32 RegistrationId) const
{
    const FEntityRegistration* Registration = Registrations.Find(RegistrationId);
    return Registration && !Registration->bPhysicsSuspended;
}

UStaticMesh* UInstancedEntitySubsystem::FindSharedMesh(const FString& ModelReference, int32 MeshKey) const
{
    const FString ResourceKey = MakeResourceKey(ModelReference);
    const TObjectPtr<AInstancedEntityRenderActor>* ActorPtr = RenderActors.Find(ResourceKey);
    return ActorPtr && IsValid(ActorPtr->Get()) ? ActorPtr->Get()->FindMesh(MeshKey) : nullptr;
}

FTransform UInstancedEntitySubsystem::GetRegistrationRootTransform(const FEntityRegistration& Registration) const
{
    if (const UPrimitiveComponent* Primitive = Registration.PhysicsRoot.Get())
    {
        const FTransform Transform = Primitive->GetComponentTransform();
        return Transform.ContainsNaN() ? Registration.LastRootTransform : Transform;
    }

    if (const AActor* Owner = Registration.Owner.Get())
    {
        const FTransform Transform = Owner->GetActorTransform();
        return Transform.ContainsNaN() ? Registration.LastRootTransform : Transform;
    }

    return Registration.LastRootTransform;
}

void UInstancedEntitySubsystem::GatherObserverLocations(TArray<FVector>& OutLocations) const
{
    OutLocations.Reset();
    UWorld* World = GetWorld();
    if (!World)
    {
        return;
    }

    for (FConstPlayerControllerIterator Iterator = World->GetPlayerControllerIterator(); Iterator; ++Iterator)
    {
        const APlayerController* PlayerController = Iterator->Get();
        if (!IsValid(PlayerController))
        {
            continue;
        }

        if (IsValid(PlayerController->PlayerCameraManager))
        {
            OutLocations.Add(PlayerController->PlayerCameraManager->GetCameraLocation());
        }
        else if (const APawn* Pawn = PlayerController->GetPawn())
        {
            OutLocations.Add(Pawn->GetActorLocation());
        }
    }
}

float UInstancedEntitySubsystem::CalculateNearestObserverDistanceSquared(
    const FVector& Location,
    const TArray<FVector>& ObserverLocations) const
{
    if (ObserverLocations.Num() == 0)
    {
        return 0.0f;
    }

    float BestDistanceSquared = TNumericLimits<float>::Max();
    for (const FVector& ObserverLocation : ObserverLocations)
    {
        BestDistanceSquared = FMath::Min(BestDistanceSquared, FVector::DistSquared(Location, ObserverLocation));
    }
    return BestDistanceSquared;
}

UInstancedEntitySubsystem::EDistanceTier UInstancedEntitySubsystem::ResolveDistanceTier(
    const FEntityRegistration& Registration,
    float DistanceSquared) const
{
    if (Registration.Options.bAlwaysRelevant)
    {
        return EDistanceTier::Near;
    }

    const float MidDistance = FMath::Max(0.0f, Registration.Options.MidDistance);
    const float FarDistance = FMath::Max(MidDistance, Registration.Options.PhysicsSuspendDistance);
    if (DistanceSquared <= FMath::Square(MidDistance))
    {
        return EDistanceTier::Near;
    }
    if (DistanceSquared <= FMath::Square(FarDistance))
    {
        return EDistanceTier::Mid;
    }
    return EDistanceTier::Far;
}

float UInstancedEntitySubsystem::ResolveUpdateInterval(
    const FEntityRegistration& Registration,
    float DistanceSquared) const
{
    if (Registration.Options.bAlwaysRelevant)
    {
        return 0.0f;
    }

    const float NearDist = FMath::Max(0.0f, Registration.Options.MidDistance);
    const float FarDist = FMath::Max(NearDist + 1.0f, Registration.Options.PhysicsSuspendDistance);
    if (DistanceSquared <= FMath::Square(NearDist))
    {
        return 0.0f;
    }

    const float FarInterval = FMath::Max(
        FMath::Max(0.0f, Registration.Options.MidUpdateInterval),
        FMath::Max(0.0f, Registration.Options.FarUpdateInterval));
    if (DistanceSquared >= FMath::Square(FarDist))
    {
        return FarInterval;
    }

    // Continuously stretch tick delta interval with distance using smooth quadratic easing.
    const float Dist = FMath::Sqrt(DistanceSquared);
    const float Alpha = FMath::Clamp((Dist - NearDist) / (FarDist - NearDist), 0.0f, 1.0f);
    return FMath::Lerp(0.0f, FarInterval, Alpha * Alpha);
}

void UInstancedEntitySubsystem::UpdatePhysicsActivation(int32 RegistrationId, bool bShouldBeActive)
{
    FEntityRegistration* Registration = Registrations.Find(RegistrationId);
    if (!Registration || Registration->bUpdatingPhysics || !Registration->Options.bDynamic
        || !Registration->Options.bAllowPhysicsDistanceDeactivation
        || Registration->bPhysicsSuspended == !bShouldBeActive) return;
    UPrimitiveComponent* Primitive = Registration->PhysicsRoot.Get();
    if (!IsValid(Primitive)) return;

    Registration->bUpdatingPhysics = true;
    ON_SCOPE_EXIT
    {
        if (FEntityRegistration* Current = Registrations.Find(RegistrationId)) Current->bUpdatingPhysics = false;
    };
    const auto StillRegistered = [this, RegistrationId, Primitive]()
    {
        const FEntityRegistration* Current = Registrations.Find(RegistrationId);
        return Current && Current->Owner.IsValid() && IsValid(Primitive)
            && Current->PhysicsRoot.Get() == Primitive;
    };
    if (!bShouldBeActive)
    {
        Registration->SuspendedWorldTransform = Primitive->GetComponentTransform();
        Registration->bOriginalSimulatePhysics = Primitive->IsSimulatingPhysics();
        Registration->OriginalCollisionEnabled = Primitive->GetCollisionEnabled();
        Registration->SuspendedLinearVelocity = Registration->bOriginalSimulatePhysics
            ? Primitive->GetPhysicsLinearVelocity() : FVector::ZeroVector;
        Registration->SuspendedAngularVelocity = Registration->bOriginalSimulatePhysics
            ? Primitive->GetPhysicsAngularVelocityInRadians() : FVector::ZeroVector;
    }
    // Copy only the small physics state. Never carry a TMap reference across a component setter.
    const FTransform Transform = Registration->SuspendedWorldTransform;
    const FVector LinearVelocity = Registration->SuspendedLinearVelocity;
    const FVector AngularVelocity = Registration->SuspendedAngularVelocity;
    const ECollisionEnabled::Type Collision = Registration->OriginalCollisionEnabled;
    const bool bSimulated = Registration->bOriginalSimulatePhysics;
    Registration->bPhysicsSuspended = !bShouldBeActive;
    Registration->bForceUpdate = true;
    Registration->bRenderAtTarget = false;
    ++Registration->Revision;

    if (bShouldBeActive)
    {
        Primitive->SetWorldTransform(Transform, false, nullptr, ETeleportType::TeleportPhysics);
        if (!StillRegistered()) return;
        Primitive->SetCollisionEnabled(Collision);
        if (!StillRegistered()) return;
        if (bSimulated)
        {
            Primitive->SetSimulatePhysics(true);
            if (!StillRegistered()) return;
            const FVector SafeLinVel = LinearVelocity.ContainsNaN() ? FVector::ZeroVector : LinearVelocity.GetClampedToMaxSize(12000.0);
            const FVector SafeAngVel = AngularVelocity.ContainsNaN() ? FVector::ZeroVector : AngularVelocity.GetClampedToMaxSize(30.0);
            Primitive->SetPhysicsLinearVelocity(SafeLinVel);
            if (!StillRegistered()) return;
            Primitive->SetPhysicsAngularVelocityInRadians(SafeAngVel);
        }
    }
    else
    {
        if (bSimulated) Primitive->SetSimulatePhysics(false);
        if (StillRegistered()) Primitive->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    }
}

void UInstancedEntitySubsystem::UpdateFromGameUpdate(float DeltaSeconds)
{
    check(IsInGameThread());
    if (bDeinitializing || bUpdatingEntities || !FMath::IsFinite(DeltaSeconds)) return;
    TGuardValue<bool> UpdateGuard(bUpdatingEntities, true);
    const float SafeDeltaSeconds = FMath::Clamp(DeltaSeconds, 0.0f, 1.0f);
    if (SafeDeltaSeconds <= 0.0f)
    {
        return;
    }

    ScratchInvalidRegistrationIds.Reset();
    ScratchObserverLocations.Reset();
    GatherObserverLocations(ScratchObserverLocations);

    ScratchWorkItems.Reset();
    if (ScratchWorkItems.Max() < Registrations.Num())
    {
        ScratchWorkItems.Reserve(Registrations.Num());
    }
    TArray<FEntityInterpolationWorkItem>& WorkItems = ScratchWorkItems;
    ElapsedClock += static_cast<double>(SafeDeltaSeconds);
    const UPhysicsSettings* PhysSettings = UPhysicsSettings::Get();
    const bool bAsyncPhysicsActive = PhysSettings && PhysSettings->bTickPhysicsAsync;
    const float AsyncFixedStep = (bAsyncPhysicsActive && FMath::IsFinite(PhysSettings->AsyncFixedTimeStepSize)
        && PhysSettings->AsyncFixedTimeStepSize > KINDA_SMALL_NUMBER)
        ? FMath::Clamp(PhysSettings->AsyncFixedTimeStepSize, 1.0f / 240.0f, 0.05f)
        : (1.0f / 60.0f);
    SmoothedDeltaSeconds = FMath::Lerp(SmoothedDeltaSeconds, FMath::Clamp(SafeDeltaSeconds, 0.001f, 0.12f), 0.10f);
    const float LowFpsRatio = bAsyncPhysicsActive
        ? FMath::Clamp((SmoothedDeltaSeconds - AsyncFixedStep) / (AsyncFixedStep * 2.0f), 0.0f, 1.0f)
        : 0.0f;
    // Bound spring stiffness gently only under severe frame drops so critically-damped tracking
    // never overshoots or stalls while remaining crisp at 30-240+ FPS.
    const float MaxLowFpsSpringSpeed = FMath::Clamp(
        1.35f / (2.421265f * FMath::Max(SmoothedDeltaSeconds, AsyncFixedStep)),
        10.0f,
        24.0f);
    const float StepDtCap = FMath::Clamp(FMath::Max(SmoothedDeltaSeconds * 1.5f, AsyncFixedStep * 2.0f), 0.004f, 0.10f);
    ScratchRegistrationIds.Reset();
    Registrations.GetKeys(ScratchRegistrationIds);
    for (const int32 RegistrationId : ScratchRegistrationIds)
    {
        FEntityRegistration* Current = Registrations.Find(RegistrationId);
        if (!Current) continue;
        FEntityRegistration& BeforePhysics = *Current;
        if (!BeforePhysics.Owner.IsValid())
        {
            ScratchInvalidRegistrationIds.Add(RegistrationId);
            continue;
        }

        if (!BeforePhysics.bGravityFieldResolved)
        {
            BeforePhysics.GravityField = BeforePhysics.Owner->FindComponentByClass<UGravityFieldComponent>();
            BeforePhysics.bGravityFieldResolved = true;
        }

        const FTransform RootTransform = GetRegistrationRootTransform(BeforePhysics);
        const float DistanceSquared = CalculateNearestObserverDistanceSquared(
            RootTransform.GetLocation(),
            ScratchObserverLocations);
        const EDistanceTier Tier = ResolveDistanceTier(BeforePhysics, DistanceSquared);

        const UGravityFieldComponent* Field = BeforePhysics.GravityField.Get();
        const bool GravitySource = IsValid(Field) && Field->GetSettingsRef().bEnabled;
        bool bShouldPhysicsBeActive = true;
        if (!GravitySource && !BeforePhysics.Options.bAlwaysRelevant
            && BeforePhysics.Options.bDynamic
            && BeforePhysics.Options.bAllowPhysicsDistanceDeactivation)
        {
            const float SuspendDistance = FMath::Max(0.0f, BeforePhysics.Options.PhysicsSuspendDistance);
            const float ReactivateDistance = SuspendDistance * PhysicsReactivateHysteresis;
            bShouldPhysicsBeActive = BeforePhysics.bPhysicsSuspended
                ? DistanceSquared <= FMath::Square(ReactivateDistance)
                : DistanceSquared <= FMath::Square(SuspendDistance);
        }
        UpdatePhysicsActivation(RegistrationId, bShouldPhysicsBeActive);
        if (bDeinitializing) return;
        Current = Registrations.Find(RegistrationId);
        if (!Current || !Current->Owner.IsValid()) continue;
        FEntityRegistration& Registration = *Current;

        // Unified global max speed (2500 cm/s) + software predictive sweep anti-tunneling
        // for dynamic physics roots so objects never penetrate thin walls/floors with Chaos CCD off.
        if (Registration.Options.bDynamic && !Registration.bPhysicsSuspended)
        {
            if (UPrimitiveComponent* DynRoot = Registration.PhysicsRoot.Get(); IsValid(DynRoot) && DynRoot->IsSimulatingPhysics())
            {
                FVector DynVel = DynRoot->GetPhysicsLinearVelocity();
                bool bUpdatedDynVel = false;
                if (DynVel.ContainsNaN())
                {
                    DynVel = FVector::ZeroVector;
                    bUpdatedDynVel = true;
                }
                else if (DynVel.SizeSquared() > FMath::Square(12000.0))
                {
                    DynVel = DynVel.GetClampedToMaxSize(12000.0);
                    bUpdatedDynVel = true;
                }


                if (bUpdatedDynVel)
                {
                    DynRoot->SetPhysicsLinearVelocity(DynVel);
                }
            }
        }

        const FTransform EffectiveRootTransform = Registration.bPhysicsSuspended
            ? Registration.SuspendedWorldTransform
            : GetRegistrationRootTransform(Registration);
        if (!Registration.bHasRenderRoot)
        {
            Registration.RenderRootTransform = EffectiveRootTransform;
            Registration.PrevPhysicsTransform = EffectiveRootTransform;
            Registration.LastRootTransform = EffectiveRootTransform;
            Registration.RenderLinearVelocity = FVector::ZeroVector;
            Registration.RenderAngularVelocity = FVector::ZeroVector;
            Registration.SmoothedTargetLinearVel = FVector::ZeroVector;
            Registration.SmoothedTargetAngularVel = FVector::ZeroVector;
            Registration.LastPhysicsChangeClock = ElapsedClock;
            Registration.SmoothedPhysicsStepInterval = static_cast<double>(AsyncFixedStep);
            Registration.bHasPrevPhysicsTransform = true;
            Registration.bHasRenderRoot = true;
        }

        const bool bExplicitDirectLock = !bAsyncPhysicsActive
            && Registration.Options.bAlwaysRelevant
            && Registration.Options.InterpolationSpeed <= KINDA_SMALL_NUMBER;
        const bool bUsePhysicsSpring = Registration.Options.bDynamic
            && !Registration.bPhysicsSuspended
            && !bExplicitDirectLock
            && (bAsyncPhysicsActive || Registration.Options.InterpolationSpeed > 0.0f);

        FVector TargetLinearVelocity = FVector::ZeroVector;
        FVector TargetAngularVelocity = FVector::ZeroVector;
        if (bUsePhysicsSpring)
        {
            if (const UPrimitiveComponent* PhysRoot = Registration.PhysicsRoot.Get();
                IsValid(PhysRoot) && PhysRoot->IsSimulatingPhysics())
            {
                const FVector BodyLinVel = PhysRoot->GetPhysicsLinearVelocity();
                if (!BodyLinVel.ContainsNaN())
                {
                    TargetLinearVelocity = BodyLinVel.GetClampedToMaxSize(12000.0);
                }
                const FVector BodyAngVel = PhysRoot->GetPhysicsAngularVelocityInRadians();
                if (!BodyAngVel.ContainsNaN())
                {
                    TargetAngularVelocity = BodyAngVel.GetClampedToMaxSize(30.0);
                }
            }
        }

        const bool bRootChanged = !Registration.LastRootTransform.Equals(EffectiveRootTransform, 0.001f);
        const bool bBodyMoving = TargetLinearVelocity.SizeSquared() > 1.0 || TargetAngularVelocity.SizeSquared() > 1.0e-4;
        Registration.UpdateAccumulator += SafeDeltaSeconds;
        const float UpdateInterval = ResolveUpdateInterval(Registration, DistanceSquared);
        const bool bUpdateDue = UpdateInterval <= 0.0f || Registration.UpdateAccumulator >= UpdateInterval;

        if (!Registration.bForceUpdate && !bUpdateDue)
        {
            continue;
        }
        if (!Registration.bForceUpdate && !bRootChanged && !bBodyMoving && Registration.bRenderAtTarget)
        {
            Registration.UpdateAccumulator = 0.0f;
            continue;
        }

        const float RawInterpolationDelta = FMath::Max(SafeDeltaSeconds, Registration.UpdateAccumulator);
        const float InterpolationDelta = bAsyncPhysicsActive
            ? FMath::Min(RawInterpolationDelta, StepDtCap)
            : RawInterpolationDelta;
        Registration.UpdateAccumulator = 0.0f;
        const bool bForceSnap = Registration.bForceUpdate;
        Registration.bForceUpdate = false;
        const double TeleportDistSq = Registration.Options.TeleportDistance > 0.0f
            ? FMath::Square(static_cast<double>(Registration.Options.TeleportDistance))
            : 0.0;
        const bool bTeleportStep = bForceSnap
            || (TeleportDistSq > 0.0
                && FVector::DistSquared(Registration.LastRootTransform.GetLocation(), EffectiveRootTransform.GetLocation()) > TeleportDistSq);

        if (bTeleportStep)
        {
            Registration.PrevPhysicsTransform = EffectiveRootTransform;
            Registration.bHasPrevPhysicsTransform = true;
            Registration.LastPhysicsChangeClock = ElapsedClock;
            Registration.SmoothedPhysicsStepInterval = static_cast<double>(AsyncFixedStep);
        }
        else if (bRootChanged)
        {
            const double ObservedStepDt = ElapsedClock - Registration.LastPhysicsChangeClock;
            if (ObservedStepDt >= static_cast<double>(AsyncFixedStep) * 0.45
                && ObservedStepDt <= static_cast<double>(AsyncFixedStep) * 3.0)
            {
                Registration.SmoothedPhysicsStepInterval = FMath::Lerp(
                    Registration.SmoothedPhysicsStepInterval,
                    ObservedStepDt,
                    0.20);
            }
            Registration.PrevPhysicsTransform = Registration.LastRootTransform;
            Registration.bHasPrevPhysicsTransform = true;
            Registration.LastPhysicsChangeClock = ElapsedClock;
        }
        Registration.LastRootTransform = EffectiveRootTransform;

        // Two-snapshot interval interpolation eliminates step-boundary sawtooth/rubber-banding
        // when variable render FPS beats against Chaos async fixed physics steps.
        FTransform ContinuousTargetTransform = EffectiveRootTransform;
        FVector FilteredLinVel = TargetLinearVelocity;
        FVector FilteredAngVel = TargetAngularVelocity;
        if (bUsePhysicsSpring && bAsyncPhysicsActive && !bTeleportStep)
        {
            const double StepInterval = FMath::Clamp(
                Registration.SmoothedPhysicsStepInterval,
                static_cast<double>(AsyncFixedStep) * 0.5,
                static_cast<double>(AsyncFixedStep) * 2.5);
            const double TimeSincePhys = FMath::Max(0.0, ElapsedClock - Registration.LastPhysicsChangeClock);
            const double VelHoldWindow = StepInterval * 2.0;
            const double VelDecayWindow = StepInterval * 3.5;
            const double VelKeepAlpha = (TimeSincePhys <= VelHoldWindow)
                ? 1.0
                : FMath::Clamp(1.0 - (TimeSincePhys - VelHoldWindow) / VelDecayWindow, 0.0, 1.0);
            if (bRootChanged)
            {
                const double VelEmaAlpha = FMath::Lerp(0.45, 0.22, static_cast<double>(LowFpsRatio));
                Registration.SmoothedTargetLinearVel = FMath::Lerp(Registration.SmoothedTargetLinearVel, TargetLinearVelocity, VelEmaAlpha);
                Registration.SmoothedTargetAngularVel = FMath::Lerp(Registration.SmoothedTargetAngularVel, TargetAngularVelocity, VelEmaAlpha);
            }
            FilteredLinVel = Registration.SmoothedTargetLinearVel * VelKeepAlpha;
            FilteredAngVel = Registration.SmoothedTargetAngularVel * VelKeepAlpha;

            if (Registration.bHasPrevPhysicsTransform)
            {
                const double InterpAlpha = FMath::Clamp(TimeSincePhys / StepInterval, 0.0, 1.0);
                ContinuousTargetTransform = FV3DTransformSpring::InterpolatePhysicsSnapshots(
                    Registration.PrevPhysicsTransform,
                    EffectiveRootTransform,
                    InterpAlpha,
                    true);
            }

            // Tiny bounded continuation only if a render frame arrives slightly past one step interval.
            const double OverrunDt = FMath::Clamp(TimeSincePhys - StepInterval, 0.0, static_cast<double>(AsyncFixedStep) * 0.35);
            if (OverrunDt > UE_DOUBLE_SMALL_NUMBER && bBodyMoving)
            {
                FVector PosOffset = FilteredLinVel * OverrunDt;
                if (PosOffset.SizeSquared() > 120.0 * 120.0)
                {
                    PosOffset = PosOffset.GetClampedToMaxSize(120.0);
                }
                ContinuousTargetTransform.AddToTranslation(PosOffset);
                FVector AngOffset = FilteredAngVel * OverrunDt;
                const double AngMag = AngOffset.Size();
                if (AngMag > UE_DOUBLE_SMALL_NUMBER)
                {
                    if (AngMag > UE_DOUBLE_PI * 0.15)
                    {
                        AngOffset *= ((UE_DOUBLE_PI * 0.15) / AngMag);
                    }
                    const FQuat ExtrapRot = (FQuat::MakeFromRotationVector(AngOffset) * ContinuousTargetTransform.GetRotation()).GetNormalized();
                    ContinuousTargetTransform.SetRotation(ExtrapRot);
                }
            }
        }
        else if (bTeleportStep)
        {
            Registration.SmoothedTargetLinearVel = TargetLinearVelocity;
            Registration.SmoothedTargetAngularVel = TargetAngularVelocity;
        }

        const bool bDirectLock = bForceSnap
            || bExplicitDirectLock
            || (!bUsePhysicsSpring && (Registration.Options.bAlwaysRelevant
                || (Tier == EDistanceTier::Near && Registration.Options.bDynamic)));
        const float BaseInterp = Registration.Options.InterpolationSpeed > KINDA_SMALL_NUMBER
            ? Registration.Options.InterpolationSpeed
            : 18.0f;
        const float EffectiveInterpSpeed = bDirectLock
            ? 0.0f
            : (bUsePhysicsSpring
                ? (bAsyncPhysicsActive
                    ? FMath::Clamp(FMath::Max(BaseInterp, 16.0f), FMath::Min(14.0f, MaxLowFpsSpringSpeed), MaxLowFpsSpringSpeed)
                    : FMath::Max(BaseInterp, 18.0f))
                : FMath::Max(0.0f, Registration.Options.InterpolationSpeed));

        FEntityInterpolationWorkItem& Work = WorkItems.AddDefaulted_GetRef();
        Work.RegistrationId = Registration.Id;
        Work.Revision = Registration.Revision;
        Work.CurrentRootTransform = Registration.RenderRootTransform;
        Work.TargetRootTransform = ContinuousTargetTransform;
        Work.CurrentLinearVelocity = Registration.RenderLinearVelocity;
        Work.CurrentAngularVelocity = Registration.RenderAngularVelocity;
        Work.TargetLinearVelocity = FilteredLinVel;
        Work.TargetAngularVelocity = FilteredAngVel;
        Work.DeltaSeconds = InterpolationDelta;
        Work.MaxFeedforwardDeltaTime = 0.0f;
        Work.InterpolationSpeed = EffectiveInterpSpeed;
        Work.TeleportDistance = FMath::Max(0.0f, Registration.Options.TeleportDistance);
    }

    auto ComputeWorkItem = [&WorkItems](const int32 Index)
    {
        StepEntityRootSpring(WorkItems[Index]);
    };

    if (WorkItems.Num() >= ParallelInterpolationThreshold)
    {
        ParallelFor(WorkItems.Num(), ComputeWorkItem, EParallelForFlags::Unbalanced);
    }
    else
    {
        for (int32 Index = 0; Index < WorkItems.Num(); ++Index)
        {
            ComputeWorkItem(Index);
        }
    }

    ScratchPartWorkItems.Reset();
    for (int32 WorkIdx = 0; WorkIdx < WorkItems.Num(); ++WorkIdx)
    {
        const FEntityInterpolationWorkItem& Work = WorkItems[WorkIdx];
        FEntityRegistration* Registration = Registrations.Find(Work.RegistrationId);
        if (!Registration || Registration->Revision != Work.Revision)
        {
            continue;
        }
        Registration->RenderRootTransform = Work.ResultRootTransform;
        Registration->RenderLinearVelocity = Work.ResultLinearVelocity;
        Registration->RenderAngularVelocity = Work.ResultAngularVelocity;
        Registration->bRenderAtTarget = Work.bAtTarget;

        const int32 PartCount = Registration->Parts.Num();
        for (int32 PartIdx = 0; PartIdx < PartCount; ++PartIdx)
        {
            FPartTransformWorkItem& PartWork = ScratchPartWorkItems.AddDefaulted_GetRef();
            PartWork.WorkItemIndex = WorkIdx;
            PartWork.PartIndex = PartIdx;
            PartWork.LocalTransform = Registration->Parts[PartIdx].LocalTransform;
        }
    }

    auto ComputePartWorldTransform = [&WorkItems, this](const int32 Index)
    {
        FPartTransformWorkItem& PartWork = ScratchPartWorkItems[Index];
        PartWork.ResultWorldTransform = PartWork.LocalTransform * WorkItems[PartWork.WorkItemIndex].ResultRootTransform;
    };
    if (ScratchPartWorkItems.Num() >= ParallelPartTransformThreshold)
    {
        ParallelFor(ScratchPartWorkItems.Num(), ComputePartWorldTransform, EParallelForFlags::Unbalanced);
    }
    else
    {
        for (int32 Index = 0; Index < ScratchPartWorkItems.Num(); ++Index)
        {
            ComputePartWorldTransform(Index);
        }
    }

    for (const FPartTransformWorkItem& PartWork : ScratchPartWorkItems)
    {
        const FEntityInterpolationWorkItem& Work = WorkItems[PartWork.WorkItemIndex];
        FEntityRegistration* Registration = Registrations.Find(Work.RegistrationId);
        if (!Registration || Registration->Revision != Work.Revision || !Registration->Parts.IsValidIndex(PartWork.PartIndex))
        {
            continue;
        }

        const TObjectPtr<AInstancedEntityRenderActor>* RenderActorPtr = RenderActors.Find(Registration->ResourceKey);
        AInstancedEntityRenderActor* RenderActor = RenderActorPtr ? RenderActorPtr->Get() : nullptr;
        if (!IsValid(RenderActor))
        {
            continue;
        }

        FEntityPartBinding& Binding = Registration->Parts[PartWork.PartIndex];
        Binding.RenderWorldTransform = PartWork.ResultWorldTransform;
        RenderActor->SetCachedInstanceTransform(
            Binding.MeshKey,
            Binding.InstanceIndex,
            Binding.RenderWorldTransform);
    }

    if (ScratchWorkItems.Max() > 512 && ScratchWorkItems.Max() > ScratchWorkItems.Num() * 4)
    {
        ScratchWorkItems.Shrink();
    }
    if (ScratchPartWorkItems.Max() > 1024 && ScratchPartWorkItems.Max() > ScratchPartWorkItems.Num() * 4)
    {
        ScratchPartWorkItems.Shrink();
    }

    for (TPair<FString, TObjectPtr<AInstancedEntityRenderActor>>& Pair : RenderActors)
    {
        if (AInstancedEntityRenderActor* Actor = Pair.Value.Get(); IsValid(Actor))
        {
            Actor->FlushDirtyTransforms();
        }
    }

    for (const int32 RegistrationId : ScratchInvalidRegistrationIds)
    {
        UnregisterEntity(RegistrationId);
    }
}



bool UInstancedEntitySubsystem::IsResourceReferenced(const FString& ResourceKey) const
{
    for (const TPair<int32, FEntityRegistration>& Pair : Registrations)
    {
        if (Pair.Value.ResourceKey == ResourceKey)
        {
            return true;
        }
    }
    return false;
}

void UInstancedEntitySubsystem::ReleaseResourceIfUnused(const FString& ResourceKey)
{
    if (ResourceKey.IsEmpty() || IsResourceReferenced(ResourceKey))
    {
        return;
    }

    TObjectPtr<AInstancedEntityRenderActor> Actor;
    RenderActors.RemoveAndCopyValue(ResourceKey, Actor);
    ResourceStates.Remove(ResourceKey);
    if (IsValid(Actor.Get()))
    {
        Actor->ReleaseRuntimeResources();
        Actor->Destroy();
    }
}
