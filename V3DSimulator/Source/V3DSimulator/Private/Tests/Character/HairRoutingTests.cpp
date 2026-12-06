// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "Character/CharacterFunctionLibrary.h"
#include "Character/HairBonePolicy.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "ReferenceSkeleton.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FHairRagdollOwnershipTest,
    "V3DSimulator.Character.Hair.SharedRagdollOwnership",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FHairRagdollOwnershipTest::RunTest(const FString&)
{
    TestEqual(TEXT("All supported separators normalize in one pass"),
        HairBonePolicy::Normalize(FName(TEXT("Rig: H_A-I.R:Root"))), FString(TEXT("righairroot")));
    TestFalse(TEXT("A numeric suffix remains a child, not a holder"),
        HairBonePolicy::IsHolderRoot(FName(TEXT("rig:Hair_Root"), 42)));
    // A maximum-length entry plus FName's numeric suffix exceeds NAME_SIZE. Both the
    // terminator and trailing hair token must survive the stack conversion without truncation.
    FString LongLabel = FString::ChrN(NAME_SIZE - 5, TEXT('x')) + TEXT("Hair");
    const FName LongName(*LongLabel, 2147483647);
    const HairBonePolicy::FNormalizedName Normalized(LongName);
    TestTrue(TEXT("Numbered maximum name is not truncated"), Normalized.Len() > NAME_SIZE);
    TestTrue(TEXT("Hair at the end of a long name is classified"), HairBonePolicy::IsHairLike(LongName));

    // These formerly existed only in the animation solver's name list. Chaos
    // must classify them identically or full ragdoll replaces their local pose.
    for (const TCHAR* Name : {TEXT("rig:TwinTail_L"), TEXT("Braid_01"), TEXT("Sideburn_R"),
        TEXT("PonyTail"), TEXT("Bangs"), TEXT("Ahoge"), TEXT("Fringe")})
    {
        TestTrue(Name, HairBonePolicy::IsHairLike(FName(Name)));
    }
    TestFalse(TEXT("Head itself remains a ragdoll body"), HairBonePolicy::IsHairLike(TEXT("head")));
    TestTrue(TEXT("Namespaced holder is anchored"), HairBonePolicy::IsHolderRoot(TEXT("rig:Hair_Root")));
    TestFalse(TEXT("A holder child is not an anchored holder"), HairBonePolicy::IsHolderRoot(TEXT("hairRoot_01")));
    TestTrue(TEXT("dynRoot is recognized for animation physics"), HairBonePolicy::IsAnimationPhysicsRoot(TEXT("rig:Dyn_Root")));
    TestTrue(TEXT("dynRoot holder is anchored"), HairBonePolicy::IsHolderRoot(TEXT("rig:Dyn_Root")));
    TestFalse(TEXT("A dynRoot child is not an anchored holder"), HairBonePolicy::IsHolderRoot(TEXT("dynRoot_01")));

    TStrongObjectPtr<USkeletalMesh> Asset(NewObject<USkeletalMesh>());
    FReferenceSkeleton Reference;
    {
        FReferenceSkeletonModifier Modifier(Reference, nullptr);
        Modifier.Add(FMeshBoneInfo(TEXT("head"), TEXT("head"), INDEX_NONE), FTransform::Identity);
        Modifier.Add(FMeshBoneInfo(TEXT("rig:TwinTail_L"), TEXT("rig:TwinTail_L"), 0), FTransform(FVector(0, 0, -5)));
        Modifier.Add(FMeshBoneInfo(TEXT("segment01"), TEXT("segment01"), 1), FTransform(FVector(0, 0, -5)));
        Modifier.Add(FMeshBoneInfo(TEXT("segment02"), TEXT("segment02"), 2), FTransform(FVector(0, 0, -5)));
    }
    Asset->SetRefSkeleton(Reference);
    TStrongObjectPtr<USkeletalMeshComponent> Mesh(NewObject<USkeletalMeshComponent>());
    Mesh->SetSkinnedAssetAndUpdate(Asset.Get(), false);
    TestFalse(TEXT("Head remains in the primary ragdoll"),
        UCharacterFunctionLibrary::IsSecondaryPhysicsBone(*Mesh, TEXT("head")));
    TestTrue(TEXT("Twintail root is owned by the hair solver"),
        UCharacterFunctionLibrary::IsSecondaryPhysicsBone(*Mesh, TEXT("rig:TwinTail_L")));
    TestTrue(TEXT("Unnamed descendants inherit hair ownership"),
        UCharacterFunctionLibrary::IsSecondaryPhysicsBone(*Mesh, TEXT("segment02")));
    TestFalse(TEXT("Missing bones cannot become secondary bodies"),
        UCharacterFunctionLibrary::IsSecondaryPhysicsBone(*Mesh, NAME_None));
    return true;
}
#endif
