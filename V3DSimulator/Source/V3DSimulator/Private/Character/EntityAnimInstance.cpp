// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file EntityAnimInstance.cpp
 * Role: Implements UEntityAnimInstance and FEntityAnimInstanceProxy (multi-layer clip playback,
 * crossfade & weight blending, AnimNotify dispatch, and AnimBP/Control Rig pose output).
 */

#include "Character/EntityAnimInstance.h"
#include "Model/V3DModelAnimation.h"
#include "Animation/AnimSequence.h"
#include "Animation/AnimNotifies/AnimNotify.h"
#include "Components/SkeletalMeshComponent.h"
#include "BonePose.h"
#include "Engine/World.h"
#include "World/WorldEnvironmentSubsystem.h"
#include "V3DRuntimeServices.h"
#include "Script/V3DScriptSubsystem.h"

// ============================================================================
// FEntityAnimInstanceProxy
// ============================================================================

FEntityAnimInstanceProxy::FEntityAnimInstanceProxy(UAnimInstance* Instance)
    : FAnimInstanceProxy(Instance)
{
    for (int32 i = 0; i < MaxBlendLayers; ++i)
    {
        LayerSnapshots[i] = FEntityAnimLayerSnapshot();
    }
}

void FEntityAnimInstanceProxy::EvaluateSequencePose(const UAnimSequence* Seq, const float TimeSec, const bool bLoop, FPoseContext& OutPose)
{
    if (!Seq || !Seq->GetSkeleton())
    {
        OutPose.ResetToRefPose();
        return;
    }
    const float Length = Seq->GetPlayLength();
    float SafeTime = 0.0f;
    if (Length > KINDA_SMALL_NUMBER)
    {
        SafeTime = bLoop ? FMath::Fmod(TimeSec, Length) : FMath::Clamp(TimeSec, 0.0f, Length);
        if (SafeTime < 0.0f)
        {
            SafeTime += Length;
        }
    }
    FAnimationPoseData PoseData(OutPose);
    const FAnimExtractContext ExtractCtx(static_cast<double>(SafeTime), false);
    Seq->GetAnimationPose(PoseData, ExtractCtx);
}

void FEntityAnimInstanceProxy::EvaluateNormalizedSequencePose(const UAnimSequence* Seq, const float NormalizedPhase, FPoseContext& OutPose)
{
    if (!Seq || !Seq->GetSkeleton())
    {
        OutPose.ResetToRefPose();
        return;
    }
    const float Length = Seq->GetPlayLength();
    const float TimeSec = (Length > KINDA_SMALL_NUMBER)
        ? (FMath::Fmod(FMath::Max(NormalizedPhase, 0.0f), 1.0f) * Length)
        : 0.0f;
    EvaluateSequencePose(Seq, TimeSec, true, OutPose);
}

void FEntityAnimInstanceProxy::BlendPoseInto(FPoseContext& Dest, const FPoseContext& Src, const float Alpha)
{
    const float W = FMath::Clamp(Alpha, 0.0f, 1.0f);
    if (W <= KINDA_SMALL_NUMBER)
    {
        return;
    }
    if (W >= 1.0f - KINDA_SMALL_NUMBER)
    {
        Dest.Pose.CopyBonesFrom(Src.Pose);
        Dest.Curve.CopyFrom(Src.Curve);
        return;
    }
    for (FCompactPoseBoneIndex BoneIdx : Dest.Pose.ForEachBoneIndex())
    {
        FTransform Blended;
        Blended.Blend(Dest.Pose[BoneIdx], Src.Pose[BoneIdx], W);
        Blended.NormalizeRotation();
        Dest.Pose[BoneIdx] = Blended;
    }
    FBlendedCurve BlendedCurve;
    BlendedCurve.Lerp(Dest.Curve, Src.Curve, W);
    Dest.Curve = MoveTemp(BlendedCurve);
}

