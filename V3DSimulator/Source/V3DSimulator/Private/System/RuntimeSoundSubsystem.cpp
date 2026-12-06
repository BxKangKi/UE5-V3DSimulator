// Copyright © 2026 BxKangKi. Licensed under the MIT License.

#include "System/RuntimeSoundSubsystem.h"

#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Sound/SoundWaveProcedural.h"
#include "Simulator/ModelDatabaseSubsystem.h"
#include "System/SafeFileIO.h"
#include "System/V3DSoundPlayback.h"
#include "System/WorldArchive.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "UObject/StrongObjectPtr.h"
#endif

namespace
{
    using FDecodedPcm16 = FV3DDecodedPcm16;

    bool ReadU16LE(const TArray<uint8>& Data, const int64 Offset, uint16& Out)
    {
        if (Offset < 0 || Offset + 2 > Data.Num()) return false;
        Out = static_cast<uint16>(Data[Offset])
            | static_cast<uint16>(static_cast<uint16>(Data[Offset + 1]) << 8);
        return true;
    }

    bool ReadU32LE(const TArray<uint8>& Data, const int64 Offset, uint32& Out)
    {
        if (Offset < 0 || Offset + 4 > Data.Num()) return false;
        Out = static_cast<uint32>(Data[Offset])
            | (static_cast<uint32>(Data[Offset + 1]) << 8)
            | (static_cast<uint32>(Data[Offset + 2]) << 16)
            | (static_cast<uint32>(Data[Offset + 3]) << 24);
        return true;
    }

    bool MatchFourCC(const TArray<uint8>& Data, const int64 Offset, const char A, const char B, const char C, const char D)
    {
        return Offset >= 0 && Offset + 4 <= Data.Num()
            && Data[Offset] == static_cast<uint8>(A)
            && Data[Offset + 1] == static_cast<uint8>(B)
            && Data[Offset + 2] == static_cast<uint8>(C)
            && Data[Offset + 3] == static_cast<uint8>(D);
    }

    int16 DecodePcmSample(const uint8* Source, const uint16 BitsPerSample)
    {
        switch (BitsPerSample)
        {
        case 8:
            return static_cast<int16>((static_cast<int32>(Source[0]) - 128) * 256);
        case 24:
        {
            int32 Value = static_cast<int32>(Source[0])
                | (static_cast<int32>(Source[1]) << 8)
                | (static_cast<int32>(Source[2]) << 16);
            if ((Value & 0x00800000) != 0) Value |= static_cast<int32>(0xFF000000);
            return static_cast<int16>(Value >> 8);
        }
        case 32:
        {
            const int32 Value = static_cast<int32>(static_cast<uint32>(Source[0])
                | (static_cast<uint32>(Source[1]) << 8)
                | (static_cast<uint32>(Source[2]) << 16)
                | (static_cast<uint32>(Source[3]) << 24));
            return static_cast<int16>(Value >> 16);
        }
        default:
            return 0;
        }
    }

