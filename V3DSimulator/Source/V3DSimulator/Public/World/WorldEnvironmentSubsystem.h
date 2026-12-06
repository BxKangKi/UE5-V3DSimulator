// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#pragma once
#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "World/WorldEnvironmentConfig.h"
#include "System/RuntimeSoundSubsystem.h"
#include "System/V3DSoundPlayback.h"
#include "TimerManager.h"
#include "WorldEnvironmentSubsystem.generated.h"

class USoundBase;
class UAudioComponent;
class UReverbEffect;
class USoundAttenuation;
struct FStreamableHandle;

USTRUCT()
struct FV3DLoadedSoundList
{
    GENERATED_BODY()
    UPROPERTY(Transient) TArray<TObjectPtr<USoundBase>> Sounds;
    bool bLoop = false;
};

USTRUCT()
struct FV3DManagedAmbientChannel
{
    GENERATED_BODY()

    FString SoundRef;
    UPROPERTY(Transient) TObjectPtr<UAudioComponent> Component;
    float TargetVolume = 0.0f;
    float FadeSeconds = 1.5f;
    float Pitch = 1.0f;
    bool bLoop = true;
    bool bExterior = true;
    bool bUnderwaterExempt = false;
};

UENUM(BlueprintType)
enum class EV3DEnclosureState : uint8
{
    Outdoor UMETA(DisplayName = "Outdoor"),
    Sheltered UMETA(DisplayName = "Sheltered"),
    Courtyard UMETA(DisplayName = "Courtyard"),
    Indoor UMETA(DisplayName = "Indoor")
};

/**
 * Bounded 32-ray geometry acoustics, dynamic room reverb, underwater detection,
 * footstep/water-movement SFX, and script-managed ambient audio channels.
 * Ambient sound selection and biome logic live in project Lua scripts;
 * this subsystem supplies the engine acoustics, reverb, and channel playback API.
 */
UCLASS()
class V3DSIMULATOR_API UWorldEnvironmentSubsystem : public UWorldSubsystem
{
    GENERATED_BODY()
public:
    virtual void Deinitialize() override;
    bool Configure(const TSharedPtr<FJsonObject>& Root, FString& Error);
    void Reset();

    // --- Acoustics & Environment Queries ---
    UFUNCTION(BlueprintPure, Category="World|Environment") bool IsListenerIndoors() const { return bListenerIndoors; }
    UFUNCTION(BlueprintPure, Category="World|Environment") bool IsListenerUnderwater() const { return bWasListenerInWater; }
    UFUNCTION(BlueprintPure, Category="World|Environment") EV3DEnclosureState GetEnclosureState() const { return EnclosureState; }
    UFUNCTION(BlueprintPure, Category="World|Environment") float GetEnclosureRatio() const { return SmoothedEnclosureRatio; }
    UFUNCTION(BlueprintPure, Category="World|Environment") float GetCeilingRatio() const { return SmoothedCeilingRatio; }
    UFUNCTION(BlueprintPure, Category="World|Environment") float GetWallRatio() const { return SmoothedWallRatio; }
    UFUNCTION(BlueprintPure, Category="World|Environment") float GetOutdoorEnclosureGain() const;
    UFUNCTION(BlueprintPure, Category="World|Environment") float GetReverbSendLevel() const { return CurrentReverbSendLevel; }
    UFUNCTION(BlueprintPure, Category="World|Environment") int32 GetActiveReverbPreset() const { return LastReverbBucket; }
    UFUNCTION(BlueprintPure, Category="World|Environment") FVector GetOpenPortalDirection() const { return SmoothedOpenPortalDir; }
    UFUNCTION(BlueprintPure, Category="World|Environment") float GetOpenPortalStrength() const { return SmoothedOpenPortalStrength; }

    // --- Script-Managed Ambient Channel & Reverb API ---
    bool SetAmbientChannel(FName Channel, const FString& SoundRef, float Volume, float FadeSeconds = 1.5f,
        bool bLoop = true, bool bExterior = true, bool bUnderwaterExempt = false, float Pitch = 1.0f);
    void StopAmbientChannel(FName Channel, float FadeSeconds = 0.5f);
    void StopAllAmbientChannels(float FadeSeconds = 0.25f);
    void SetReverbOverride(int32 PresetIndex, float WetLevel, float FadeSeconds = 0.35f);
    void SetAudioPaused(bool bPaused);

    // --- Footstep & Water Movement SFX ---
    void PlayDefaultFootstep(const FVector& Location, UObject* Emitter = nullptr);
    void PlayFootstepSound(USoundBase* Sound, const FVector& Location, float Volume = 1.0f,
        bool bLoop = false, UObject* Emitter = nullptr, UObject* LoopIdentity = nullptr, float Pitch = 1.f);
    void PlayWaterWadeStep(const FVector& Location, float SpeedAlpha = 0.6f, float DepthAlpha = 0.5f, UObject* Emitter = nullptr);
    void PlaySwimStroke(const FVector& Location, bool bSurfaceFreestyle, float SpeedAlpha = 0.6f, UObject* Emitter = nullptr);