void FEntityAnimInstanceProxy::DispatchSequenceNotifiesGT(UAnimInstance* Inst, USkeletalMeshComponent* MeshComp,
    UAnimSequence* Seq, const float PrevTime, const float CurrTime, const bool bLooping) const
{
    if (!IsValid(Inst) || !IsValid(MeshComp) || !IsValid(Seq))
    {
        return;
    }
    const UEntityAnimInstance* EntityInst = Cast<UEntityAnimInstance>(Inst);
    const TArray<FEntityCustomAnimNotify>* CustomNotifies = EntityInst
        ? EntityInst->FindCustomNotifiesForSequenceGT(Seq)
        : nullptr;
    if (Seq->Notifies.IsEmpty() && (!CustomNotifies || CustomNotifies->IsEmpty()))
    {
        return;
    }
    const float Length = Seq->GetPlayLength();
    if (Length <= KINDA_SMALL_NUMBER || FMath::IsNearlyEqual(PrevTime, CurrTime))
    {
        return;
    }
    const bool bWrapped = bLooping && (CurrTime < PrevTime);
    auto IsCrossed = [&](const float TriggerTime) -> bool
    {
        return bWrapped
            ? ((TriggerTime > PrevTime && TriggerTime <= Length) || (TriggerTime >= 0.0f && TriggerTime <= CurrTime))
            : (TriggerTime > PrevTime && TriggerTime <= CurrTime);
    };

    for (const FAnimNotifyEvent& Event : Seq->Notifies)
    {
        if (!IsCrossed(Event.GetTriggerTime()))
        {
            continue;
        }
        if (IsValid(Event.Notify))
        {
            const FAnimNotifyEventReference EventRef(&Event, Seq);
            Event.Notify->Notify(MeshComp, Seq, EventRef);
        }
    }

    if (CustomNotifies && !CustomNotifies->IsEmpty())
    {
        UWorld* World = MeshComp->GetWorld();
        AActor* OwnerActor = MeshComp->GetOwner();
        for (const FEntityCustomAnimNotify& Notify : *CustomNotifies)
        {
            const float TriggerSec = Notify.bNormalized
                ? (FMath::Clamp(Notify.TriggerTime, 0.0f, 1.0f) * Length)
                : FMath::Clamp(Notify.TriggerTime, 0.0f, Length);
            if (!IsCrossed(TriggerSec))
            {
                continue;
            }
            FVector NotifyLoc = IsValid(OwnerActor) ? OwnerActor->GetActorLocation() : MeshComp->GetComponentLocation();
            if (!Notify.Payload.IsEmpty() && MeshComp->DoesSocketExist(FName(*Notify.Payload)))
            {
                NotifyLoc = MeshComp->GetSocketLocation(FName(*Notify.Payload));
            }
            if (Notify.NotifyType.Equals(TEXT("footstep"), ESearchCase::IgnoreCase))
            {
                if (IsValid(World))
                {
                    if (UWorldEnvironmentSubsystem* Env = World->GetSubsystem<UWorldEnvironmentSubsystem>())
                    {
                        Env->PlayDefaultFootstep(NotifyLoc, OwnerActor ? static_cast<UObject*>(OwnerActor) : static_cast<UObject*>(MeshComp));
                    }
                }
            }
            else if (Notify.NotifyType.Equals(TEXT("sound"), ESearchCase::IgnoreCase))
            {
                if (IsValid(World) && !Notify.Payload.IsEmpty())
                {
                    if (Notify.Payload.StartsWith(TEXT("2d:"), ESearchCase::IgnoreCase))
                    {
                        if (FV3DRuntimeServices::PlaySound2D)
                        {
                            FV3DRuntimeServices::PlaySound2D(World, Notify.Payload.Mid(3), Notify.Volume, Notify.Pitch);
                        }
                    }
                    else if (FV3DRuntimeServices::PlaySoundAsset)
                    {
                        FV3DRuntimeServices::PlaySoundAsset(World, Notify.Payload, NotifyLoc);
                    }
                }
            }
            else if (Notify.NotifyType.Equals(TEXT("event"), ESearchCase::IgnoreCase))
            {
                if (IsValid(World) && !Notify.Payload.IsEmpty())
                {
                    if (UV3DScriptSubsystem* Scripts = World->GetSubsystem<UV3DScriptSubsystem>())
                    {
                        Scripts->DispatchEvent(FName(*Notify.Payload));
                    }
                }
            }
        }
    }
}