    FDecodedPcm16 DecodeWaveToPcm16(TArray<uint8>&& WaveBytes, const int64 MaxDecodedBytes)
    {
        FDecodedPcm16 Result;
        if (WaveBytes.Num() < 44
            || !MatchFourCC(WaveBytes, 0, 'R', 'I', 'F', 'F')
            || !MatchFourCC(WaveBytes, 8, 'W', 'A', 'V', 'E'))
        {
            Result.Error = TEXT("Sound member is not a RIFF/WAVE file.");
            return Result;
        }

        uint16 Format = 0;
        uint16 Channels = 0;
        uint32 SampleRate = 0;
        uint16 BlockAlign = 0;
        uint16 BitsPerSample = 0;
        int64 DataOffset = INDEX_NONE;
        uint32 DataBytes = 0;
        bool bHasFmt = false;

        int64 Offset = 12;
        while (Offset + 8 <= WaveBytes.Num())
        {
            uint32 ChunkSize = 0;
            if (!ReadU32LE(WaveBytes, Offset + 4, ChunkSize)) break;
            const int64 Payload = Offset + 8;
            const int64 ChunkEnd = Payload + static_cast<int64>(ChunkSize);
            if (ChunkEnd > WaveBytes.Num())
            {
                Result.Error = TEXT("WAV chunk exceeds the stored sound member.");
                return Result;
            }

            if (MatchFourCC(WaveBytes, Offset, 'f', 'm', 't', ' '))
            {
                if (ChunkSize < 16
                    || !ReadU16LE(WaveBytes, Payload, Format)
                    || !ReadU16LE(WaveBytes, Payload + 2, Channels)
                    || !ReadU32LE(WaveBytes, Payload + 4, SampleRate)
                    || !ReadU16LE(WaveBytes, Payload + 12, BlockAlign)
                    || !ReadU16LE(WaveBytes, Payload + 14, BitsPerSample))
                {
                    Result.Error = TEXT("WAV fmt chunk is invalid.");
                    return Result;
                }
                bHasFmt = true;
            }
            else if (MatchFourCC(WaveBytes, Offset, 'd', 'a', 't', 'a'))
            {
                DataOffset = Payload;
                DataBytes = ChunkSize;
            }

            Offset = ChunkEnd + (ChunkSize & 1u);
        }

        const bool bPcm = Format == 1 && (BitsPerSample == 8 || BitsPerSample == 16
            || BitsPerSample == 24 || BitsPerSample == 32);
        const bool bFloat32 = Format == 3 && BitsPerSample == 32;
        if (!bHasFmt || DataOffset == INDEX_NONE || DataBytes == 0 || (!bPcm && !bFloat32)
            || Channels == 0 || Channels > 8 || SampleRate < 8000 || SampleRate > 384000)
        {
            Result.Error = TEXT("WAV must contain PCM 8/16/24/32-bit or IEEE float32 audio with 1-8 channels.");
            return Result;
        }

        const int32 SourceBytesPerSample = BitsPerSample / 8;
        const int32 ExpectedBlockAlign = static_cast<int32>(Channels) * SourceBytesPerSample;
        if (SourceBytesPerSample <= 0 || BlockAlign != ExpectedBlockAlign || DataBytes % BlockAlign != 0)
        {
            Result.Error = TEXT("WAV block alignment is invalid.");
            return Result;
        }

        const int64 FrameCount64 = static_cast<int64>(DataBytes) / BlockAlign;
        const int64 SampleCount64 = FrameCount64 * Channels;
        const int64 DecodedBytes64 = SampleCount64 * 2ll;
        if (FrameCount64 <= 0 || FrameCount64 > MAX_int32
            || DecodedBytes64 <= 0 || DecodedBytes64 > FGWorldArchive::MaxSoundBytes
            || DecodedBytes64 > MaxDecodedBytes
            || DecodedBytes64 > MAX_int32)
        {
            // Check the caller's budget BEFORE an 8-bit WAV expands to PCM16. Checking only
            // after decoding briefly allocated up to twice a short-effect request's budget.
            Result.Error = TEXT("Decoded sound exceeds the request or runtime PCM safety limit.");
            return Result;
        }

        // Convert in-place so runtime peak memory stays close to one archived WAV buffer. 8-bit PCM
        // expands to 16-bit; decoding it directly from its RIFF data offset can overwrite unread
        // samples near the start of the chunk. Grow once, move the compact 8-bit payload to the tail,
        // then decode forward. 16/24/32-bit sources already write strictly behind their read cursor.
        const int32 DecodedBytes = static_cast<int32>(DecodedBytes64);
        int64 DecodeSourceOffset = DataOffset;
        if (SourceBytesPerSample == 1)
        {
            if (DecodedBytes > WaveBytes.Num())
            {
                WaveBytes.SetNumUninitialized(DecodedBytes);
            }
            const int64 RelocatedOffset = DecodedBytes64 - static_cast<int64>(DataBytes);
            FMemory::Memmove(
                WaveBytes.GetData() + RelocatedOffset,
                WaveBytes.GetData() + DataOffset,
                DataBytes);
            DecodeSourceOffset = RelocatedOffset;
        }

        uint8* Buffer = WaveBytes.GetData();
        if (bPcm && BitsPerSample == 16)
        {
            // WAV and the PCM queue both store little-endian PCM16. The destination overlaps
            // the RIFF payload, so copy in one overlap-safe operation.
            FMemory::Memmove(Buffer, Buffer + DataOffset, DecodedBytes);
        }
        else
        {
            const uint8* Source = Buffer + DecodeSourceOffset;
            uint8* Destination = Buffer;
            for (int64 SampleIndex = 0; SampleIndex < SampleCount64; ++SampleIndex)
            {
                int16 Value;
                if (bPcm)
                {
                    Value = DecodePcmSample(Source, BitsPerSample);
                }
                else
                {
                    const uint32 Bits = static_cast<uint32>(Source[0])
                        | (static_cast<uint32>(Source[1]) << 8)
                        | (static_cast<uint32>(Source[2]) << 16)
                        | (static_cast<uint32>(Source[3]) << 24);
                    float FloatValue;
                    FMemory::Memcpy(&FloatValue, &Bits, sizeof(FloatValue));
                    if (!FMath::IsFinite(FloatValue)) FloatValue = 0.0f;
                    Value = static_cast<int16>(FMath::RoundToInt(
                        FMath::Clamp(FloatValue, -1.0f, 1.0f) * 32767.0f));
                }
                const uint16 Bits = static_cast<uint16>(Value);
                Destination[0] = static_cast<uint8>(Bits & 0xffu);
                Destination[1] = static_cast<uint8>(Bits >> 8);
                Destination += 2;
                Source += SourceBytesPerSample;
            }
        }
        WaveBytes.SetNum(DecodedBytes, EAllowShrinking::No);
        // PCM can be much smaller than its source WAV (32-bit samples and metadata chunks).
        // Cache admission counts decoded bytes, so release source-buffer slack before publishing.
        WaveBytes.Shrink();
        Result.Bytes = MoveTemp(WaveBytes);
        Result.SampleRate = static_cast<int32>(SampleRate);
        Result.NumChannels = Channels;
        Result.NumFrames = static_cast<int32>(FrameCount64);
        return Result;
    }
}

