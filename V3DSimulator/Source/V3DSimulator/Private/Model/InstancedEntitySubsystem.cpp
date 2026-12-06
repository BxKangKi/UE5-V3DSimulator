// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file InstancedEntitySubsystem.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Model/InstancedEntitySubsystem.h"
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
    constexpr int32 ParallelInterpolationThreshold = 32;
    constexpr float PhysicsReactivateHysteresis = 0.85f;

    template <typename TWorkItem>
    static FTransform InterpolateEntityTransform(const TWorkItem& Work)
    {
        if (Work.TargetTransform.ContainsNaN())
        {
            return Work.CurrentTransform;
        }
        if (Work.CurrentTransform.ContainsNaN())
        {
            return Work.TargetTransform;
        }

        const FVector CurrentLocation = Work.CurrentTransform.GetLocation();
        const FVector TargetLocation = Work.TargetTransform.GetLocation();
        const bool bTeleport = Work.TeleportDistance > 0.0f
            && FVector::DistSquared(CurrentLocation, TargetLocation) > FMath::Square(Work.TeleportDistance);

        if (bTeleport || Work.InterpolationSpeed <= KINDA_SMALL_NUMBER || Work.DeltaSeconds <= 0.0f)
        {
            return Work.TargetTransform;
        }

        const float Alpha = FMath::Clamp(
            1.0f - FMath::Exp(-Work.InterpolationSpeed * Work.DeltaSeconds),
            0.0f,
            1.0f);
        const FVector Location = FMath::Lerp(CurrentLocation, TargetLocation, Alpha);
        const FQuat Rotation = FQuat::Slerp(
            Work.CurrentTransform.GetRotation().GetNormalized(),
            Work.TargetTransform.GetRotation().GetNormalized(),
            Alpha).GetNormalized();
        const FVector Scale = FMath::Lerp(
            Work.CurrentTransform.GetScale3D(),
            Work.TargetTransform.GetScale3D(),
            Alpha);

        FTransform Result(Rotation, Location, Scale);
        if (Result.Equals(Work.TargetTransform, 0.001f))
        {
            Result = Work.TargetTransform;
        }
        return Result;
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
    EDistanceTier Tier) const
{
    switch (Tier)
    {
    case EDistanceTier::Near:
        return 0.0f;
    case EDistanceTier::Mid:
        return FMath::Max(0.0f, Registration.Options.MidUpdateInterval);
    case EDistanceTier::Far:
    default:
        return FMath::Max(Registration.Options.MidUpdateInterval, Registration.Options.FarUpdateInterval);
    }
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
    const UPhysicsSettings* PhysSettings = UPhysicsSettings::Get();
    const bool bAsyncPhysicsActive = PhysSettings && PhysSettings->bTickPhysicsAsync;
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
        const bool bRootChanged = !Registration.LastRootTransform.Equals(EffectiveRootTransform, 0.001f);
        Registration.UpdateAccumulator += SafeDeltaSeconds;
        const float UpdateInterval = ResolveUpdateInterval(Registration, Tier);
        const bool bUpdateDue = UpdateInterval <= 0.0f || Registration.UpdateAccumulator >= UpdateInterval;

        if (!Registration.bForceUpdate && !bUpdateDue)
        {
            continue;
        }
        if (!Registration.bForceUpdate && !bRootChanged && Registration.bRenderAtTarget)
        {
            Registration.UpdateAccumulator = 0.0f;
            continue;
        }

        const float InterpolationDelta = FMath::Max(SafeDeltaSeconds, Registration.UpdateAccumulator);
        Registration.UpdateAccumulator = 0.0f;
        Registration.bForceUpdate = false;
        Registration.bRenderAtTarget = true;
        Registration.LastRootTransform = EffectiveRootTransform;

        for (int32 PartIndex = 0; PartIndex < Registration.Parts.Num(); ++PartIndex)
        {
            const FEntityPartBinding& Binding = Registration.Parts[PartIndex];
            FEntityInterpolationWorkItem& Work = WorkItems.AddDefaulted_GetRef();
            Work.RegistrationId = Registration.Id;
            Work.Revision = Registration.Revision;
            Work.PartIndex = PartIndex;
            Work.CurrentTransform = Binding.RenderWorldTransform;
            Work.TargetTransform = Binding.LocalTransform * EffectiveRootTransform;
            Work.DeltaSeconds = InterpolationDelta;
            // Physics roots run on Chaos (potentially on an async fixed-timestep thread), while
            // instanced render transforms update on the game/render thread.
            // Always lock occupied and near dynamic physics actors (including unoccupied vehicles)
            // directly to their Chaos-interpolated root transform so visual meshes never double-interpolate
            // or phase-beat against Chaos async physics interpolation.
            const bool bDirectNearDynamicLock = Registration.Options.bAlwaysRelevant
                || (Tier == EDistanceTier::Near && Registration.Options.bDynamic);
            const float ConfiguredSpeed = FMath::Max(0.0f, Registration.Options.InterpolationSpeed);
            Work.InterpolationSpeed = bDirectNearDynamicLock
                ? 0.0f
                : (bAsyncPhysicsActive ? FMath::Max(18.0f, ConfiguredSpeed) : ConfiguredSpeed);
            Work.TeleportDistance = FMath::Max(0.0f, Registration.Options.TeleportDistance);
        }
    }

    auto ComputeWorkItem = [&WorkItems](const int32 Index)
    {
        WorkItems[Index].ResultTransform = InterpolateEntityTransform(WorkItems[Index]);
    };

    if (WorkItems.Num() >= ParallelInterpolationThreshold)
    {
        ParallelFor(WorkItems.Num(), ComputeWorkItem);
    }
    else
    {
        for (int32 Index = 0; Index < WorkItems.Num(); ++Index)
        {
            ComputeWorkItem(Index);
        }
    }

    int32 CachedRegistrationId = INDEX_NONE;
    FEntityRegistration* CachedRegistration = nullptr;
    AInstancedEntityRenderActor* CachedRenderActor = nullptr;
    for (const FEntityInterpolationWorkItem& Work : WorkItems)
    {
        if (Work.RegistrationId != CachedRegistrationId)
        {
            CachedRegistrationId = Work.RegistrationId;
            CachedRegistration = Registrations.Find(Work.RegistrationId);
            CachedRenderActor = nullptr;
            if (CachedRegistration)
            {
                if (const TObjectPtr<AInstancedEntityRenderActor>* RenderActorPtr = RenderActors.Find(CachedRegistration->ResourceKey))
                {
                    CachedRenderActor = RenderActorPtr->Get();
                }
            }
        }
        if (!CachedRegistration || CachedRegistration->Revision != Work.Revision
            || !CachedRegistration->Parts.IsValidIndex(Work.PartIndex) || !IsValid(CachedRenderActor))
        {
            continue;
        }

        FEntityPartBinding& Binding = CachedRegistration->Parts[Work.PartIndex];
        Binding.RenderWorldTransform = Work.ResultTransform;
        CachedRegistration->bRenderAtTarget = CachedRegistration->bRenderAtTarget
            && Work.ResultTransform.Equals(Work.TargetTransform, 0.001f);
        CachedRenderActor->SetCachedInstanceTransform(
            Binding.MeshKey,
            Binding.InstanceIndex,
            Work.ResultTransform);
    }

    if (ScratchWorkItems.Max() > 512 && ScratchWorkItems.Max() > ScratchWorkItems.Num() * 4)
    {
        ScratchWorkItems.Shrink();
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
