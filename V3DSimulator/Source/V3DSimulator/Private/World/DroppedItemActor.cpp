// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#include "World/DroppedItemActor.h"
#include "System/V3DSimulatorAssetRegistry.h"
#include "System/V3DSimulatorGameInstance.h"

#include "Components/PrimitiveComponent.h"
#include "Components/SceneComponent.h"
#include "Components/SphereComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Model/InstancedEntitySubsystem.h"
#include "Simulator/RuntimeModelResolver.h"
#include "System/WorldBakedModelAsset.h"
#include "glTFRuntimeParser.h"

namespace DroppedItemPrivate
{
    FTransform ResolveNodeLocalTransform(
        const TArray<FglTFRuntimeNode>& Nodes,
        int32 NodeIndex,
        int32 Depth = 0)
    {
        if (!Nodes.IsValidIndex(NodeIndex) || Depth > 64)
        {
            return FTransform::Identity;
        }
        const FglTFRuntimeNode& Node = Nodes[NodeIndex];
        if (Node.ParentIndex >= 0 && Nodes.IsValidIndex(Node.ParentIndex) && Node.ParentIndex != NodeIndex)
        {
            return Node.Transform * ResolveNodeLocalTransform(Nodes, Node.ParentIndex, Depth + 1);
        }
        return Node.Transform;
    }

    FLinearColor ColorForItemKind(const EToolbarItemKind Kind)
    {
        switch (Kind)
        {
        case EToolbarItemKind::Vehicle: return FLinearColor(0.95f, 0.55f, 0.15f, 1.0f);
        case EToolbarItemKind::Weapon:  return FLinearColor(0.90f, 0.25f, 0.25f, 1.0f);
        case EToolbarItemKind::Prop:    return FLinearColor(0.30f, 0.85f, 0.45f, 1.0f);
        default:                        return FLinearColor(0.25f, 0.72f, 0.98f, 1.0f);
        }
    }
}

ADroppedItemActor::ADroppedItemActor()
{
    PrimaryActorTick.bCanEverTick = true;
    bReplicates = false;
    SetReplicateMovement(false);

    CollisionSphere = CreateDefaultSubobject<USphereComponent>(TEXT("CollisionSphere"));
    CollisionSphere->InitSphereRadius(22.0f);
    CollisionSphere->SetCollisionObjectType(ECC_WorldDynamic);
    CollisionSphere->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
    CollisionSphere->SetCollisionResponseToAllChannels(ECR_Ignore);
    CollisionSphere->SetCollisionResponseToChannel(ECC_WorldStatic, ECR_Block);
    CollisionSphere->SetCollisionResponseToChannel(ECC_WorldDynamic, ECR_Block);
    CollisionSphere->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
    CollisionSphere->SetCollisionResponseToChannel(ECC_Vehicle, ECR_Ignore);
    CollisionSphere->SetSimulatePhysics(true);
    CollisionSphere->SetEnableGravity(true);
    CollisionSphere->SetLinearDamping(1.4f);
    CollisionSphere->SetAngularDamping(6.0f);
    CollisionSphere->BodyInstance.bUseCCD = true;
    CollisionSphere->BodyInstance.bLockXRotation = true;
    CollisionSphere->BodyInstance.bLockYRotation = true;
    CollisionSphere->BodyInstance.bLockZRotation = true;
    SetRootComponent(CollisionSphere);

    VisualPivot = CreateDefaultSubobject<USceneComponent>(TEXT("VisualPivot"));
    VisualPivot->SetupAttachment(CollisionSphere);
    VisualPivot->SetRelativeLocation(FVector(0.0f, 0.0f, 8.0f));
}

