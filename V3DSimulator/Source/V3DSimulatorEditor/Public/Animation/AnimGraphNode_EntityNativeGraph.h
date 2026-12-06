// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file AnimGraphNode_EntityNativeGraph.h
 * Role: UncookedOnly AnimGraph node exposing FAnimNode_EntityNativeGraph inside Animation Blueprints
 * inheriting from UEntityAnimInstance or UCharacterAnimInstance so Control Rig and other pose
 * nodes can be wired downstream of the native C++ animation graph without EditorOnly module warnings.
 */

#pragma once

#include "CoreMinimal.h"
#include "AnimGraphNode_Base.h"
#include "Character/AnimNode_EntityNativeGraph.h"
#include "AnimGraphNode_EntityNativeGraph.generated.h"

UCLASS()
class V3DSIMULATOREDITOR_API UAnimGraphNode_EntityNativeGraph : public UAnimGraphNode_Base
{
    GENERATED_BODY()

public:
    UPROPERTY(EditAnywhere, Category="Settings")
    FAnimNode_EntityNativeGraph Node;

    virtual FText GetNodeTitle(ENodeTitleType::Type TitleType) const override;
    virtual FText GetTooltipText() const override;
    virtual FString GetNodeCategory() const override;
    virtual FLinearColor GetNodeTitleColor() const override;
};
