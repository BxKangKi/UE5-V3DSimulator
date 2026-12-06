/**
 * @file InteractionBlueprintLibrary.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "Simulator/InteractionBlueprintLibrary.h"
#include "Simulator/HeldStaticPreviewActor.h"
#include "Model/StaticActor.h"
#include "Components/SkeletalMeshComponent.h"
#include "GameFramework/Character.h"

ESimulatorHand FSimulatorEquipmentInteractionConfig::ResolvePrimaryHand(const ESimulatorHand CharacterDominantHand) const
{
    return bOverridePrimaryHand ? PrimaryHandOverride : CharacterDominantHand;
}

const FSimulatorGripPoint* FSimulatorEquipmentInteractionConfig::GetGrip(const ESimulatorHand Hand) const
{
    const FSimulatorGripPoint& Grip = Hand == ESimulatorHand::Right ? RightGrip : LeftGrip;
    return Grip.bEnabled && Grip.Role != ESimulatorGripRole::Disabled ? &Grip : nullptr;
}

void FSimulatorEquipmentInteractionConfig::Sanitize()
{
    HeldPreviewLongestDimensionCm = FMath::IsFinite(HeldPreviewLongestDimensionCm)
        ? FMath::Clamp(HeldPreviewLongestDimensionCm, 1.0f, 100.0f) : 18.0f;
    for (FSimulatorGripPoint* Grip : { &RightGrip, &LeftGrip })
    {
        if (Grip->AttachmentOffset.ContainsNaN()) Grip->AttachmentOffset = FTransform::Identity;
        Grip->AttachmentOffset.NormalizeRotation();
    }
    RightGrip.Hand = ESimulatorHand::Right;
    LeftGrip.Hand = ESimulatorHand::Left;
}

FName FSimulatorEquipmentInteractionConfig::ResolveAttachment(
    const FSimulatorCharacterInteractionConfig& Character, FTransform& OutOffset) const
{
    const ESimulatorHand Hand = ResolvePrimaryHand(Character.DominantHand);
    const FSimulatorGripPoint* Grip = GetGrip(Hand);
    OutOffset = Grip ? Grip->AttachmentOffset : FTransform::Identity;
    if (Grip && !Grip->CharacterSocket.IsNone()) return Grip->CharacterSocket;
    return Hand == ESimulatorHand::Right ? Character.RightHandSocket : Character.LeftHandSocket;
}

bool USimulatorInteractionBlueprintLibrary::EquipActor(ACharacter* Character, AActor* Equipment,
    const FSimulatorCharacterInteractionConfig& CharacterConfig, const FSimulatorEquipmentInteractionConfig& InputConfig, FString& OutError)
{
    if (!IsValid(Character) || !IsValid(Character->GetMesh()) || !IsValid(Equipment))
    {
        OutError = TEXT("Character, skeletal mesh, or equipment is invalid");
        return false;
    }

    FSimulatorEquipmentInteractionConfig Config = InputConfig;
    Config.Sanitize();
    FTransform Offset;
    const FName Socket = Config.ResolveAttachment(CharacterConfig, Offset);
    if (!Character->GetMesh()->DoesSocketExist(Socket))
    {
        OutError = FString::Printf(TEXT("Character socket '%s' does not exist"), *Socket.ToString());
        return false;
    }
    // Attachment can fail, for example when the target would create a component cycle.
    // Leave the original actor transform intact until its parent accepts the attachment.
    if (!Equipment->AttachToComponent(Character->GetMesh(), FAttachmentTransformRules::SnapToTargetNotIncludingScale, Socket))
    {
        OutError = FString::Printf(TEXT("Could not attach equipment to socket '%s'"), *Socket.ToString());
        return false;
    }
    Equipment->SetActorRelativeTransform(Offset);
    OutError.Reset();
    return true;
}

void USimulatorInteractionBlueprintLibrary::UnequipActor(ACharacter* Character, AActor* Equipment, const bool bDestroyEquipment)
{
    if (IsValid(Equipment)) { Equipment->DetachFromActor(FDetachmentTransformRules::KeepWorldTransform); if (bDestroyEquipment) Equipment->Destroy(); }
}

ASimulatorHeldStaticPreviewActor* USimulatorInteractionBlueprintLibrary::HoldStatic(UObject* WorldContextObject, ACharacter* Character,
    TSubclassOf<AStaticActor> StaticClass, const FString& CanonicalModelReference, const FSimulatorCharacterInteractionConfig& CharacterConfig,
    const FSimulatorEquipmentInteractionConfig& EquipmentConfig, FString& OutError)
{
    ASimulatorHeldStaticPreviewActor* Preview = ASimulatorHeldStaticPreviewActor::SpawnHeldPreview(WorldContextObject, Character, StaticClass, CanonicalModelReference, CharacterConfig, EquipmentConfig);
    if (!IsValid(Preview)) { OutError = TEXT("held Static preview spawn failed"); return nullptr; }
    OutError.Reset(); return Preview;
}