void FEntityAnimInstanceProxy::PreEvaluateEntityGraph(UEntityAnimInstance* EntityInst, USkeletalMeshComponent* Mesh, const float DeltaSeconds)
{
    bHasActiveEntityLayers = false;
    bUseNativeGraph = IsValid(EntityInst) && EntityInst->bUseNativeAnimationGraph;

    if (!IsValid(EntityInst))
    {
        for (int32 i = 0; i < MaxBlendLayers; ++i)
        {
            LayerSnapshots[i] = FEntityAnimLayerSnapshot();
        }
        return;
    }

    EntityInst->EnsureEntityLayersInitialized();
    TArray<FEntityAnimLayerState>& Layers = EntityInst->GetMutableEntityLayersGT();

    for (int32 i = 0; i < MaxBlendLayers; ++i)
    {
        FEntityAnimLayerState& L = Layers[i];
        FEntityAnimLayerSnapshot& Snap = LayerSnapshots[i];
        Snap = FEntityAnimLayerSnapshot();

        if (!L.bActive || !IsValid(L.ActiveClip))
        {
            L.bActive = false;
            L.CurrentWeight = 0.0f;
            L.ActiveClip = nullptr;
            L.PreviousClip = nullptr;
            continue;
        }

        const float ClipLen = L.ActiveClip->GetPlayLength();
        const float PrevTimeCopy = L.Time;
        if (ClipLen > KINDA_SMALL_NUMBER)
        {
            L.Time += DeltaSeconds * L.PlayRate;
            if (L.bLoop)
            {
                L.Time = FMath::Fmod(L.Time, ClipLen);
                if (L.Time < 0.0f)
                {
                    L.Time += ClipLen;
                }
            }
            else
            {
                if (L.Time >= ClipLen)
                {
                    L.Time = ClipLen;
                    // Smoothly fade out non-looping clips once they reach the end.
                    L.TargetWeight = 0.0f;
                }
                else if (L.Time < 0.0f)
                {
                    L.Time = 0.0f;
                    L.TargetWeight = 0.0f;
                }
            }
        }

        if (IsValid(L.PreviousClip) && L.CrossfadeAlpha < 1.0f)
        {
            L.PreviousTime += DeltaSeconds * L.PlayRate;
            const float Step = (L.CrossfadeDuration > KINDA_SMALL_NUMBER) ? (DeltaSeconds / L.CrossfadeDuration) : 1.0f;
            L.CrossfadeAlpha = FMath::Min(1.0f, L.CrossfadeAlpha + Step);
            if (L.CrossfadeAlpha >= 1.0f)
            {
                L.PreviousClip = nullptr;
            }
        }
        else
        {
            L.CrossfadeAlpha = 1.0f;
            L.PreviousClip = nullptr;
        }

        const float MaxStep = FMath::Max(L.WeightBlendRate, 0.25f) * DeltaSeconds;
        L.CurrentWeight = FMath::FInterpConstantTo(L.CurrentWeight, L.TargetWeight, DeltaSeconds, FMath::Max(L.WeightBlendRate, 0.25f));
        if (FMath::Abs(L.CurrentWeight - L.TargetWeight) <= 0.002f || MaxStep >= 1.0f)
        {
            L.CurrentWeight = L.TargetWeight;
        }

        if (L.CurrentWeight <= 0.001f && L.TargetWeight <= 0.001f)
        {
            L.bActive = false;
            L.ActiveClip = nullptr;
            L.PreviousClip = nullptr;
            L.CurrentWeight = 0.0f;
            continue;
        }

        if (L.CurrentWeight >= 0.35f)
        {
            DispatchSequenceNotifiesGT(EntityInst, Mesh, L.ActiveClip.Get(), PrevTimeCopy, L.Time, L.bLoop);
        }

        Snap.ActiveClip = L.ActiveClip.Get();
        Snap.PreviousClip = (L.CrossfadeAlpha < 1.0f && IsValid(L.PreviousClip)) ? L.PreviousClip.Get() : nullptr;
        Snap.Time = L.Time;
        Snap.PreviousTime = L.PreviousTime;
        Snap.Weight = L.CurrentWeight;
        Snap.CrossfadeAlpha = L.CrossfadeAlpha;
        Snap.bLoop = L.bLoop;
        Snap.bPreviousLoop = L.bPreviousLoop;
        bHasActiveEntityLayers = true;
    }
}