    // --- Spatialization & Underwater Muffling ---
    void ApplySpatialAudio(UAudioComponent* Audio) const;
    void ApplyUnderwaterMuffle(UAudioComponent* Audio) const;
    USoundAttenuation* GetSpatialAttenuation() const { return SpatialAttenuation; }

private:
    FV3DEnvironmentConfig Config;
    FTimerHandle Timer;
    uint64 Generation = 0;
    TSharedPtr<FStreamableHandle> AssetLoad;
    UPROPERTY(Transient) TArray<TObjectPtr<UObject>> LoadedAssets;
    UPROPERTY(Transient) TMap<FString, FV3DLoadedSoundList> Defaults;
    UPROPERTY(Transient) TArray<TObjectPtr<UAudioComponent>> Effects;
    UPROPERTY(Transient) TMap<FName, FV3DManagedAmbientChannel> AmbientChannels;
    UPROPERTY(Transient) TArray<TObjectPtr<UAudioComponent>> FadingAmbient;
    UPROPERTY(Transient) TObjectPtr<USoundAttenuation> SpatialAttenuation;
    UPROPERTY(Transient) TObjectPtr<UReverbEffect> RoomReverb;
    UPROPERTY(Transient) TArray<TObjectPtr<UReverbEffect>> RoomReverbPresets;
    TMap<FString, FV3DPcmPtr> Pcm;
    TSet<FString> Loading, Failed;
    TArray<FString> CacheOrder;
    int64 CachedBytes = 0;
    FV3DFootstepLoops FootstepLoops;
    TMap<FString, FString> EventChoices;
    bool bAssetsReady = false;
    bool bAudioPaused = false;
    int32 LastReverbBucket = -1;
    float LastWet = -1.0f;
    float CurrentReverbSendLevel = 0.0f;
    int32 ReverbOverridePreset = INDEX_NONE;
    float ReverbOverrideWet = 0.0f;

    static constexpr int32 RoomProbeRayCount = 32;
    struct FRoomProbeSample
    {
        float HitDistM = 0.0f;
        float EnclosureWeight = 0.0f;
        float MaterialAbsorption = 0.25f;
        bool bStructuralHit = false;
        bool bValid = false;
    };
    FRoomProbeSample RoomProbeSamples[RoomProbeRayCount] = {};
    int32 NextRoomProbeRayIndex = 0;
    int32 InFlightRoomProbeRays = 0;
    FVector LastRoomProbeOrigin = FVector::ZeroVector;
    bool bHasRoomProbeOrigin = false;
    float SmoothedCeilingRatio = 0.0f;
    float SmoothedWallRatio = 0.0f;
    float SmoothedEnclosureRatio = 0.0f;
    FVector SmoothedOpenPortalDir = FVector::UpVector;
    float SmoothedOpenPortalStrength = 0.0f;
    bool bHasEnclosureSmooth = false;
    EV3DEnclosureState EnclosureState = EV3DEnclosureState::Outdoor;
    bool bListenerIndoors = false;
    bool bWasListenerInWater = false;
    bool bHasWaterTransitionState = false;
    bool bWasRaining = false;

    int32 LastWaterWadeVariant = INDEX_NONE;
    int32 LastSwimStrokeVariant = INDEX_NONE;
    int32 LastWetFootstepVariant = INDEX_NONE;

    void Poll();
    void ProbeRoom(const FVector& Listener, AActor* Pawn);
    void EvaluateRoomEnclosure();
    void UpdateManagedAmbientChannels(UWorld* World, const FVector& Eye);
    bool IsUnderwaterExemptComponent(const UAudioComponent* Audio) const;
    void ApplyOutdoorDirectionalSpatialAudio(UAudioComponent* Audio, const FVector& ListenerPos, bool bIsExteriorAmbient) const;
    void RequestPcm(const FString& Reference);
    USoundBase* ResolveSound(const FString& Reference, const FString& DefaultKey, bool bLoop);
    USoundBase* ResolveArraySound(const TArray<FString>& Refs, int32& InOutLastIndex, bool bLoop);
    bool ResolveLoop(const FString& Reference, const FString& DefaultKey, TOptional<bool> Override = {}) const;
    static FV3DPcmPtr GetSynthesizedWaterWadePcm(int32 Variant);
    static FV3DPcmPtr GetSynthesizedSwimSurfacePcm(int32 Variant);
    static FV3DPcmPtr GetSynthesizedSwimUnderwaterPcm(int32 Variant);
    void PlayWaterTransitionSound(const FString& Reference, const FString& DefaultKey, float Volume);
    void RefreshWorldUnderwaterMuffle(UWorld* World) const;
};