void URuntimeSoundSubsystem::Deinitialize()
{
    ++RequestGeneration;
    PendingLoads.Empty();
    Super::Deinitialize();
}

URuntimeSoundSubsystem* URuntimeSoundSubsystem::Get(const UObject* WorldContextObject)
{
    if (!IsValid(WorldContextObject)) return nullptr;
    const UWorld* World = WorldContextObject->GetWorld();
    UGameInstance* GameInstance = World ? World->GetGameInstance() : Cast<UGameInstance>(const_cast<UObject*>(WorldContextObject));
    return IsValid(GameInstance) ? GameInstance->GetSubsystem<URuntimeSoundSubsystem>() : nullptr;
}

void URuntimeSoundSubsystem::LoadSoundAsync(const FString& SoundReference, FRuntimeSoundLoadCompleted Completion)
{
    const TWeakObjectPtr<URuntimeSoundSubsystem> WeakThis(this);
    LoadPcmAsync(SoundReference, [WeakThis, Completion](FV3DPcmPtr Pcm, const FString& Error)
    {
        URuntimeSoundSubsystem* Self = WeakThis.Get();
        if (!IsValid(Self)) return;
        if (!Pcm.IsValid()) { Completion.ExecuteIfBound(nullptr, Error); return; }
        USoundWaveProcedural* Sound = V3DSoundPlayback::CreatePcm(Self, MoveTemp(Pcm), false);
        Completion.ExecuteIfBound(Sound, FString());
    });
}