void FEntityAnimInstanceProxy::PreEvaluateAnimation(UAnimInstance* Instance)
{
    FAnimInstanceProxy::PreEvaluateAnimation(Instance);
    check(IsInGameThread());

    USkeletalMeshComponent* Mesh = IsValid(Instance) ? Instance->GetSkelMeshComponent() : nullptr;
    const UWorld* World = IsValid(Mesh) ? Mesh->GetWorld() : nullptr;
    const double Now = World ? World->GetTimeSeconds() : 0.0;
    const double RawDt = bHasPreviousEntityEvalTime
        ? (Now - PreviousEntityEvalTime)
        : (World ? World->GetDeltaSeconds() : (1.0 / 60.0));
    PreviousEntityEvalTime = Now;
    bHasPreviousEntityEvalTime = true;
    const float SafeDt = static_cast<float>(FMath::Clamp(FMath::IsFinite(RawDt) ? RawDt : 0.0, 0.0, 0.1));

    PreEvaluateEntityGraph(Cast<UEntityAnimInstance>(Instance), Mesh, SafeDt);
}

void FEntityAnimInstanceProxy::EvaluateBaseNativePose(FPoseContext& Output)
{
    Output.ResetToRefPose();
}

void FEntityAnimInstanceProxy::PostEvaluateEntityPose(FPoseContext& /*Output*/)
{
}

void FEntityAnimInstanceProxy::EvaluateNativeGraphPose(FPoseContext& Output)
{
    EvaluateBaseNativePose(Output);

    if (!bHasActiveEntityLayers)
    {
        return;
    }

    for (int32 i = 0; i < MaxBlendLayers; ++i)
    {
        const FEntityAnimLayerSnapshot& Snap = LayerSnapshots[i];
        if (!Snap.ActiveClip || Snap.Weight <= KINDA_SMALL_NUMBER)
        {
            continue;
        }

        FPoseContext LayerPose(this);
        EvaluateSequencePose(Snap.ActiveClip, Snap.Time, Snap.bLoop, LayerPose);
        if (Snap.PreviousClip && Snap.CrossfadeAlpha < 1.0f - KINDA_SMALL_NUMBER)
        {
            FPoseContext PrevLayerPose(this);
            EvaluateSequencePose(Snap.PreviousClip, Snap.PreviousTime, Snap.bPreviousLoop, PrevLayerPose);
            const float SmoothCross = FMath::SmoothStep(0.0f, 1.0f, Snap.CrossfadeAlpha);
            BlendPoseInto(LayerPose, PrevLayerPose, 1.0f - SmoothCross);
        }

        const float SmoothWeight = FMath::SmoothStep(0.0f, 1.0f, Snap.Weight);
        BlendPoseInto(Output, LayerPose, SmoothWeight);
    }
}

bool FEntityAnimInstanceProxy::Evaluate(FPoseContext& Output)
{
    const bool bHasAnimBPGraph = (GetRootNode() != nullptr);
    if (bHasAnimBPGraph)
    {
        // When an Animation Blueprint subclass defines its own AnimGraph (e.g. V3D Native Animation Graph
        // node wired into Control Rig -> Output Pose), let the AnimBP graph drive evaluation.
        if (!HasActivePostEvaluatePass())
        {
            return false;
        }
        EvaluateAnimationNode(Output);
        PostEvaluateEntityPose(Output);
        return true;
    }

    if (!bUseNativeGraph && !HasActivePostEvaluatePass())
    {
        return false;
    }

    if (bUseNativeGraph)
    {
        EvaluateNativeGraphPose(Output);
    }
    else
    {
        Output.ResetToRefPose();
    }

    PostEvaluateEntityPose(Output);
    return true;
}

