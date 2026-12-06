// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#include "Character/AnimNode_EntityNativeGraph.h"
#include "Character/EntityAnimInstance.h"

void FAnimNode_EntityNativeGraph::PreUpdate(const UAnimInstance* InAnimInstance)
{
    bBoundToEntityProxy = (InAnimInstance != nullptr && InAnimInstance->IsA<UEntityAnimInstance>());
}

void FAnimNode_EntityNativeGraph::Initialize_AnyThread(const FAnimationInitializeContext& Context)
{
    FAnimNode_Base::Initialize_AnyThread(Context);
}

void FAnimNode_EntityNativeGraph::CacheBones_AnyThread(const FAnimationCacheBonesContext& Context)
{
    FAnimNode_Base::CacheBones_AnyThread(Context);
}

void FAnimNode_EntityNativeGraph::Update_AnyThread(const FAnimationUpdateContext& Context)
{
    FAnimNode_Base::Update_AnyThread(Context);
}

void FAnimNode_EntityNativeGraph::Evaluate_AnyThread(FPoseContext& Output)
{
    if (bBoundToEntityProxy && Output.AnimInstanceProxy != nullptr)
    {
        static_cast<FEntityAnimInstanceProxy*>(Output.AnimInstanceProxy)->EvaluateNativeGraphPose(Output);
        return;
    }
    Output.ResetToRefPose();
}

void FAnimNode_EntityNativeGraph::GatherDebugData(FNodeDebugData& DebugData)
{
    const FString DebugLine = DebugData.GetNodeName(this);
    DebugData.AddDebugItem(DebugLine);
}