void URuntimeSoundSubsystem::LoadPcmAsync(const FString& SoundReference, FV3DPcmCompletion Completion, int64 MaxBytes)
{
    check(IsInGameThread());
    if (!Completion) return;
    MaxBytes = FMath::Clamp<int64>(MaxBytes, 1, FGWorldArchive::MaxSoundBytes);
    FGuid UUID;
    if (!FGWorldArchive::ParseSoundReference(SoundReference.TrimStartAndEnd(), UUID))
    {
        Completion(nullptr, TEXT("Sound reference must be v3d://sound/<UUID>."));
        return;
    }
    UGameInstance* GameInstance = GetGameInstance();
    UModelDatabaseSubsystem* Database = IsValid(GameInstance) ? GameInstance->GetSubsystem<UModelDatabaseSubsystem>() : nullptr;
    const TSharedPtr<FGWorldArchiveReader, ESPMode::ThreadSafe> Reader = IsValid(Database)
        ? Database->GetArchiveReaderForSound(UUID) : nullptr;
    FGWorldSoundRecord Record;
    if (!Reader.IsValid() || !Reader->FindSoundRecord(UUID, Record) || Record.WaveRange.StoredSize > static_cast<uint64>(MaxBytes))
    {
        Completion(nullptr, TEXT("Sound is missing or exceeds this request's WAV byte limit."));
        return;
    }
    // Identical UUIDs can refer to different archive snapshots. A strict caller must also keep
    // its own pre-allocation cap when another request accepts a larger WAV.
    const FPcmLoadKey Key{Reader, UUID, MaxBytes};
    auto& Listeners = PendingLoads.FindOrAdd(Key);
    Listeners.Add(MoveTemp(Completion));
    if (Listeners.Num() > 1) return;

    const uint64 Generation = RequestGeneration;
    const TWeakObjectPtr<URuntimeSoundSubsystem> WeakThis(this);
    const bool bQueued = FSafeFileIO::RunTrackedWorker([WeakThis, Key, Generation]()
    {
        FDecodedPcm16 Decoded;
        {
            TArray<uint8> WaveBytes;
            FString Error;
            if (!Key.Reader->ReadSoundWave(Key.UUID, WaveBytes, Error)) Decoded.Error = MoveTemp(Error);
            else Decoded = DecodeWaveToPcm16(MoveTemp(WaveBytes), Key.ByteLimit);
        }
        FSafeFileIO::DispatchTrackedGameThread([WeakThis, Key, Generation, Decoded = MoveTemp(Decoded)]() mutable
        {
            URuntimeSoundSubsystem* Self = WeakThis.Get();
            if (!IsValid(Self) || Self->RequestGeneration != Generation) return;
            if (!Decoded.IsValid())
            {
                Self->FinishPcmLoad(Key, Generation, nullptr, Decoded.Error);
                return;
            }
            auto Pcm = MakeShared<FV3DDecodedPcm16, ESPMode::ThreadSafe>(MoveTemp(Decoded));
            Self->FinishPcmLoad(Key, Generation, Pcm, FString());
        });
    });
    if (!bQueued) FinishPcmLoad(Key, Generation, nullptr, TEXT("Sound worker queue is shutting down."));
}

