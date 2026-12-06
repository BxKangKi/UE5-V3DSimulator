// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file EntityAnimInstance.h
 * Role: Generic animation instance and extensible native proxy for any skeletal entity in V3DSimulator.
 * Key responsibilities:
 *   - Manages a GC-safe clip library (RegisteredClips) addressable by name or canonical V3D key.
 *   - Provides a multi-layer, smoothly crossfading & weight-blended animation playback API
 *     callable from C++, Blueprint, and Lua (model.anim.play / blend / stop / setRate / setWeight).
 *   - Exposes EvaluateNativeGraphPose() for both pure C++ playback and AnimBP composition
 *     via FAnimNode_EntityNativeGraph (enabling downstream Control Rig / IK / layered nodes).
 *   - Serves as the base class for UCharacterAnimInstance.
 */

#pragma once

#include "CoreMinimal.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimInstanceProxy.h"
#include "Animation/AnimNodeBase.h"
#include "EntityAnimInstance.generated.h"

class UAnimSequence;
class USkeletalMeshComponent;

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FEntityCustomAnimNotify
{
    GENERATED_BODY()

    /** Notify type: "footstep", "sound", or "event". */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Entity|Animation")
    FString NotifyType = TEXT("footstep");

    /** Trigger time in seconds, or normalized [0..1] phase when bNormalized is true. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Entity|Animation")
    float TriggerTime = 0.0f;

    /** When true, TriggerTime is interpreted as normalized [0..1] clip progress. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Entity|Animation")
    bool bNormalized = false;

    /** Optional payload: bone/socket name ("foot_l"/"foot_r"), sound ref ("v3d://sound/..."), or event name. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Entity|Animation")
    FString Payload;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Entity|Animation")
    float Volume = 1.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Entity|Animation")
    float Pitch = 1.0f;
};

USTRUCT(BlueprintType)
struct V3DSIMULATOR_API FEntityAnimLayerState
{
    GENERATED_BODY()

    UPROPERTY(Transient)
    TObjectPtr<UAnimSequence> ActiveClip = nullptr;

    UPROPERTY(Transient)
    TObjectPtr<UAnimSequence> PreviousClip = nullptr;

    float Time = 0.0f;
    float PreviousTime = 0.0f;
    float PlayRate = 1.0f;
    float TargetWeight = 0.0f;
    float CurrentWeight = 0.0f;
    float WeightBlendRate = 4.0f;
    float CrossfadeAlpha = 1.0f;
    float CrossfadeDuration = 0.25f;
    bool bLoop = true;
    bool bPreviousLoop = true;
    bool bActive = false;
};

/**
 * Detached worker-thread snapshot of a single entity animation blend layer.
 * Written exclusively on the game thread in PreEvaluateEntityGraph; read-only on worker threads.
 */
struct FEntityAnimLayerSnapshot
{
    const UAnimSequence* ActiveClip = nullptr;
    const UAnimSequence* PreviousClip = nullptr;
    float Time = 0.0f;
    float PreviousTime = 0.0f;
    float Weight = 0.0f;
    float CrossfadeAlpha = 1.0f;
    bool bLoop = true;
    bool bPreviousLoop = true;
};

/**
 * Extensible native animation proxy shared by UEntityAnimInstance and subclasses (such as UCharacterAnimInstance).
 * Supports both standalone C++ evaluation (no AnimBP required) and AnimBP graph composition via
 * FAnimNode_EntityNativeGraph so downstream Control Rig or IK nodes can consume the native pose.
 */
class V3DSIMULATOR_API FEntityAnimInstanceProxy : public FAnimInstanceProxy
{
public:
    static constexpr int32 MaxBlendLayers = 4;

    explicit FEntityAnimInstanceProxy(UAnimInstance* Instance);
    virtual ~FEntityAnimInstanceProxy() override = default;

    /**
     * Evaluates the complete native C++ animation graph (subclass base pose + Lua/Entity blend layers).
     * Called directly by FAnimNode_EntityNativeGraph::Evaluate_AnyThread inside AnimBPs,
     * and by Evaluate() when no AnimBP root node is present.
     */
    void EvaluateNativeGraphPose(FPoseContext& Output);

    static void EvaluateSequencePose(const UAnimSequence* Seq, float TimeSec, bool bLoop, FPoseContext& OutPose);
    static void EvaluateNormalizedSequencePose(const UAnimSequence* Seq, float NormalizedPhase, FPoseContext& OutPose);
    static void BlendPoseInto(FPoseContext& Dest, const FPoseContext& Src, float Alpha);

protected:
    virtual void PreEvaluateAnimation(UAnimInstance* Instance) override;
    virtual bool Evaluate(FPoseContext& Output) override;
    virtual bool Evaluate_WithRoot(FPoseContext& Output, FAnimNode_Base* Root) override;

    /** Game-thread hook for subclasses to copy detached state and advance native state machines. */
    virtual void PreEvaluateEntityGraph(UEntityAnimInstance* EntityInst, USkeletalMeshComponent* Mesh, float DeltaSeconds);

    /** Worker-thread hook for subclasses to evaluate their base native pose before entity blend layers. */
    virtual void EvaluateBaseNativePose(FPoseContext& Output);

    /** Worker-thread hook for post-graph passes (e.g. ragdoll recovery snapshot & dynamic hair). */
    virtual void PostEvaluateEntityPose(FPoseContext& Output);

    /** Returns true when a subclass post-pass needs to run even if an AnimBP owns the root graph. */
    virtual bool HasActivePostEvaluatePass() const { return false; }

    /** Game-thread helper to fire AnimNotifies crossed during [PrevTime, CurrTime]. */
    virtual void DispatchSequenceNotifiesGT(UAnimInstance* Inst, USkeletalMeshComponent* MeshComp,
        UAnimSequence* Seq, float PrevTime, float CurrTime, bool bLooping) const;

    FEntityAnimLayerSnapshot LayerSnapshots[MaxBlendLayers];
    bool bHasActiveEntityLayers = false;
    bool bUseNativeGraph = true;
    double PreviousEntityEvalTime = 0.0;
    bool bHasPreviousEntityEvalTime = false;
};

/**
 * Generic entity animation instance usable on any skeletal actor (NPCs, props, monsters, vehicles, characters).
 * Provides clip registration and multi-layer play/blend/stop/rate/weight controls accessible from C++, BP, and Lua.
 */
UCLASS(Blueprintable)
class V3DSIMULATOR_API UEntityAnimInstance : public UAnimInstance
{
    GENERATED_BODY()

public:
    static constexpr int32 MaxEntityBlendLayers = FEntityAnimInstanceProxy::MaxBlendLayers;

    /** When true, evaluates the native C++ animation graph (directly if no AnimBP graph, or via FAnimNode_EntityNativeGraph). */
    UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category="Entity|Animation")
    bool bUseNativeAnimationGraph = true;

    /** Registers a named animation sequence into this entity's runtime clip library. */
    UFUNCTION(BlueprintCallable, Category="Entity|Animation")
    void RegisterClip(FName ClipName, UAnimSequence* Sequence);

    /** Replaces this entity's runtime clip library (e.g. from a loaded .v3d model). */
    void RegisterClips(const TMap<FName, TObjectPtr<UAnimSequence>>& Clips);

    /** Clears all runtime-registered clips and stops active entity layers. */
    UFUNCTION(BlueprintCallable, Category="Entity|Animation")
    void ClearRegisteredClips();

    /** Resolves a clip by exact name, canonical V3D key, or asset object path. */
    UFUNCTION(BlueprintPure, Category="Entity|Animation", meta=(BlueprintThreadSafe))
    UAnimSequence* FindClip(const FString& ClipName) const;

    /**
     * Plays an animation on the given layer (default Layer 0) with smooth crossfade and weight blending.
     * Callable from C++, Blueprint, and Lua (model.anim.play).
     */
    UFUNCTION(BlueprintCallable, Category="Entity|Animation")
    bool PlayEntityAnimation(const FString& AnimName, bool bLoop = true, float PlayRate = 1.0f,
        float BlendTime = 0.25f, float Weight = 1.0f, int32 Layer = 0);

    /**
     * Blends an animation onto a target blend layer (default Layer 1) with configurable weight and blend duration.
     * Callable from C++, Blueprint, and Lua (model.anim.blend).
     */
    UFUNCTION(BlueprintCallable, Category="Entity|Animation")
    bool BlendEntityAnimation(const FString& AnimName, float Weight = 1.0f, float BlendTime = 0.25f,
        bool bLoop = true, float PlayRate = 1.0f, int32 Layer = 1);

    /**
     * Smoothly fades out and stops a specific layer, or all layers when Layer < 0.
     * Callable from C++, Blueprint, and Lua (model.anim.stop).
     */
    UFUNCTION(BlueprintCallable, Category="Entity|Animation")
    bool StopEntityAnimation(float BlendOutTime = 0.25f, int32 Layer = -1);

    /** Updates playback speed on a layer. Callable from C++, Blueprint, and Lua (model.anim.setRate). */
    UFUNCTION(BlueprintCallable, Category="Entity|Animation")
    bool SetEntityAnimationRate(float PlayRate, int32 Layer = 0);

    /** Smoothly interpolates blend weight on a layer. Callable from C++, Blueprint, and Lua (model.anim.setWeight). */
    UFUNCTION(BlueprintCallable, Category="Entity|Animation")
    bool SetEntityAnimationWeight(float Weight, float BlendTime = 0.20f, int32 Layer = 1);

    /** Returns true if the given layer currently has an active playing or fading animation. */
    UFUNCTION(BlueprintPure, Category="Entity|Animation", meta=(BlueprintThreadSafe))
    bool IsEntityAnimationPlaying(int32 Layer = 0) const;

    /** Registers a runtime custom notify (footstep, sound, or event) on a named animation clip. */
    UFUNCTION(BlueprintCallable, Category="Entity|Animation")
    bool AddCustomAnimNotify(const FString& AnimName, float TriggerTime, const FString& NotifyType,
        const FString& Payload = TEXT(""), bool bNormalized = false, float Volume = 1.0f, float Pitch = 1.0f);

    /** Clears custom notifies for a specific clip, or all clips when AnimName is empty. */
    UFUNCTION(BlueprintCallable, Category="Entity|Animation")
    bool ClearCustomAnimNotifies(const FString& AnimName = TEXT(""));

    /** Returns the number of custom notifies registered on a clip. */
    UFUNCTION(BlueprintPure, Category="Entity|Animation")
    int32 GetCustomAnimNotifyCount(const FString& AnimName) const;

    /** Game-thread lookup of custom notifies associated with a sequence pointer. */
    const TArray<FEntityCustomAnimNotify>* FindCustomNotifiesForSequenceGT(const UAnimSequence* Sequence) const;

    /** Game-thread accessor used by FEntityAnimInstanceProxy::PreEvaluateAnimation. */
    TArray<FEntityAnimLayerState>& GetMutableEntityLayersGT() { return EntityLayers; }

    /** Ensures EntityLayers has exactly MaxEntityBlendLayers entries. */
    void EnsureEntityLayersInitialized();

protected:
    virtual void NativeInitializeAnimation() override;
    virtual FAnimInstanceProxy* CreateAnimInstanceProxy() override;
    virtual void DestroyAnimInstanceProxy(FAnimInstanceProxy* InProxy) override;

    /** GC-tracked clip library populated from .v3d models or C++/Blueprint callers. */
    UPROPERTY(Transient)
    TMap<FName, TObjectPtr<UAnimSequence>> RegisteredClips;

    /** GC-tracked multi-layer blend states driven by C++/Blueprint/Lua animation commands. */
    UPROPERTY(Transient)
    TArray<FEntityAnimLayerState> EntityLayers;

    /** Runtime custom notifies keyed by UAnimSequence object key (game-thread only). */
    TMap<TWeakObjectPtr<const UAnimSequence>, TArray<FEntityCustomAnimNotify>> CustomSequenceNotifies;
};
