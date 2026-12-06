// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file MultiplayerWorldStateActor.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "MultiplayerWorldStateActor.generated.h"

/**
 * Small replicated authority state that tells clients which downloaded world folder
 * the server is running. Clients still stream their own render-only .v3d data locally;
 * the server stays authoritative for gameplay, collision and simulation.
 */
UCLASS(BlueprintType)
class V3DSIMULATOR_API AMultiplayerWorldStateActor : public AActor
{
    GENERATED_BODY()

public:
    AMultiplayerWorldStateActor();

    static AMultiplayerWorldStateActor* SpawnOrUpdateForWorld(UObject* WorldContextObject, const FString& InWorldFolderName);

    UFUNCTION(BlueprintCallable, Category="Multiplayer")
    void SetWorldFolderName(const FString& InWorldFolderName);

    UFUNCTION(BlueprintPure, Category="Multiplayer")
    const FString& GetWorldFolderName() const { return WorldFolderName; }

    static void UpdateCreativeRagdollEnabledForWorld(UObject* WorldContextObject, bool bEnabled);

    UFUNCTION(BlueprintCallable, Category="Multiplayer")
    void SetCreativeRagdollEnabled(bool bEnabled);

    UFUNCTION(BlueprintPure, Category="Multiplayer")
    bool IsCreativeRagdollEnabled() const { return bCreativeRagdollEnabled; }

    /** Unreliable cosmetic event; clients choose independently from the same authored list. */
    UFUNCTION(NetMulticast, Reliable) void MulticastSoundEvent(FName Event, FVector Location, bool bStop = false);

protected:
    virtual void BeginPlay() override;
    virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

protected:
    UPROPERTY(ReplicatedUsing=OnRep_WorldFolderName)
    FString WorldFolderName;

    UPROPERTY(ReplicatedUsing=OnRep_CreativeRagdollEnabled)
    bool bCreativeRagdollEnabled = true;

private:
    UFUNCTION()
    void OnRep_WorldFolderName();

    UFUNCTION()
    void OnRep_CreativeRagdollEnabled();

    void ApplyWorldFolderName() const;
    void ApplyCreativeRagdollEnabled() const;
};