bool FEntityAnimInstanceProxy::Evaluate_WithRoot(FPoseContext& Output, FAnimNode_Base* Root)
{
    if (Root != nullptr)
    {
        if (!HasActivePostEvaluatePass())
        {
            return false;
        }
        EvaluateAnimationNode_WithRoot(Output, Root);
        PostEvaluateEntityPose(Output);
        return true;
    }
    return Evaluate(Output);
}

// ============================================================================
// UEntityAnimInstance
// ============================================================================

void UEntityAnimInstance::EnsureEntityLayersInitialized()
{
    if (EntityLayers.Num() != MaxEntityBlendLayers)
    {
        EntityLayers.SetNum(MaxEntityBlendLayers);
    }
}

void UEntityAnimInstance::NativeInitializeAnimation()
{
    Super::NativeInitializeAnimation();
    EnsureEntityLayersInitialized();
}

FAnimInstanceProxy* UEntityAnimInstance::CreateAnimInstanceProxy()
{
    return new FEntityAnimInstanceProxy(this);
}

void UEntityAnimInstance::DestroyAnimInstanceProxy(FAnimInstanceProxy* InProxy)
{
    delete InProxy;
}

void UEntityAnimInstance::RegisterClip(const FName ClipName, UAnimSequence* Sequence)
{
    check(IsInGameThread());
    if (ClipName.IsNone() || !IsValid(Sequence))
    {
        return;
    }
    RegisteredClips.Add(ClipName, Sequence);
}

void UEntityAnimInstance::RegisterClips(const TMap<FName, TObjectPtr<UAnimSequence>>& Clips)
{
    check(IsInGameThread());
    if (USkeletalMeshComponent* Mesh = GetSkelMeshComponent())
    {
        Mesh->HandleExistingParallelEvaluationTask(true, true);
    }
    RegisteredClips.Reset();
    for (const TPair<FName, TObjectPtr<UAnimSequence>>& Pair : Clips)
    {
        if (!Pair.Key.IsNone() && IsValid(Pair.Value))
        {
            RegisteredClips.Add(Pair.Key, Pair.Value);
        }
    }
}

void UEntityAnimInstance::ClearRegisteredClips()
{
    check(IsInGameThread());
    if (USkeletalMeshComponent* Mesh = GetSkelMeshComponent())
    {
        Mesh->HandleExistingParallelEvaluationTask(true, true);
    }
    RegisteredClips.Reset();
    EnsureEntityLayersInitialized();
    for (FEntityAnimLayerState& L : EntityLayers)
    {
        L = FEntityAnimLayerState();
    }
}

UAnimSequence* UEntityAnimInstance::FindClip(const FString& ClipName) const
{
    if (ClipName.IsEmpty())
    {
        return nullptr;
    }

    if (const TObjectPtr<UAnimSequence>* Exact = RegisteredClips.Find(FName(*ClipName)); Exact && IsValid(*Exact))
    {
        return Exact->Get();
    }

    const FString QueryKey = V3DModelAnimation::ResolveAnimationKey(ClipName);
    if (!QueryKey.IsEmpty())
    {
        for (const TPair<FName, TObjectPtr<UAnimSequence>>& Pair : RegisteredClips)
        {
            if (!IsValid(Pair.Value))
            {
                continue;
            }
            if (V3DModelAnimation::ResolveAnimationKey(Pair.Key.ToString()) == QueryKey)
            {
                return Pair.Value.Get();
            }
        }
    }

    if (ClipName.StartsWith(TEXT("/")))
    {
        return LoadObject<UAnimSequence>(nullptr, *ClipName);
    }
    return nullptr;
}