ADroppedItemActor* ADroppedItemActor::SpawnDroppedItem(
    UWorld* World,
    const FToolbarItem& InItem,
    const int32 InCount,
    const FVector& SpawnLocation,
    const FVector& ThrowDirection,
    AActor* Thrower)
{
    if (!IsValid(World) || InItem.Kind == EToolbarItemKind::None || InItem.ModelReference.IsEmpty())
    {
        return nullptr;
    }

    FVector SafeSpawnLocation = SpawnLocation;
    const FVector SafeDir = ThrowDirection.IsNearlyZero() ? FVector::ForwardVector : ThrowDirection.GetSafeNormal();

    // Prevent spawning inside walls or floors by tracing from the thrower's upper body to SpawnLocation.
    if (IsValid(Thrower))
    {
        const FVector Origin = Thrower->GetActorLocation() + FVector(0.0f, 0.0f, 55.0f);
        FHitResult Hit;
        FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(DroppedItemSpawn), false, Thrower);
        if (World->LineTraceSingleByChannel(Hit, Origin, SpawnLocation, ECC_Visibility, QueryParams) && Hit.bBlockingHit)
        {
            SafeSpawnLocation = Hit.ImpactPoint - SafeDir * 28.0f + FVector(0.0f, 0.0f, 12.0f);
        }
    }

    FActorSpawnParameters SpawnParams;
    SpawnParams.Owner = Thrower;
    SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
    SpawnParams.ObjectFlags |= RF_Transient;

    ADroppedItemActor* Dropped = World->SpawnActor<ADroppedItemActor>(
        ADroppedItemActor::StaticClass(),
        FTransform(FRotator::ZeroRotator, SafeSpawnLocation),
        SpawnParams);
    if (!IsValid(Dropped))
    {
        return nullptr;
    }

    const FVector Impulse = SafeDir * 300.0f + FVector(0.0f, 0.0f, 170.0f);
    Dropped->InitializeDroppedItem(InItem, FMath::Max(1, InCount), Impulse);
    return Dropped;
}

void ADroppedItemActor::InitializeDroppedItem(const FToolbarItem& InItem, const int32 InCount, const FVector& ThrowImpulse)
{
    Item = InItem;
    StackCount = FMath::Max(1, InCount);
    ElapsedLifetime = 0.0f;
    bVisualBoundsFinalized = false;
    bBeingPulled = false;
    bPickedUp = false;

    if (IsValid(CollisionSphere) && CollisionSphere->IsSimulatingPhysics())
    {
        CollisionSphere->SetPhysicsLinearVelocity(ThrowImpulse);
    }

    CreateFallbackCubeVisual();
    SpawnVisualMesh();
}

void ADroppedItemActor::CreateFallbackCubeVisual()
{
    if (!IsValid(VisualPivot)) return;
    if (IsValid(FallbackMeshComponent))
    {
        FallbackMeshComponent->DestroyComponent();
        FallbackMeshComponent = nullptr;
    }

    const UV3DSimulatorAssetRegistry* Registry =
        UV3DSimulatorGameInstance::GetAssetRegistryFromContext(this);
    UStaticMesh* CubeMesh = Registry ? Registry->ResolveImpostorPlaneMesh() : nullptr;
    if (!IsValid(CubeMesh)) return;

    UStaticMeshComponent* CubeComp = NewObject<UStaticMeshComponent>(
        this,
        MakeUniqueObjectName(this, UStaticMeshComponent::StaticClass(), TEXT("DroppedFallbackCube")));
    if (!IsValid(CubeComp)) return;

    CubeComp->SetupAttachment(VisualPivot);
    CubeComp->SetStaticMesh(CubeMesh);
    CubeComp->SetRelativeScale3D(FVector(0.24f));
    CubeComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    CubeComp->SetCollisionResponseToAllChannels(ECR_Ignore);
    CubeComp->SetGenerateOverlapEvents(false);
    CubeComp->SetSimulatePhysics(false);
    CubeComp->SetEnableGravity(false);
    CubeComp->SetCanEverAffectNavigation(false);
    CubeComp->SetCastShadow(true);

    if (UMaterialInterface* BaseMat = CubeComp->GetMaterial(0))
    {
        if (UMaterialInstanceDynamic* MID = UMaterialInstanceDynamic::Create(BaseMat, this))
        {
            const FLinearColor Tint = DroppedItemPrivate::ColorForItemKind(Item.Kind);
            MID->SetVectorParameterValue(TEXT("Color"), Tint);
            MID->SetVectorParameterValue(TEXT("BaseColor"), Tint);
            CubeComp->SetMaterial(0, MID);
        }
    }

    CubeComp->RegisterComponent();
    FallbackMeshComponent = CubeComp;
}

