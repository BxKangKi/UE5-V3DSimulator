// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "Character/CharacterAnimInstance.h"
#include "Animation/AnimSequence.h"
#include "Animation/BlendSpace.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FModelAnimationOverrideTest,"V3DSimulator.Character.ModelAnimationOverrides",
    EAutomationTestFlags::EditorContext|EAutomationTestFlags::EngineFilter)
bool FModelAnimationOverrideTest::RunTest(const FString&)
{
    auto* Instance=NewObject<UCharacterAnimInstance>();
    auto* Walk=NewObject<UAnimSequence>(Instance,TEXT("AS_Walk"));
    auto* Run=NewObject<UAnimSequence>(Instance,TEXT("AS_Run"));
    auto* Jump=NewObject<UAnimSequence>(Instance,TEXT("AS_Jump"));
    auto* CrouchWalk=NewObject<UAnimSequence>(Instance,TEXT("AS_Crouched_Walking"));
    auto* Swim=NewObject<UAnimSequence>(Instance,TEXT("AS_Swimming"));
    auto* Idle=NewObject<UAnimSequence>(Instance,TEXT("AS_Idle"));
    Instance->DefaultModelSequences={Walk,Run,Jump,CrouchWalk,Swim,Idle};
    auto* ModelWalk=NewObject<UAnimSequence>(Instance);
    auto* ModelRun=NewObject<UAnimSequence>(Instance);
    auto* ModelJump=NewObject<UAnimSequence>(Instance);
    auto* ModelCrouch=NewObject<UAnimSequence>(Instance);
    auto* ModelSwim=NewObject<UAnimSequence>(Instance);
    TMap<FName,TObjectPtr<UAnimSequence>> Clips;
    Clips.Add(TEXT("walk"),ModelWalk);Clips.Add(TEXT("Run"),ModelRun);Clips.Add(TEXT("Jump"),ModelJump);
    Clips.Add(TEXT("Crouch"),ModelCrouch);Clips.Add(TEXT("Swim"),ModelSwim);
    Instance->InstallModelAnimations(Clips);
    TestEqual(TEXT("Walk replacement"),Instance->ResolveModelAnimation(Walk),ModelWalk);
    TestEqual(TEXT("Run replacement"),Instance->ResolveModelAnimation(Run),ModelRun);
    TestEqual(TEXT("Jump replacement"),Instance->ResolveModelAnimation(Jump),ModelJump);
    TestEqual(TEXT("Crouch fallback"),Instance->ResolveModelAnimation(CrouchWalk),ModelCrouch);
    TestEqual(TEXT("Swim alias"),Instance->ResolveModelAnimation(Swim),ModelSwim);
    TestEqual(TEXT("Missing clip retains default"),Instance->ResolveModelAnimation(Idle),Idle);
    auto* Other=NewObject<UCharacterAnimInstance>();Other->DefaultModelSequences={Walk};
    TestEqual(TEXT("Another character is unaffected"),Other->ResolveModelAnimation(Walk),Walk);
    Instance->InstallModelAnimations({});
    TestEqual(TEXT("Reload clears stale override"),Instance->ResolveModelAnimation(Walk),Walk);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FModelBlendSpaceOverrideTest,"V3DSimulator.Character.ModelBlendSpaceOverrides",
    EAutomationTestFlags::EditorContext|EAutomationTestFlags::EngineFilter)