bool UEntityAnimInstance::PlayEntityAnimation(const FString& AnimName, const bool bLoop, const float PlayRate,
    const float BlendTime, const float Weight, const int32 Layer)
{
    check(IsInGameThread());
    EnsureEntityLayersInitialized();
    const int32 SafeLayer = FMath::Clamp(Layer, 0, MaxEntityBlendLayers - 1);
    UAnimSequence* Clip = FindClip(AnimName);
    if (!IsValid(Clip))
    {
        return false;
    }

    const float SafeRate = FMath::IsFinite(PlayRate) ? FMath::Clamp(PlayRate, -10.0f, 10.0f) : 1.0f;
    const float SafeBlend = FMath::IsFinite(BlendTime) ? FMath::Clamp(BlendTime, 0.0f, 5.0f) : 0.25f;
    const float SafeWeight = FMath::IsFinite(Weight) ? FMath::Clamp(Weight, 0.0f, 1.0f) : 1.0f;

    FEntityAnimLayerState& L = EntityLayers[SafeLayer];
    if (L.bActive && IsValid(L.ActiveClip) && L.ActiveClip.Get() != Clip && SafeBlend > KINDA_SMALL_NUMBER)
    {
        L.PreviousClip = L.ActiveClip;
        L.PreviousTime = L.Time;
        L.bPreviousLoop = L.bLoop;
        L.CrossfadeAlpha = 0.0f;
        L.CrossfadeDuration = SafeBlend;
    }
    else
    {
        L.PreviousClip = nullptr;
        L.CrossfadeAlpha = 1.0f;
        L.CrossfadeDuration = SafeBlend;
    }

    if (L.ActiveClip.Get() != Clip)
    {
        L.Time = 0.0f;
    }
    L.ActiveClip = Clip;
    L.PlayRate = SafeRate;
    L.bLoop = bLoop;
    L.TargetWeight = SafeWeight;
    L.WeightBlendRate = (SafeBlend > KINDA_SMALL_NUMBER) ? (1.0f / SafeBlend) : 100.0f;
    if (SafeBlend <= KINDA_SMALL_NUMBER)
    {
        L.CurrentWeight = SafeWeight;
    }
    L.bActive = true;
    return true;
}

bool UEntityAnimInstance::BlendEntityAnimation(const FString& AnimName, const float Weight, const float BlendTime,
    const bool bLoop, const float PlayRate, const int32 Layer)
{
    return PlayEntityAnimation(AnimName, bLoop, PlayRate, BlendTime, Weight, Layer);
}

bool UEntityAnimInstance::StopEntityAnimation(const float BlendOutTime, const int32 Layer)
{
    check(IsInGameThread());
    EnsureEntityLayersInitialized();
    const float SafeBlend = FMath::IsFinite(BlendOutTime) ? FMath::Clamp(BlendOutTime, 0.0f, 5.0f) : 0.25f;
    const float Rate = (SafeBlend > KINDA_SMALL_NUMBER) ? (1.0f / SafeBlend) : 100.0f;

    bool bStoppedAny = false;
    const int32 StartIdx = (Layer < 0) ? 0 : FMath::Clamp(Layer, 0, MaxEntityBlendLayers - 1);
    const int32 EndIdx = (Layer < 0) ? (MaxEntityBlendLayers - 1) : StartIdx;

    for (int32 i = StartIdx; i <= EndIdx; ++i)
    {
        FEntityAnimLayerState& L = EntityLayers[i];
        if (!L.bActive)
        {
            continue;
        }
        L.TargetWeight = 0.0f;
        L.WeightBlendRate = Rate;
        if (SafeBlend <= KINDA_SMALL_NUMBER)
        {
            L.CurrentWeight = 0.0f;
            L.bActive = false;
            L.ActiveClip = nullptr;
            L.PreviousClip = nullptr;
        }
        bStoppedAny = true;
    }
    return bStoppedAny;
}