void ADroppedItemActor::SpawnVisualMesh()
{
    if (!IsValid(VisualPivot) || Item.ModelReference.IsEmpty())
    {
        return;
    }

    FResolvedRuntimeModel Resolved;
    FString ResolveError;
    if (!FRuntimeModelResolver::Resolve(this, Item.ModelReference, Resolved, ResolveError))
    {
        UE_LOG(LogTemp, Warning, TEXT("DroppedItemActor: could not resolve model '%s' (%s); using fallback cube."),
            *Item.ModelReference, *ResolveError);
        return;
    }

    // Fast path: reuse already-cached entity template meshes if available on frame 0.
    if (UInstancedEntitySubsystem* InstancedEntities = UInstancedEntitySubsystem::Get(this))
    {
        TArray<FInstancedEntityMeshPart> TemplateParts;
        FBox TemplateBounds(ForceInit);
        if (InstancedEntities->TryGetEntityTemplateMeshParts(Resolved.Reference, TemplateParts, TemplateBounds)
            && !TemplateParts.IsEmpty())
        {
            for (const FInstancedEntityMeshPart& Part : TemplateParts)
            {
                if (!IsValid(Part.Mesh)) continue;
                UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(
                    this,
                    MakeUniqueObjectName(this, UStaticMeshComponent::StaticClass(), TEXT("DroppedItemMesh")));
                if (!IsValid(Comp)) continue;
                Comp->SetupAttachment(VisualPivot);
                Comp->SetRelativeTransform(Part.LocalTransform);
                Comp->SetStaticMesh(Part.Mesh);
                Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
                Comp->SetCollisionResponseToAllChannels(ECR_Ignore);
                Comp->SetGenerateOverlapEvents(false);
                Comp->SetSimulatePhysics(false);
                Comp->SetEnableGravity(false);
                Comp->SetCanEverAffectNavigation(false);
                Comp->SetCastShadow(true);
                Comp->RegisterComponent();
                VisualMeshComponents.Add(Comp);
            }
            if (!VisualMeshComponents.IsEmpty())
            {
                FinalizeVisualBounds();
                return;
            }
        }
    }

    // General path: works for ALL item types (Static, Prop/Dynamic, Vehicle, Weapon) via baked model asset.
    FString LoadError;
    BakedAsset = FRuntimeModelResolver::LoadAssetSynchronously(Resolved, LoadError);
    if (!IsValid(BakedAsset) || BakedAsset->GetNumMeshes() <= 0)
    {
        return;
    }

    TSet<int32> UniqueMeshIndices;
    const int32 MeshCount = BakedAsset->GetNumMeshes();
    for (const FglTFRuntimeNode& Node : BakedAsset->GetNodes())
    {
        if (Node.MeshIndex >= 0 && Node.MeshIndex < MeshCount)
        {
            UniqueMeshIndices.Add(Node.MeshIndex);
        }
    }
    if (UniqueMeshIndices.IsEmpty())
    {
        UniqueMeshIndices.Add(0);
    }

    // Cap mesh parts per dropped miniature so complex models stay lightweight.
    constexpr int32 MaxDroppedMeshParts = 16;
    TArray<int32> IndicesToLoad;
    IndicesToLoad.Reserve(FMath::Min(UniqueMeshIndices.Num(), MaxDroppedMeshParts));
    for (const int32 MeshIdx : UniqueMeshIndices)
    {
        IndicesToLoad.Add(MeshIdx);
        if (IndicesToLoad.Num() >= MaxDroppedMeshParts) break;
    }

    const uint64 RequestGen = ++AsyncLoadGeneration;
    PendingAsyncMeshLoads = IndicesToLoad.Num();
    LoadedMeshes.Empty();

    FglTFRuntimeStaticMeshConfig MeshConfig;
    MeshConfig.bBuildSimpleCollision = false;
    MeshConfig.bBuildComplexCollision = false;
    MeshConfig.bGenerateStaticMeshDescription = false;

    TWeakObjectPtr<ADroppedItemActor> WeakSelf(this);
    for (const int32 MeshIdx : IndicesToLoad)
    {
        BakedAsset->LoadStaticMeshAsyncNative(
            MeshIdx,
            [WeakSelf, RequestGen, MeshIdx](UStaticMesh* BuiltMesh)
            {
                ADroppedItemActor* Self = WeakSelf.Get();
                if (!IsValid(Self) || Self->IsActorBeingDestroyed() || Self->AsyncLoadGeneration != RequestGen)
                {
                    return;
                }
                if (IsValid(BuiltMesh))
                {
                    Self->LoadedMeshes.Add(MeshIdx, BuiltMesh);
                }
                Self->PendingAsyncMeshLoads = FMath::Max(0, Self->PendingAsyncMeshLoads - 1);
                if (Self->PendingAsyncMeshLoads == 0)
                {
                    Self->BuildVisualFromBakedMeshes();
                }
            },
            MeshConfig);
    }
}