bool FModelBlendSpaceOverrideTest::RunTest(const FString&)
{
    auto* Default = LoadObject<UBlendSpace>(nullptr,
        TEXT("/Game/Resources/Animations/BlendShapes/BS_Move.BS_Move"));
    if (!TestNotNull(TEXT("Humanoid movement BlendSpace exists"), Default)) return false;
    const FBlendSample* SourceSample = Default->GetBlendSamples().FindByPredicate(
        [](const FBlendSample& Sample) { return IsValid(Sample.Animation); });
    if (!TestNotNull(TEXT("Movement BlendSpace has an animation sample"), SourceSample)) return false;
    UAnimSequence* OriginalSequence = SourceSample->Animation;
    const bool OriginalMarkerSync = Default->bAllowMarkerBasedSync;
    UAnimationAsset* DefaultAnimation = Default;
    const TArray<FName>* SourceMarkers = DefaultAnimation->GetUniqueMarkerNames();
    const TArray<FName> OriginalMarkers = SourceMarkers ? *SourceMarkers : TArray<FName>();

    auto* Instance = NewObject<UCharacterAnimInstance>();
    Instance->DefaultModelBlendSpaces = {Default};
    auto* ModelSequence = NewObject<UAnimSequence>(Instance);
    TMap<FName, TObjectPtr<UAnimSequence>> Clips;
    Clips.Add(FName(*OriginalSequence->GetName()), ModelSequence);
    Instance->InstallModelAnimations(Clips);
    UBlendSpace* Replacement = Instance->ResolveModelBlendSpace(Default);
    if (!TestTrue(TEXT("Matching clip creates a private BlendSpace"), Replacement && Replacement != Default)) return false;
    TestFalse(TEXT("Imported samples use time-based synchronization"), Replacement->bAllowMarkerBasedSync);
    UAnimationAsset* ReplacementAnimation = Replacement;
    const TArray<FName>* ReplacementMarkers = ReplacementAnimation->GetUniqueMarkerNames();
    TestTrue(TEXT("Copied marker cache is empty"), !ReplacementMarkers || ReplacementMarkers->IsEmpty());
    TestEqual(TEXT("Sample count is unchanged"), Replacement->GetBlendSamples().Num(), Default->GetBlendSamples().Num());
    bool ReplacedSample = false;
    for (int32 Index = 0; Index < Default->GetBlendSamples().Num(); ++Index)
    {
        const auto& Original = Default->GetBlendSamples()[Index];
        const auto& Sample = Replacement->GetBlendSamples()[Index];
        TestEqual(TEXT("Sample coordinates are unchanged"), Sample.SampleValue, Original.SampleValue);
        if (Original.Animation == OriginalSequence)
        {
            TestTrue(TEXT("Matching sample uses the model clip"), Sample.Animation == ModelSequence);
            ReplacedSample = true;
        }
    }
    TestTrue(TEXT("At least one sample was replaced"), ReplacedSample);
    TestEqual(TEXT("Source marker policy remains unchanged"), Default->bAllowMarkerBasedSync, OriginalMarkerSync);
    SourceMarkers = DefaultAnimation->GetUniqueMarkerNames();
    TestTrue(TEXT("Source marker names remain unchanged"),
        (SourceMarkers ? *SourceMarkers : TArray<FName>()) == OriginalMarkers);
    TestTrue(TEXT("Source sequence remains unchanged"), SourceSample->Animation == OriginalSequence);
    Instance->InstallModelAnimations({});
    TestEqual(TEXT("Reload restores the original BlendSpace"), Instance->ResolveModelBlendSpace(Default), Default);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNativeSlotAnimationOverrideTest,"V3DSimulator.Character.NativeSlotAnimationOverrides",
    EAutomationTestFlags::EditorContext|EAutomationTestFlags::EngineFilter)
