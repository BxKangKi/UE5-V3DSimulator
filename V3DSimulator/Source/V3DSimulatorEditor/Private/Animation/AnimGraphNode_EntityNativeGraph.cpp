// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#include "Animation/AnimGraphNode_EntityNativeGraph.h"

#define LOCTEXT_NAMESPACE "V3DSimulatorAnimGraph"

FText UAnimGraphNode_EntityNativeGraph::GetNodeTitle(ENodeTitleType::Type /*TitleType*/) const
{
    return LOCTEXT("EntityNativeGraphTitle", "V3D Native Animation Graph");
}

FText UAnimGraphNode_EntityNativeGraph::GetTooltipText() const
{
    return LOCTEXT(
        "EntityNativeGraphTooltip",
        "Outputs the completed native C++ animation graph pose from UEntityAnimInstance / UCharacterAnimInstance "
        "(including locomotion, turn-in-place, gaze-locked strafe, and Lua blend layers) for downstream Control Rig or IK nodes.");
}

FString UAnimGraphNode_EntityNativeGraph::GetNodeCategory() const
{
    return TEXT("V3D Simulator");
}

FLinearColor UAnimGraphNode_EntityNativeGraph::GetNodeTitleColor() const
{
    return FLinearColor(0.18f, 0.56f, 0.88f, 1.0f);
}

#undef LOCTEXT_NAMESPACE