void ADroppedItemActor::BuildVisualFromBakedMeshes()
{
    if (!IsValid(VisualPivot) || !IsValid(BakedAsset) || LoadedMeshes.IsEmpty())
    {
        return;
    }

    for (UStaticMeshComponent* OldComp : VisualMeshComponents)
    {
        if (IsValid(OldComp)) OldComp->DestroyComponent();
    }
    VisualMeshComponents.Reset();

    const TArray<FglTFRuntimeNode>& Nodes = BakedAsset->GetNodes();
    bool bAttachedAnyNode = false;
    for (int32 NodeIdx = 0; NodeIdx < Nodes.Num(); ++NodeIdx)
    {
        const int32 MeshIdx = Nodes[NodeIdx].MeshIndex;
        TObjectPtr<UStaticMesh>* MeshPtr = LoadedMeshes.Find(MeshIdx);
        if (!MeshPtr || !IsValid(MeshPtr->Get())) continue;

        UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(
            this,
            MakeUniqueObjectName(this, UStaticMeshComponent::StaticClass(), TEXT("DroppedItemMesh")));
        if (!IsValid(Comp)) continue;

        Comp->SetupAttachment(VisualPivot);
        Comp->SetRelativeTransform(DroppedItemPrivate::ResolveNodeLocalTransform(Nodes, NodeIdx));
        Comp->SetStaticMesh(MeshPtr->Get());
        Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Comp->SetCollisionResponseToAllChannels(ECR_Ignore);
        Comp->SetGenerateOverlapEvents(false);
        Comp->SetSimulatePhysics(false);
        Comp->SetEnableGravity(false);
        Comp->SetCanEverAffectNavigation(false);
        Comp->SetCastShadow(true);
        Comp->RegisterComponent();
        VisualMeshComponents.Add(Comp);
        bAttachedAnyNode = true;
    }

    if (!bAttachedAnyNode)
    {
        for (const TPair<int32, TObjectPtr<UStaticMesh>>& Pair : LoadedMeshes)
        {
            if (!IsValid(Pair.Value)) continue;
            UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(
                this,
                MakeUniqueObjectName(this, UStaticMeshComponent::StaticClass(), TEXT("DroppedItemMesh")));
            if (!IsValid(Comp)) continue;
            Comp->SetupAttachment(VisualPivot);
            Comp->SetStaticMesh(Pair.Value.Get());
            Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
            Comp->SetCollisionResponseToAllChannels(ECR_Ignore);
            Comp->SetGenerateOverlapEvents(false);
            Comp->SetSimulatePhysics(false);
            Comp->SetEnableGravity(false);
            Comp->SetCanEverAffectNavigation(false);
            Comp->SetCastShadow(true);
            Comp->RegisterComponent();
            VisualMeshComponents.Add(Comp);
        }
    }

    if (!VisualMeshComponents.IsEmpty())
    {
        FinalizeVisualBounds();
    }
}

