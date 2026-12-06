// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file AnimNode_EntityNativeGraph.h
 * Role: Runtime AnimGraph source node that outputs the completed native C++ animation graph pose
 * from UEntityAnimInstance / UCharacterAnimInstance so Animation Blueprints can wire downstream
 * Control Rig, IK, Aim Offset, or Layered Blend nodes directly onto it.
 */

#pragma once

#include "CoreMinimal.h"
#include "Animation/AnimNodeBase.h"
#include "AnimNode_EntityNativeGraph.generated.h"

USTRUCT(BlueprintInternalUseOnly)
struct V3DSIMULATOR_API FAnimNode_EntityNativeGraph : public FAnimNode_Base
{
    GENERATED_BODY()

    virtual bool HasPreUpdate() const override { return true; }
    virtual void PreUpdate(const UAnimInstance* InAnimInstance) override;
    virtual void Initialize_AnyThread(const FAnimationInitializeContext& Context) override;
    virtual void CacheBones_AnyThread(const FAnimationCacheBonesContext& Context) override;
    virtual void Update_AnyThread(const FAnimationUpdateContext& Context) override;
    virtual void Evaluate_AnyThread(FPoseContext& Output) override;
    virtual void GatherDebugData(FNodeDebugData& DebugData) override;

private:
    bool bBoundToEntityProxy = false;
};