bool FNativeSlotAnimationOverrideTest::RunTest(const FString&)
{
    auto* Instance = NewObject<UCharacterAnimInstance>();
    auto* ModelWalkFwd = NewObject<UAnimSequence>(Instance);
    auto* ModelRunBack = NewObject<UAnimSequence>(Instance);
    auto* ModelCrouchBack = NewObject<UAnimSequence>(Instance);
    auto* ModelJump = NewObject<UAnimSequence>(Instance);

    TMap<FName, TObjectPtr<UAnimSequence>> Clips;
    Clips.Add(TEXT("walk.forward"), ModelWalkFwd);
    Clips.Add(TEXT("run.backward"), ModelRunBack);
    Clips.Add(TEXT("crouch.walk.backward"), ModelCrouchBack);
    Clips.Add(TEXT("jump"), ModelJump);
    Instance->InstallModelAnimations(Clips);

    TestEqual(TEXT("walk.forward overrides WalkForward slot"),
        Instance->GetActiveSlotSequence(ECharacterAnimSlot::WalkForward), ModelWalkFwd);
    TestEqual(TEXT("run.backward overrides RunBackward slot"),
        Instance->GetActiveSlotSequence(ECharacterAnimSlot::RunBackward), ModelRunBack);
    TestEqual(TEXT("crouch.walk.backward overrides CrouchWalkBackward slot"),
        Instance->GetActiveSlotSequence(ECharacterAnimSlot::CrouchWalkBackward), ModelCrouchBack);
    TestEqual(TEXT("jump overrides Jump slot"),
        Instance->GetActiveSlotSequence(ECharacterAnimSlot::Jump), ModelJump);

    Instance->InstallModelAnimations({});
    TestTrue(TEXT("Empty reload clears custom slot overrides"),
        Instance->GetActiveSlotSequence(ECharacterAnimSlot::RunBackward) != ModelRunBack);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityAnimInstanceBlendTest,"V3DSimulator.Character.EntityAnimInstanceBlending",
    EAutomationTestFlags::EditorContext|EAutomationTestFlags::EngineFilter)
bool FEntityAnimInstanceBlendTest::RunTest(const FString&)
{
    auto* EntityAnim = NewObject<UEntityAnimInstance>();
    auto* ClipA = NewObject<UAnimSequence>(EntityAnim, TEXT("AS_Wave"));
    auto* ClipB = NewObject<UAnimSequence>(EntityAnim, TEXT("AS_Salute"));
    EntityAnim->RegisterClip(TEXT("wave"), ClipA);
    EntityAnim->RegisterClip(TEXT("salute"), ClipB);

    TestEqual(TEXT("FindClip resolves exact clip"), EntityAnim->FindClip(TEXT("wave")), ClipA);
    TestTrue(TEXT("PlayEntityAnimation starts layer 0"), EntityAnim->PlayEntityAnimation(TEXT("wave"), true, 1.0f, 0.25f, 1.0f, 0));
    TestTrue(TEXT("Layer 0 is playing"), EntityAnim->IsEntityAnimationPlaying(0));
    TestTrue(TEXT("BlendEntityAnimation starts layer 1"), EntityAnim->BlendEntityAnimation(TEXT("salute"), 0.5f, 0.25f, true, 1.0f, 1));
    TestTrue(TEXT("Layer 1 is playing"), EntityAnim->IsEntityAnimationPlaying(1));
    TestTrue(TEXT("SetEntityAnimationWeight succeeds"), EntityAnim->SetEntityAnimationWeight(0.8f, 0.20f, 1));
    TestTrue(TEXT("SetEntityAnimationRate succeeds"), EntityAnim->SetEntityAnimationRate(1.25f, 0));
    TestTrue(TEXT("StopEntityAnimation stops layer 1 immediately"), EntityAnim->StopEntityAnimation(0.0f, 1));
    TestFalse(TEXT("Layer 1 stopped"), EntityAnim->IsEntityAnimationPlaying(1));
    TestTrue(TEXT("Layer 0 remains playing"), EntityAnim->IsEntityAnimationPlaying(0));
    TestTrue(TEXT("StopEntityAnimation stops all layers"), EntityAnim->StopEntityAnimation(0.0f, -1));
    TestFalse(TEXT("Layer 0 stopped"), EntityAnim->IsEntityAnimationPlaying(0));

    auto* CharAnim = NewObject<UCharacterAnimInstance>();
    TestTrue(TEXT("UCharacterAnimInstance inherits UEntityAnimInstance"), CharAnim->IsA<UEntityAnimInstance>());
    return true;
}
#endif