void ADroppedItemActor::FinalizeVisualBounds()
{
    if (VisualMeshComponents.IsEmpty() || !IsValid(VisualPivot)) return;

    FBox LocalBounds(ForceInit);
    for (UStaticMeshComponent* Comp : VisualMeshComponents)
    {
        if (!IsValid(Comp) || !IsValid(Comp->GetStaticMesh())) continue;
        const FBox MeshBox = Comp->GetStaticMesh()->GetBoundingBox();
        if (MeshBox.IsValid)
        {
            LocalBounds += MeshBox.TransformBy(Comp->GetRelativeTransform());
        }
    }

    if (LocalBounds.IsValid)
    {
        const FVector Size = LocalBounds.GetSize();
        const float Longest = static_cast<float>(Size.GetMax());
        if (FMath::IsFinite(Longest) && Longest > KINDA_SMALL_NUMBER)
        {
            const float Scale = FMath::Clamp(TargetVisualExtentCm / Longest, 0.0005f, 100.0f);
            const FVector CenterOffset = -LocalBounds.GetCenter() * Scale;
            for (UStaticMeshComponent* Comp : VisualMeshComponents)
            {
                if (!IsValid(Comp)) continue;
                FTransform Rel = Comp->GetRelativeTransform();
                Rel.SetLocation(Rel.GetLocation() * Scale + CenterOffset);
                Rel.SetScale3D(Rel.GetScale3D() * Scale);
                Comp->SetRelativeTransform(Rel);
            }
            bVisualBoundsFinalized = true;
        }
    }

    // Hide/remove fallback cube once real 3D mesh components are visible.
    if (IsValid(FallbackMeshComponent))
    {
        FallbackMeshComponent->DestroyComponent();
        FallbackMeshComponent = nullptr;
    }
}

void ADroppedItemActor::Tick(const float DeltaSeconds)
{
    Super::Tick(DeltaSeconds);
    if (bPickedUp || !FMath::IsFinite(DeltaSeconds) || DeltaSeconds <= 0.0f) return;

    ElapsedLifetime += DeltaSeconds;

    // Gentle Minecraft-style floating spin & vertical bob.
    if (IsValid(VisualPivot))
    {
        const float BobOffsetZ = 10.0f + FMath::Sin(ElapsedLifetime * 3.0f) * 6.0f;
        VisualPivot->SetRelativeLocation(FVector(0.0f, 0.0f, BobOffsetZ));
        VisualPivot->SetRelativeRotation(FRotator(0.0f, FMath::Fmod(ElapsedLifetime * 95.0f, 360.0f), 0.0f));
    }

    // Wait for throw grace period so the player doesn't immediately re-catch what they just threw.
    if (ElapsedLifetime < PickupDelaySeconds) return;

    UWorld* World = GetWorld();
    if (!IsValid(World)) return;

    APlayerController* PC = World->GetFirstPlayerController();
    APawn* PlayerPawn = IsValid(PC) ? PC->GetPawn() : nullptr;
    if (!IsValid(PlayerPawn)) return;

    const FVector TargetLoc = PlayerPawn->GetActorLocation() + FVector(0.0f, 0.0f, 30.0f);
    const FVector CurrentLoc = GetActorLocation();
    const float Dist = FVector::Dist(CurrentLoc, TargetLoc);

    if (Dist <= PickupRadiusCm)
    {
        UGameManagerSubSystem* Manager = UGameManagerSubSystem::FindGameManager(this);
        if (IsValid(Manager) && Manager->PickupDroppedItem(Item, StackCount))
        {
            bPickedUp = true;
            Destroy();
            return;
        }
    }
    else if (Dist <= MagnetRadiusCm)
    {
        if (!bBeingPulled && IsValid(CollisionSphere))
        {
            bBeingPulled = true;
            CollisionSphere->SetSimulatePhysics(false);
            CollisionSphere->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        }
        const FVector NewLoc = FMath::VInterpTo(CurrentLoc, TargetLoc, DeltaSeconds, 12.0f);
        SetActorLocation(NewLoc, false);
    }
}

void ADroppedItemActor::ClearVisualComponents()
{
    ++AsyncLoadGeneration;
    PendingAsyncMeshLoads = 0;
    if (IsValid(FallbackMeshComponent))
    {
        FallbackMeshComponent->DestroyComponent();
        FallbackMeshComponent = nullptr;
    }
    for (UStaticMeshComponent* Comp : VisualMeshComponents)
    {
        if (IsValid(Comp)) Comp->DestroyComponent();
    }
    VisualMeshComponents.Reset();
    LoadedMeshes.Empty();
    BakedAsset = nullptr;
}

void ADroppedItemActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    ClearVisualComponents();
    Super::EndPlay(EndPlayReason);
}
