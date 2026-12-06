// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "RuntimeSoundSubsystem.generated.h"

class USoundWaveProcedural;
class FGWorldArchiveReader;

/** Reusable native PCM. Each playback must create a fresh procedural wave/queue. */
struct FV3DDecodedPcm16
{
    TArray<uint8> Bytes;
    int32 SampleRate = 0;
    int32 NumChannels = 0;
    int32 NumFrames = 0;
    FString Error;
    bool IsValid() const
    {
        // This structure is also filled by native callers, not only the WAV decoder. Validate
        // its complete PCM16 layout at the shared playback boundary. Widen before multiplying
        // so malformed counts cannot overflow a divisor or describe bytes past the allocation.
        return Error.IsEmpty() && SampleRate >= 8000 && SampleRate <= 384000
            && NumChannels >= 1 && NumChannels <= 8 && NumFrames > 0
            && static_cast<int64>(NumFrames) * NumChannels * 2 == Bytes.Num();
    }
};
using FV3DPcmPtr = TSharedPtr<const FV3DDecodedPcm16, ESPMode::ThreadSafe>;
using FV3DPcmCompletion = TFunction<void(FV3DPcmPtr, const FString&)>;

DECLARE_DYNAMIC_DELEGATE_TwoParams(
    FRuntimeSoundLoadCompleted,
    USoundWaveProcedural*, Sound,
    const FString&, Error);

/**
 * Runtime loader for AssetType=Sound entries stored in .v3d/.v3d archives.
 *
 * Archive range I/O and WAV decoding run on a tracked worker. Only USoundWaveProcedural creation
 * and PCM publication run on GameThread. No platform codec or source-project path is used at runtime.
 */
UCLASS()
class V3DSIMULATOR_API URuntimeSoundSubsystem final : public UGameInstanceSubsystem
{
    GENERATED_BODY()

public:
    virtual void Deinitialize() override;

    UFUNCTION(BlueprintPure, Category="Sound", meta=(WorldContext="WorldContextObject"))
    static URuntimeSoundSubsystem* Get(const UObject* WorldContextObject);

    /** Loads an exact v3d://sound/<UUID> reference asynchronously. */
    UFUNCTION(BlueprintCallable, Category="Sound")
    void LoadSoundAsync(const FString& SoundReference, FRuntimeSoundLoadCompleted Completion);

    /** Bounded native decode for cached short effects. Completion runs on GameThread. */
    void LoadPcmAsync(const FString& SoundReference, FV3DPcmCompletion Completion,
        int64 MaxBytes = 512ll * 1024ll * 1024ll);

private:
    friend class FV3DPcmSharedCompletionTest;
    struct FPcmLoadKey
    {
        TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> Reader;
        FGuid UUID;
        int64 ByteLimit = 0;

        bool operator==(const FPcmLoadKey& Other) const
        {
            return Reader == Other.Reader && UUID == Other.UUID && ByteLimit == Other.ByteLimit;
        }
        friend uint32 GetTypeHash(const FPcmLoadKey& Key)
        {
            return HashCombine(HashCombine(PointerHash(Key.Reader.Get()), GetTypeHash(Key.UUID)), GetTypeHash(Key.ByteLimit));
        }
    };

    void FinishPcmLoad(const FPcmLoadKey& Key, uint64 Generation, FV3DPcmPtr Pcm, const FString& Error);
    TMap<FPcmLoadKey, TArray<FV3DPcmCompletion>> PendingLoads;
    uint64 RequestGeneration = 1;
};