bool UEntityAnimInstance::SetEntityAnimationRate(const float PlayRate, const int32 Layer)
{
    check(IsInGameThread());
    if (!FMath::IsFinite(PlayRate))
    {
        return false;
    }
    EnsureEntityLayersInitialized();
    const int32 SafeLayer = FMath::Clamp(Layer, 0, MaxEntityBlendLayers - 1);
    FEntityAnimLayerState& L = EntityLayers[SafeLayer];
    if (!L.bActive)
    {
        return false;
    }
    L.PlayRate = FMath::Clamp(PlayRate, -10.0f, 10.0f);
    return true;
}

bool UEntityAnimInstance::SetEntityAnimationWeight(const float Weight, const float BlendTime, const int32 Layer)
{
    check(IsInGameThread());
    if (!FMath::IsFinite(Weight))
    {
        return false;
    }
    EnsureEntityLayersInitialized();
    const int32 SafeLayer = FMath::Clamp(Layer, 0, MaxEntityBlendLayers - 1);
    FEntityAnimLayerState& L = EntityLayers[SafeLayer];
    if (!L.bActive)
    {
        return false;
    }
    const float SafeBlend = FMath::IsFinite(BlendTime) ? FMath::Clamp(BlendTime, 0.0f, 5.0f) : 0.20f;
    L.TargetWeight = FMath::Clamp(Weight, 0.0f, 1.0f);
    L.WeightBlendRate = (SafeBlend > KINDA_SMALL_NUMBER) ? (1.0f / SafeBlend) : 100.0f;
    if (SafeBlend <= KINDA_SMALL_NUMBER)
    {
        L.CurrentWeight = L.TargetWeight;
    }
    return true;
}

bool UEntityAnimInstance::IsEntityAnimationPlaying(const int32 Layer) const
{
    if (!EntityLayers.IsValidIndex(Layer))
    {
        return false;
    }
    return EntityLayers[Layer].bActive && IsValid(EntityLayers[Layer].ActiveClip);
}

bool UEntityAnimInstance::AddCustomAnimNotify(const FString& AnimName, const float TriggerTime, const FString& NotifyType,
    const FString& Payload, const bool bNormalized, const float Volume, const float Pitch)
{
    UAnimSequence* Seq = FindClip(AnimName);
    if (!IsValid(Seq) || !FMath::IsFinite(TriggerTime))
    {
        return false;
    }
    FEntityCustomAnimNotify Entry;
    Entry.NotifyType = NotifyType.IsEmpty() ? TEXT("footstep") : NotifyType;
    Entry.TriggerTime = FMath::Max(0.0f, TriggerTime);
    Entry.bNormalized = bNormalized;
    Entry.Payload = Payload;
    Entry.Volume = FMath::IsFinite(Volume) ? FMath::Clamp(Volume, 0.0f, 4.0f) : 1.0f;
    Entry.Pitch = FMath::IsFinite(Pitch) ? FMath::Clamp(Pitch, 0.25f, 4.0f) : 1.0f;

    TArray<FEntityCustomAnimNotify>& List = CustomSequenceNotifies.FindOrAdd(Seq);
    if (List.Num() >= 64)
    {
        return false;
    }
    List.Add(MoveTemp(Entry));
    return true;
}

bool UEntityAnimInstance::ClearCustomAnimNotifies(const FString& AnimName)
{
    if (AnimName.IsEmpty())
    {
        CustomSequenceNotifies.Empty();
        return true;
    }
    UAnimSequence* Seq = FindClip(AnimName);
    if (!IsValid(Seq))
    {
        return false;
    }
    return CustomSequenceNotifies.Remove(Seq) > 0;
}

int32 UEntityAnimInstance::GetCustomAnimNotifyCount(const FString& AnimName) const
{
    UAnimSequence* Seq = FindClip(AnimName);
    if (!IsValid(Seq))
    {
        return 0;
    }
    const TArray<FEntityCustomAnimNotify>* List = CustomSequenceNotifies.Find(Seq);
    return List ? List->Num() : 0;
}

const TArray<FEntityCustomAnimNotify>* UEntityAnimInstance::FindCustomNotifiesForSequenceGT(const UAnimSequence* Sequence) const
{
    if (!Sequence)
    {
        return nullptr;
    }
    return CustomSequenceNotifies.Find(Sequence);
}