void URuntimeSoundSubsystem::FinishPcmLoad(const FPcmLoadKey& Key, const uint64 Generation,
    FV3DPcmPtr Pcm, const FString& Error)
{
    TArray<FV3DPcmCompletion> Listeners;
    if (!PendingLoads.RemoveAndCopyValue(Key, Listeners)) return;

    // A callback may request the same sound, tear down the game instance, or clear pending work.
    // Invoke from detached storage. Additional voices use the normal bounded frame pump.
    for (int32 Index = 1; Index < Listeners.Num(); ++Index)
    {
        FSafeFileIO::DispatchTrackedGameThreadDeferred([Weak = TWeakObjectPtr<URuntimeSoundSubsystem>(this),
            Generation, Pcm, Error, Listener = MoveTemp(Listeners[Index])]() mutable
        {
            const auto* Self = Weak.Get();
            if (Self && Self->RequestGeneration == Generation) Listener(Pcm, Error);
        });
    }
    Listeners[0](Pcm, Error);
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DPcmDecodeBudgetTest,
    "V3DSimulator.Audio.DecodeBudgetAndLayout",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FV3DPcmDecodeBudgetTest::RunTest(const FString& Parameters)
{
    (void)Parameters;
    // Tiny real WAV input exercises the actual in-place expansion and budget rejection.
    // Four PCM8 samples expand from four to eight bytes without corrupting unread samples.
    const auto MakeWave = []()
    {
        const uint8 HeaderAndSamples[] = {
            'R','I','F','F',40,0,0,0, 'W','A','V','E',
            'f','m','t',' ',16,0,0,0, 1,0,1,0,
            0x80,0xbb,0,0, 0x80,0xbb,0,0, 1,0,8,0,
            'd','a','t','a',4,0,0,0, 0,128,255,64
        };
        TArray<uint8> Bytes;
        Bytes.Append(HeaderAndSamples, UE_ARRAY_COUNT(HeaderAndSamples));
        return Bytes;
    };
    const FDecodedPcm16 Rejected = DecodeWaveToPcm16(MakeWave(), 7);
    TestFalse(TEXT("Expansion exceeding the request budget is rejected"), Rejected.IsValid());
    TestTrue(TEXT("Rejected decode publishes no samples"), Rejected.Bytes.IsEmpty());
    const FDecodedPcm16 Decoded = DecodeWaveToPcm16(MakeWave(), 8);
    if (!TestTrue(TEXT("Exact decode budget is accepted"), Decoded.IsValid())) return false;
    const uint8 Expected[] = {0,128,0,0,0,127,0,192};
    TestEqual(TEXT("PCM16 byte count"), Decoded.Bytes.Num(), 8);
    TestTrue(TEXT("Expanded PCM preserves all source samples"),
        FMemory::Memcmp(Decoded.Bytes.GetData(), Expected, sizeof(Expected)) == 0);

    // Destination overlaps nearly the entire source after the RIFF header is stripped.
    TArray<uint8> Wave16 = MakeWave();
    constexpr int32 PayloadBytes = 512;
    Wave16.SetNumUninitialized(44 + PayloadBytes);
    const uint32 RiffSize = Wave16.Num() - 8;
    Wave16[4] = static_cast<uint8>(RiffSize); Wave16[5] = static_cast<uint8>(RiffSize >> 8);
    Wave16[28] = 0; Wave16[29] = 0x77; Wave16[30] = 1; // 96,000 bytes/second.
    Wave16[32] = 2; Wave16[34] = 16;
    Wave16[40] = 0; Wave16[41] = 2;
    TArray<uint8> OriginalPayload;
    for (int32 Index = 0; Index < PayloadBytes; ++Index)
        OriginalPayload.Add(Wave16[44 + Index] = static_cast<uint8>(Index * 29));
    const auto Pcm16 = DecodeWaveToPcm16(MoveTemp(Wave16), PayloadBytes);
    TestTrue(TEXT("PCM16 is byte-identical across an overlapping move"), Pcm16.IsValid() && Pcm16.Bytes == OriginalPayload);

    FDecodedPcm16 Invalid = Decoded;
    Invalid.NumChannels = MAX_int32;
    TestFalse(TEXT("Overflow-sized channel count is rejected"), Invalid.IsValid());
    Invalid = Decoded;
    Invalid.NumFrames += 1;
    TestFalse(TEXT("Frame count cannot address beyond PCM storage"), Invalid.IsValid());
    Invalid = Decoded;
    Invalid.NumFrames = MAX_int32;
    Invalid.NumChannels = 8;
    TestFalse(TEXT("Frame product is checked without signed overflow"), Invalid.IsValid());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DPcmSharedCompletionTest, "V3DSimulator.Audio.SharedPcmCompletion",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FV3DPcmSharedCompletionTest::RunTest(const FString&)
{
    TStrongObjectPtr<UGameInstance> Instance(NewObject<UGameInstance>());
    TStrongObjectPtr<URuntimeSoundSubsystem> Loader(NewObject<URuntimeSoundSubsystem>(Instance.Get()));
    using FKey = URuntimeSoundSubsystem::FPcmLoadKey;
    const FKey Key{nullptr, FGuid::NewGuid(), 4096};
    FKey OtherLimit = Key;
    ++OtherLimit.ByteLimit;
    const auto Count = MakeShared<int32, ESPMode::ThreadSafe>(0);
    const auto CountCall = [Count](FV3DPcmPtr, const FString&) { ++*Count; };
    auto& Listeners = Loader->PendingLoads.Add(Key);
    Listeners.Emplace([&Loader, Key, CountCall](FV3DPcmPtr, const FString&)
    {
        // A request starting inside a completion must own a fresh batch for the same key.
        Loader->PendingLoads.Add(Key).Emplace(CountCall);
    });
    Listeners.Emplace(CountCall);
    Loader->PendingLoads.Add(OtherLimit).Emplace(CountCall);
    const uint64 Generation = Loader->RequestGeneration;
    Loader->FinishPcmLoad(Key, Generation, nullptr, TEXT("fixture"));
    TestEqual(TEXT("Callback can reenter for the same key"), Loader->PendingLoads.FindChecked(Key).Num(), 1);
    TestTrue(TEXT("Byte limits are independent"), Loader->PendingLoads.Contains(OtherLimit));
    TestEqual(TEXT("Remaining completions are deferred"), *Count, 0);
    Loader->FinishPcmLoad(Key, Generation, nullptr, TEXT("fixture"));
    Loader->Deinitialize();
    TestTrue(TEXT("Pending loads cleared on teardown"), Loader->PendingLoads.IsEmpty());
    TestTrue(TEXT("Deferred completion drained"), FSafeFileIO::FlushPendingOperations(5.0));
    TestEqual(TEXT("Teardown suppresses a stale posted completion"), *Count, 1);
    return true;
}
#endif
