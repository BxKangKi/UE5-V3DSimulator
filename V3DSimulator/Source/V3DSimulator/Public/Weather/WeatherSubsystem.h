// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file WeatherSubsystem.h
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * Declares interface, lifetime, and data-ownership contracts; see the matching implementation for behavior.
 */

#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "TimerManager.h"
#include "WeatherSubsystem.generated.h"

class AActor;
class USceneComponent;
class UWorldData;
class UMaterialInterface;

/**
 * Runtime owner for weather state and the editor-assigned weather effect actor.
 *
 * Design goals:
 * - project.json owns deterministic weather tick/range settings;
 * - the subsystem owns no permanent world actor reference across level travel;
 * - clear weather stops precipitation and retires the actor after the stored surface water dries;
 * - all UObject work is game-thread only;
 * - console and future chat commands use the same ApplyWeather entry point.
 */
class UTextureRenderTarget2D;

UCLASS()
class V3DSIMULATOR_API UWeatherSubsystem : public UGameInstanceSubsystem
{
    GENERATED_BODY()

public:
    virtual void Deinitialize() override;

    void ConfigureWeatherAssets(TSubclassOf<AActor> InWeatherActorClass, UMaterialInterface* InSurfaceMaterial);
    void ConfigureFromWorldData(UWorldData* InWorldData);
    void SetWeatherCamera(USceneComponent* InCamera);

    /** Applies a state immediately. DurationSeconds < 0 uses level tick-duration rules (auto-timer when bFromCommand is true). */
    bool ApplyWeather(const FString& Preset, float Intensity, bool bEnabled, float DurationSeconds = -1.0f, bool bFromCommand = false);

    /** Explicitly releases the effect actor and timer. Safe to call repeatedly during world teardown. */
    void StopWeather();

    /** End this world session, including any snow or water still drying on its receivers. */
    void ShutdownWeather();

    UFUNCTION(BlueprintPure, Category="Weather")
    FString GetCurrentWeatherPreset() const { return CurrentPreset; }

    UFUNCTION(BlueprintPure, Category="Weather")
    float GetCurrentWeatherIntensity() const { return CurrentIntensity; }

    UFUNCTION(BlueprintPure, Category="Weather")
    bool IsWeatherActive() const { return bWeatherSystemEnabled; }

    UFUNCTION(BlueprintPure, Category="Weather")
    bool HasActiveSurfaceDeposits() const;

    UTextureRenderTarget2D* GetRoofDepthRenderTarget() const;

    UFUNCTION(BlueprintPure, Category="Weather")
    float GetRemainingWeatherDurationSeconds() const;

private:
    UPROPERTY(Transient)
    TSubclassOf<AActor> WeatherActorClass;

    UPROPERTY(Transient) TObjectPtr<UMaterialInterface> SurfaceMaterial;

    UPROPERTY(Transient)
    TObjectPtr<UWorldData> WorldData;

    UPROPERTY(Transient)
    TWeakObjectPtr<USceneComponent> WeatherCamera;

    UPROPERTY(Transient)
    TWeakObjectPtr<AActor> ActiveWeatherActor;

    FTimerHandle WeatherTickHandle;
    FTSTicker::FDelegateHandle CameraFollowTickerHandle;
    float WaterBoundsSyncAccumulator = 0.0f;
    FString CurrentPreset = TEXT("clear");
    float CurrentIntensity = 1.0f;
    int32 RemainingWeatherTicks = 0;
    bool bWeatherSystemEnabled = false;
    bool bCommandOverrideActive = false;
    // Blueprint weather events may request another state while one is being published.
    // Coalesce re-entrant publication onto the next game tick instead of recursing.
    bool bApplyingEffectActorState = false;
    bool bPendingEffectActorState = false;

    void RestartTickTimer();
    void WeatherTick();
    void ChooseNextAutomaticWeather();
    void ApplyEffectActorState();
    void StartCameraFollowTicker();
    void StopCameraFollowTicker();
    bool TickWeatherActorFollow(float DeltaTime);
    void DestroyEffectActor();
    void ResetWaterRainRippleMPC();
    int32 ResolveRandomDurationTicks() const;
    float GetTickIntervalSeconds() const;
    static FString NormalizePreset(const FString& Preset);
};
