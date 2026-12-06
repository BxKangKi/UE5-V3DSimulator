// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file ActorHelper.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "Components/SceneComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "GameFramework/Actor.h"

struct FActorHelper
{
    template <typename T>
    static T* SpawnActorDeferred(UWorld* World, UClass* Class, const FTransform& Transform, const FActorSpawnParameters& Params)
    {
        if (!IsValid(World) || !IsValid(Class))
        {
            return nullptr;
        }
        static_assert(TIsDerivedFrom<T, AActor>::Value, "T must be a AActor");
        return World->SpawnActorDeferred<T>(Class, Transform, Params.Owner, Params.Instigator, Params.SpawnCollisionHandlingOverride);
    }

    /** Attachment changes run on the game thread after physics releases the child. */
    static void DetachParent(USceneComponent* Child, const FDetachmentTransformRules& Rules)
    {
        if (IsValid(Child)) Child->DetachFromComponent(Rules);
    }

    static void AttachParent(USceneComponent* Child, USceneComponent* Parent, const FAttachmentTransformRules& Rules)
    {
        if (IsValid(Child) && IsValid(Parent)) Child->AttachToComponent(Parent, Rules, NAME_None);
    }
};

namespace V3DSubsystemUtils
{
    template <typename SubsystemType>
    FORCEINLINE SubsystemType* FindGameInstanceSubsystem(const UObject* WorldContextObject)
    {
        static_assert(TIsDerivedFrom<SubsystemType, UGameInstanceSubsystem>::Value,
            "SubsystemType must derive from UGameInstanceSubsystem");
        if (!IsValid(WorldContextObject))
        {
            return nullptr;
        }
        if (const UGameInstance* GameInstance = Cast<UGameInstance>(WorldContextObject))
        {
            return const_cast<UGameInstance*>(GameInstance)->GetSubsystem<SubsystemType>();
        }
        if (const UGameInstanceSubsystem* GameInstanceSubsystem = Cast<UGameInstanceSubsystem>(WorldContextObject))
        {
            if (UGameInstance* GameInstance = GameInstanceSubsystem->GetGameInstance())
            {
                return GameInstance->GetSubsystem<SubsystemType>();
            }
        }
        if (UWorld* World = WorldContextObject->GetWorld())
        {
            if (UGameInstance* GameInstance = World->GetGameInstance())
            {
                return GameInstance->GetSubsystem<SubsystemType>();
            }
        }
        return nullptr;
    }
}
