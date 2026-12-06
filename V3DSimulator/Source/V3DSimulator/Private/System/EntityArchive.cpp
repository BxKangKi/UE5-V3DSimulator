// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file EntityArchive.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "System/EntityArchive.h"

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/Crc.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "Misc/ScopeRWLock.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "System/V3DRuntimeSafety.h"

namespace EntityArchivePrivate
{
    // Strictly version-free magics; format versions are stored and validated in dedicated version fields.
    constexpr uint64 Magic = 0x00595449544E4547ull; // ASCII "GENTITY\0", little endian (version-free).
    constexpr uint64 FooterMagic = 0x005254464D4F4347ull; // ASCII "GCOMFTR\0", little endian (version-free).
    constexpr uint32 Version = 1;
    constexpr uint32 FooterVersion = 1;
    constexpr int32 HeaderBytes = 64;
    constexpr int32 CommitFooterBytes = 56;
    constexpr int32 RecoveryScanBytes = 1024 * 1024;
    constexpr uint32 ChunkPayloadMagic = 0x4B484345u; // ASCII "ECHK" (version-free).
    constexpr uint32 StatePayloadMagic = 0x41545345u; // ASCII "ESTA" (version-free).
    constexpr uint16 PayloadVersion = 1;
    constexpr int32 MaxObjectsPerChunk = 1000000;
    constexpr int32 ChunkHeaderBytes = 12;
    constexpr int32 ChunkObjectBytes = 212;
    constexpr int32 DirectoryHeaderBytes = 28;
    constexpr int32 DirectoryRowBytes = 40;
    constexpr uint64 CompactionSlackBytes = 512 * 1024;
    constexpr uint32 WeatherStateTag = 0x57544852u;
    // Decoder UUID set, actor weak slots, spawn indices and allocator slack overlap the payload.
    constexpr int64 EstimatedDecodedRowBytes = static_cast<int64>(sizeof(FWorldChunkObject)) + 128;
    int64 EstimateChunkPeakBytes(const int64 Bytes)
    {
        return Bytes + (Bytes / ChunkObjectBytes) * EstimatedDecodedRowBytes;
    }
    constexpr int32 MaxPlayers = 10000;
    constexpr int32 MaxItemsPerPlayer = 65536;
    constexpr int32 MaxNameBytes = 4096;
    constexpr int32 MaxPathBytes = 32768;
    constexpr int32 MaxJsonBytes = 4 * 1024 * 1024;
    constexpr int64 MaxArchiveBytes = 1024ll * 1024ll * 1024ll * 1024ll;

    // One process-wide store per canonical path serializes writers across rapid world restarts.
    // Without this registry, an old world's final worker and a new world's first worker could own
    // independent mutexes while appending competing commit generations.
    FCriticalSection StoreRegistryMutex;
    TMap<FString, TWeakPtr<FEntityArchiveStore, ESPMode::ThreadSafe>> StoreRegistry;



    class FWriter
    {
    public:
        explicit FWriter(TArray<uint8>& InBytes, bool bReset = true, int32 InLimit = MAX_int32)
            : Bytes(InBytes), ByteLimit(InLimit)
        {
            if (bReset) Bytes.Reset();
        }
        bool IsOk() const { return bOk; }
        void U8(uint8 Value)
        {
            if (bOk && Bytes.Num() < ByteLimit) Bytes.Add(Value);
            else bOk = false;
        }
        void U16(uint16 Value) { LittleEndian(Value); }
        void U32(uint32 Value) { LittleEndian(Value); }
        void U64(uint64 Value) { LittleEndian(Value); }
        void I32(int32 Value) { U32(static_cast<uint32>(Value)); }
        void Float(float Value)
        {
            uint32 Bits = 0; FMemory::Memcpy(&Bits, &Value, sizeof(Bits)); U32(Bits);
        }
        void Double(double Value)
        {
            uint64 Bits = 0; FMemory::Memcpy(&Bits, &Value, sizeof(Bits)); U64(Bits);
        }
        void Guid(const FGuid& Value)
        {
            U32(Value.A); U32(Value.B); U32(Value.C); U32(Value.D);
        }
        void Vector(const FVector& Value) { Double(Value.X); Double(Value.Y); Double(Value.Z); }
        void Quat(const FQuat& Value)
        {
            Double(Value.X); Double(Value.Y); Double(Value.Z); Double(Value.W);
        }
        void String(const FString& Value, int32 Limit)
        {
            if (!bOk || Value.Len() > Limit) { bOk = false; return; }
            FTCHARToUTF8 Utf8(*Value);
            if (Utf8.Length() < 0 || Utf8.Length() > Limit) { bOk = false; return; }
            U32(static_cast<uint32>(Utf8.Length()));
            if (Utf8.Length() > ByteLimit - Bytes.Num()) { bOk = false; return; }
            if (bOk && Utf8.Length() > 0)
                Bytes.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
        }
    private:
        // Each fixed-width scalar needs only one capacity check and array insertion.
        template<typename UInt>
        void LittleEndian(UInt Value)
        {
            constexpr int32 Width = sizeof(UInt);
            if (!bOk || Width > ByteLimit - Bytes.Num()) { bOk = false; return; }
#if PLATFORM_LITTLE_ENDIAN
            Bytes.Append(reinterpret_cast<const uint8*>(&Value), Width);
#else
            uint8 Encoded[Width];
            for (int32 Index = 0; Index < Width; ++Index)
                Encoded[Index] = static_cast<uint8>(Value >> (Index * 8));
            Bytes.Append(Encoded, Width);
#endif
        }
        TArray<uint8>& Bytes;
        const int32 ByteLimit;
        bool bOk = true;
    };

    class FReader
    {
    public:
        explicit FReader(const TArray<uint8>& InBytes) : Bytes(InBytes) {}
        bool IsOk() const { return bOk; }
        bool IsAtEnd() const { return bOk && Offset == Bytes.Num(); }
        int32 Remaining() const { return Bytes.Num() - Offset; }
        uint8 U8() { if (!Require(1)) return 0; return Bytes[Offset++]; }
        uint16 U16() { return LittleEndian<uint16>(); }
        uint32 U32() { return LittleEndian<uint32>(); }
        uint64 U64() { return LittleEndian<uint64>(); }
        int32 I32() { return static_cast<int32>(U32()); }
        float Float()
        {
            const uint32 Bits = U32(); float Value = 0.0f;
            FMemory::Memcpy(&Value, &Bits, sizeof(Value)); return Value;
        }
        double Double()
        {
            const uint64 Bits = U64(); double Value = 0.0;
            FMemory::Memcpy(&Value, &Bits, sizeof(Value)); return Value;
        }
        FGuid Guid()
        {
            const uint32 A = U32(); const uint32 B = U32();
            const uint32 C = U32(); const uint32 D = U32();
            return FGuid(A, B, C, D);
        }
        FVector Vector()
        {
            const double X = Double(); const double Y = Double(); const double Z = Double();
            return FVector(X, Y, Z);
        }
        FQuat Quat()
        {
            const double X = Double(); const double Y = Double();
            const double Z = Double(); const double W = Double();
            return FQuat(X, Y, Z, W);
        }
        FString String(int32 Limit)
        {
            const uint32 Count = U32();
            if (!bOk || Count > static_cast<uint32>(Limit) || Count > static_cast<uint32>(MAX_int32)
                || !Require(static_cast<int32>(Count)))
            {
                bOk = false;
                return FString();
            }
            if (Count == 0) return FString();
            const ANSICHAR* Source = reinterpret_cast<const ANSICHAR*>(Bytes.GetData() + Offset);
            FUTF8ToTCHAR Converted(Source, static_cast<int32>(Count));
            Offset += static_cast<int32>(Count);
            if (Converted.Length() < 0) { bOk = false; return FString(); }
            return FString(Converted.Length(), Converted.Get());
        }

    private:
        template<typename UInt>
        UInt LittleEndian()
        {
            constexpr int32 Width = sizeof(UInt);
            if (!Require(Width)) return 0;
            UInt Value = 0;
#if PLATFORM_LITTLE_ENDIAN
            // Fields may be unaligned in a packed save record.
            FMemory::Memcpy(&Value, Bytes.GetData() + Offset, Width);
#else
            for (int32 Index = 0; Index < Width; ++Index)
                Value |= static_cast<UInt>(Bytes[Offset + Index]) << (Index * 8);
#endif
            Offset += Width;
            return Value;
        }
        bool Require(int32 Count)
        {
            if (!bOk || Count < 0 || Offset < 0 || Count > Bytes.Num() - Offset)
            {
                bOk = false;
                return false;
            }
            return true;
        }
        const TArray<uint8>& Bytes;
        int32 Offset = 0;
        bool bOk = true;
    };

    struct FCommitFooter
    {
        uint64 ReadMagic = 0;
        uint32 ReadVersion = FooterVersion;
        uint64 Generation = 0;
        uint64 DirectoryOffset = 0;
        uint64 DirectorySize = 0;
        uint32 DirectoryCrc = 0;
        uint64 CommittedSize = 0;
        uint32 FooterCrc = 0;
    };

    FSafeFileWriteResult MakeWriteResult(
        const FString& Path,
        ESafeFileIOStatus Status,
        const FString& Error = FString(),
        int64 BytesWritten = 0)
    {
        FSafeFileWriteResult Result;
        Result.Path = Path;
        Result.Status = Status;
        Result.Error = Error;
        Result.BytesWritten = BytesWritten;
        return Result;
    }

    bool ReadExact(IFileHandle& Handle, uint8* Destination, int64 Count)
    {
        return Count >= 0 && (Count == 0 || (Destination && Handle.Read(Destination, Count)));
    }

    bool WriteExact(IFileHandle& Handle, const uint8* Source, int64 Count)
    {
        return Count >= 0 && (Count == 0 || (Source && Handle.Write(Source, Count)));
    }

    TArray<uint8> SerializeFooterPrefix(const FCommitFooter& Footer)
    {
        TArray<uint8> Bytes;
        FWriter Writer(Bytes);
        Writer.U64(FooterMagic);
        Writer.U64(Footer.Generation);
        Writer.U64(Footer.DirectoryOffset);
        Writer.U64(Footer.DirectorySize);
        Writer.U32(Footer.DirectoryCrc);
        Writer.U32(Footer.ReadVersion);
        Writer.U64(Footer.CommittedSize);
        return Bytes;
    }

    TArray<uint8> SerializeFooter(const FCommitFooter& Footer)
    {
        TArray<uint8> Bytes = SerializeFooterPrefix(Footer);
        FWriter Writer(Bytes, false);
        Writer.U32(FCrc::MemCrc32(Bytes.GetData(), Bytes.Num()));
        Writer.U32(0);
        return Bytes;
    }

    FCommitFooter DeserializeFooter(const TArray<uint8>& Bytes)
    {
        FCommitFooter Footer;
        if (Bytes.Num() != CommitFooterBytes) return Footer;
        FReader Reader(Bytes);
        Footer.ReadMagic = Reader.U64();
        Footer.Generation = Reader.U64();
        Footer.DirectoryOffset = Reader.U64();
        Footer.DirectorySize = Reader.U64();
        Footer.DirectoryCrc = Reader.U32();
        Footer.ReadVersion = Reader.U32();
        Footer.CommittedSize = Reader.U64();
        Footer.FooterCrc = Reader.U32();
        (void)Reader.U32();
        if (!Reader.IsAtEnd()) Footer.Generation = 0;
        return Footer;
    }

    bool ValidateFooterChecksum(const FCommitFooter& Footer)
    {
        const TArray<uint8> Prefix = SerializeFooterPrefix(Footer);
        return Footer.ReadMagic == FooterMagic && Footer.ReadVersion == FooterVersion && Footer.Generation > 0
            && Prefix.Num() == CommitFooterBytes - 8
            && FCrc::MemCrc32(Prefix.GetData(), Prefix.Num()) == Footer.FooterCrc;
    }

    void WriteRecord(FWriter& Writer, const FEntityArchiveStore::FRecord& Record)
    {
        Writer.U64(Record.Offset);
        Writer.U64(Record.Size);
        Writer.U32(Record.Crc);
        Writer.U32(0);
    }

    FEntityArchiveStore::FRecord ReadRecord(FReader& Reader)
    {
        FEntityArchiveStore::FRecord Record;
        Record.Offset = Reader.U64();
        Record.Size = Reader.U64();
        Record.Crc = Reader.U32();
        (void)Reader.U32();
        return Record;
    }

    bool IsValidRecord(
        const FEntityArchiveStore::FRecord& Record,
        uint64 DirectoryOffset,
        uint64 CommittedSize,
        int64 MaximumPayload,
        bool bAllowEmpty)
    {
        if (bAllowEmpty && Record.Offset == 0 && Record.Size == 0 && Record.Crc == 0) return true;
        return Record.Offset >= static_cast<uint64>(HeaderBytes) && Record.Size > 0
            && Record.Size <= static_cast<uint64>(MaximumPayload)
            && Record.Offset <= CommittedSize
            && Record.Size <= CommittedSize - Record.Offset
            && Record.Offset + Record.Size <= DirectoryOffset;
    }

    bool CoordinateLess(const FWorldChunkCoordinate& A, const FWorldChunkCoordinate& B)
    {
        if (A.X != B.X) return A.X < B.X;
        if (A.Y != B.Y) return A.Y < B.Y;
        return A.Z < B.Z;
    }

    bool SerializeDirectory(
        const FEntityArchiveStore::FRecord& StateRecord,
        const TMap<FWorldChunkCoordinate, FEntityArchiveStore::FRecord>& Chunks,
        TArray<uint8>& OutBytes,
        FString& OutError)
    {
        if (Chunks.Num() > FEntityArchiveStore::MaxChunks)
        {
            OutError = TEXT("The .dat directory exceeds the chunk-count safety limit");
            return false;
        }
        TArray<FWorldChunkCoordinate> Coordinates;
        Chunks.GetKeys(Coordinates);
        Coordinates.Sort(CoordinateLess);
        OutBytes.Reserve(DirectoryHeaderBytes + DirectoryRowBytes * Coordinates.Num());
        FWriter Writer(OutBytes);
        WriteRecord(Writer, StateRecord);
        Writer.U32(static_cast<uint32>(Coordinates.Num()));
        for (const FWorldChunkCoordinate& Coordinate : Coordinates)
        {
            Writer.I32(Coordinate.X); Writer.I32(Coordinate.Y); Writer.I32(Coordinate.Z);
            const auto& Record = Chunks.FindChecked(Coordinate);
            Writer.U32(Record.bContainsGravitySource ? 1 : 0);
            WriteRecord(Writer, Record);
        }
        if (!Writer.IsOk())
        {
            OutError = TEXT("The .dat directory could not be serialized");
            return false;
        }
        return true;
    }

    bool DeserializeDirectory(
        const TArray<uint8>& Bytes,
        const FCommitFooter& Footer,
        FEntityArchiveStore::FRecord& OutState,
        TMap<FWorldChunkCoordinate, FEntityArchiveStore::FRecord>& OutChunks,
        FString& OutError)
    {
        FReader Reader(Bytes);
        OutState = ReadRecord(Reader);
        const uint32 Count = Reader.U32();
        if (!Reader.IsOk() || Count > FEntityArchiveStore::MaxChunks
            || Bytes.Num() != DirectoryHeaderBytes + DirectoryRowBytes * static_cast<int32>(Count)
            || !IsValidRecord(OutState, Footer.DirectoryOffset, Footer.CommittedSize,
                FEntityArchiveStore::MaxStatePayloadBytes, true))
        {
            OutError = TEXT("The .dat directory state row or chunk count is invalid");
            return false;
        }
        OutChunks.Reserve(static_cast<int32>(Count));
        for (uint32 Index = 0; Index < Count; ++Index)
        {
            FWorldChunkCoordinate Coordinate;
            Coordinate.X = Reader.I32(); Coordinate.Y = Reader.I32(); Coordinate.Z = Reader.I32();
            const uint32 Flags = Reader.U32();
            if (Flags > 1) { OutError = TEXT("Invalid .dat chunk flags"); return false; }
            FEntityArchiveStore::FRecord Record = ReadRecord(Reader);
            Record.bContainsGravitySource = Flags != 0;
            if (!Reader.IsOk() || OutChunks.Contains(Coordinate)
                || !IsValidRecord(Record, Footer.DirectoryOffset, Footer.CommittedSize,
                    FEntityArchiveStore::MaxChunkPayloadBytes, false))
            {
                OutError = FString::Printf(TEXT("Invalid or duplicate .dat chunk row at index %u"), Index);
                return false;
            }
            OutChunks.Add(Coordinate, Record);
        }
        if (!Reader.IsAtEnd())
        {
            OutError = TEXT("The .dat directory is truncated or contains trailing bytes");
            return false;
        }

        // A valid generation never aliases two logical records to the same byte range. Besides
        // catching corruption, this prevents a malformed directory from charging the same payload
        // to multiple chunks while it is being range-read concurrently.
        TArray<TPair<uint64, uint64>> Ranges;
        Ranges.Reserve(OutChunks.Num() + (OutState.Size > 0 ? 1 : 0));
        if (OutState.Size > 0) Ranges.Emplace(OutState.Offset, OutState.Size);
        for (const TPair<FWorldChunkCoordinate, FEntityArchiveStore::FRecord>& Pair : OutChunks)
        {
            Ranges.Emplace(Pair.Value.Offset, Pair.Value.Size);
        }
        Ranges.Sort([](const TPair<uint64, uint64>& A, const TPair<uint64, uint64>& B)
        {
            return A.Key < B.Key;
        });
        for (int32 Index = 1; Index < Ranges.Num(); ++Index)
        {
            if (Ranges[Index - 1].Key + Ranges[Index - 1].Value > Ranges[Index].Key)
            {
                OutError = TEXT("The .dat live payload ranges overlap");
                return false;
            }
        }
        return true;
    }

    bool ReadDirectoryForFooter(
        IFileHandle& Handle,
        int64 PhysicalFileSize,
        const FCommitFooter& Footer,
        FEntityArchiveStore::FRecord& OutState,
        TMap<FWorldChunkCoordinate, FEntityArchiveStore::FRecord>& OutChunks,
        FString& OutError)
    {
        if (!ValidateFooterChecksum(Footer)
            || Footer.CommittedSize < static_cast<uint64>(HeaderBytes + CommitFooterBytes)
            || Footer.CommittedSize > static_cast<uint64>(PhysicalFileSize)
            || Footer.CommittedSize > static_cast<uint64>(MaxArchiveBytes)
            || Footer.DirectoryOffset < HeaderBytes || Footer.DirectorySize < DirectoryHeaderBytes
            || Footer.DirectorySize > DirectoryHeaderBytes + DirectoryRowBytes * FEntityArchiveStore::MaxChunks
            || (Footer.DirectorySize - DirectoryHeaderBytes) % DirectoryRowBytes != 0
            || Footer.DirectoryOffset > Footer.CommittedSize
            || Footer.DirectorySize > Footer.CommittedSize - Footer.DirectoryOffset
            || Footer.DirectoryOffset + Footer.DirectorySize
                != Footer.CommittedSize - CommitFooterBytes
            || Footer.DirectorySize > static_cast<uint64>(MAX_int32))
        {
            return false;
        }
        TArray<uint8> Directory;
        Directory.SetNumUninitialized(static_cast<int32>(Footer.DirectorySize));
        if (!Handle.Seek(static_cast<int64>(Footer.DirectoryOffset))
            || !ReadExact(Handle, Directory.GetData(), Directory.Num())
            || FCrc::MemCrc32(Directory.GetData(), Directory.Num()) != Footer.DirectoryCrc)
        {
            return false;
        }
        return DeserializeDirectory(Directory, Footer, OutState, OutChunks, OutError);
    }

    bool ReadFooterAt(
        IFileHandle& Handle,
        int64 PhysicalFileSize,
        int64 FooterOffset,
        FCommitFooter& OutFooter,
        FEntityArchiveStore::FRecord& OutState,
        TMap<FWorldChunkCoordinate, FEntityArchiveStore::FRecord>& OutChunks,
        FString& OutError)
    {
        if (FooterOffset < HeaderBytes
            || FooterOffset > PhysicalFileSize - CommitFooterBytes)
        {
            return false;
        }

        TArray<uint8> Bytes;
        Bytes.SetNumUninitialized(CommitFooterBytes);
        if (!Handle.Seek(FooterOffset)
            || !ReadExact(Handle, Bytes.GetData(), Bytes.Num()))
        {
            return false;
        }

        const FCommitFooter Footer = DeserializeFooter(Bytes);
        if (Footer.CommittedSize != static_cast<uint64>(FooterOffset + CommitFooterBytes))
        {
            return false;
        }

        FEntityArchiveStore::FRecord State;
        TMap<FWorldChunkCoordinate, FEntityArchiveStore::FRecord> Chunks;
        FString DirectoryError;
        if (!ReadDirectoryForFooter(
                Handle, PhysicalFileSize, Footer, State, Chunks, DirectoryError))
        {
            if (!DirectoryError.IsEmpty()) OutError = MoveTemp(DirectoryError);
            return false;
        }

        OutFooter = Footer;
        OutState = State;
        OutChunks = MoveTemp(Chunks);
        return true;
    }

    bool FindLatestValidFooter(
        IFileHandle& Handle,
        int64 PhysicalFileSize,
        FCommitFooter& OutFooter,
        FEntityArchiveStore::FRecord& OutState,
        TMap<FWorldChunkCoordinate, FEntityArchiveStore::FRecord>& OutChunks,
        FString& OutError)
    {
        if (PhysicalFileSize < HeaderBytes + CommitFooterBytes) return false;

        // The normal path is one fixed-size read at EOF. The reverse scan is entered only after an
        // interrupted append left bytes beyond the last durable footer.
        const int64 TailOffset = PhysicalFileSize - CommitFooterBytes;
        if (ReadFooterAt(
                Handle, PhysicalFileSize, TailOffset,
                OutFooter, OutState, OutChunks, OutError))
        {
            return true;
        }

        uint8 MagicBytes[sizeof(FooterMagic)] = {};
        for (int32 Shift = 0; Shift < 64; Shift += 8)
        {
            MagicBytes[Shift / 8] = static_cast<uint8>(FooterMagic >> Shift);
        }

        int64 SearchEnd = TailOffset;
        TArray<uint8> Window;
        while (SearchEnd > HeaderBytes)
        {
            const int64 SearchStart = FMath::Max<int64>(
                HeaderBytes, SearchEnd - RecoveryScanBytes);
            const int64 ReadEnd = FMath::Min<int64>(
                PhysicalFileSize, SearchEnd + CommitFooterBytes - 1);
            const int64 ReadSize = ReadEnd - SearchStart;
            if (ReadSize <= 0 || ReadSize > MAX_int32)
            {
                return false;
            }

            Window.SetNumUninitialized(static_cast<int32>(ReadSize));
            if (!Handle.Seek(SearchStart)
                || !ReadExact(Handle, Window.GetData(), Window.Num()))
            {
                return false;
            }

            const int32 LastCandidate = static_cast<int32>(SearchEnd - SearchStart - 1);
            for (int32 LocalOffset = LastCandidate; LocalOffset >= 0; --LocalOffset)
            {
                if (LocalOffset + CommitFooterBytes > Window.Num()
                    || FMemory::Memcmp(
                        Window.GetData() + LocalOffset,
                        MagicBytes,
                        sizeof(MagicBytes)) != 0)
                {
                    continue;
                }

                const int64 CandidateOffset = SearchStart + LocalOffset;
                if (ReadFooterAt(
                        Handle, PhysicalFileSize, CandidateOffset,
                        OutFooter, OutState, OutChunks, OutError))
                {
                    return true;
                }
            }
            SearchEnd = SearchStart;
        }
        return false;
    }

    bool JsonToString(const TSharedPtr<FJsonObject>& Json, FString& OutText)
    {
        OutText.Reset();
        const TSharedRef<FJsonObject> Object = Json.IsValid() ? Json.ToSharedRef() : MakeShared<FJsonObject>();
        const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
            TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&OutText);
        return FJsonSerializer::Serialize(Object, Writer);
    }

    bool SerializeChunk(
        const TArray<FWorldChunkObject>& Objects,
        TArray<uint8>& OutBytes,
        FString& OutError)
    {
        if (Objects.Num() > MaxObjectsPerChunk)
        {
            OutError = TEXT("An entity chunk exceeds the object-count safety limit");
            return false;
        }
        OutBytes.Reserve(ChunkHeaderBytes + ChunkObjectBytes * Objects.Num());
        FWriter Writer(OutBytes);
        Writer.U32(ChunkPayloadMagic);
        Writer.U16(PayloadVersion);
        Writer.U16(0);
        Writer.U32(static_cast<uint32>(Objects.Num()));
        TSet<FGuid> SeenEntities;
        SeenEntities.Reserve(Objects.Num());
        for (const FWorldChunkObject& Object : Objects)
        {
            if (!Object.EntityUUID.IsValid() || !Object.ModelUUID.IsValid()
                || !Object.GravityField.IsValid() || SeenEntities.Contains(Object.EntityUUID)
                || !FV3DRuntimeSafety::IsFiniteVector(Object.Location) || !FV3DRuntimeSafety::IsFiniteQuat(Object.Rotation)
                || !Object.Rotation.IsNormalized() || !FV3DRuntimeSafety::IsFiniteVector(Object.Scale)
                || !FV3DRuntimeSafety::IsFiniteVector(Object.Velocity) || !FV3DRuntimeSafety::IsFiniteVector(Object.AngularVelocity))
            {
                OutError = TEXT("An entity chunk contains an invalid model, duplicate entity UUID, or invalid dynamic transform");
                return false;
            }
            SeenEntities.Add(Object.EntityUUID);
            Writer.Guid(Object.EntityUUID);
            Writer.Guid(Object.ModelUUID);
            Writer.Vector(Object.Location);
            Writer.Quat(Object.Rotation);
            Writer.Vector(Object.Scale);
            Writer.Vector(Object.Velocity);
            Writer.Vector(Object.AngularVelocity);
            Writer.U32(Object.GravityField.bEnabled ? 1 : 0);
            Writer.U32(static_cast<uint32>(Object.GravityField.Falloff));
            Writer.I32(Object.GravityField.Priority);
            Writer.Double(Object.GravityField.RadiusCm);
            Writer.Double(Object.GravityField.StrengthCmPerSecondSquared);
            Writer.Vector(Object.GravityField.LocalCenter);
        }
        if (!Writer.IsOk() || OutBytes.Num() > FEntityArchiveStore::MaxChunkPayloadBytes)
        {
            OutError = TEXT("An entity chunk could not be serialized within its byte limit");
            return false;
        }
        return true;
    }

    bool DeserializeChunk(
        const TArray<uint8>& Bytes,
        TArray<FWorldChunkObject>& OutObjects,
        FString& OutError)
    {
        FReader Reader(Bytes);
        const uint32 ReadMagic = Reader.U32();
        const uint16 ReadVersion = Reader.U16();
        (void)Reader.U16();
        const uint32 Count = Reader.U32();
        if (!Reader.IsOk() || ReadMagic != ChunkPayloadMagic || ReadVersion != PayloadVersion
            || Count > MaxObjectsPerChunk || Reader.Remaining() != static_cast<int32>(Count) * ChunkObjectBytes)
        {
            OutError = TEXT("The entity chunk header or object count is invalid");
            return false;
        }
        TArray<FWorldChunkObject> Objects;
        Objects.Reserve(static_cast<int32>(Count));
        TSet<FGuid> SeenEntities;
        SeenEntities.Reserve(static_cast<int32>(Count));
        for (uint32 Index = 0; Index < Count; ++Index)
        {
            FWorldChunkObject Object;
            Object.EntityUUID = Reader.Guid();
            Object.ModelUUID = Reader.Guid();
            Object.Location = Reader.Vector();
            Object.Rotation = Reader.Quat();
            Object.Scale = Reader.Vector();
            Object.Velocity = Reader.Vector();
            Object.AngularVelocity = Reader.Vector();
            const uint32 Enabled = Reader.U32();
            const uint32 Falloff = Reader.U32();
            Object.GravityField.bEnabled = (Enabled == 1);
            Object.GravityField.Falloff = (Falloff <= 1) ? static_cast<EGravityFieldFalloff>(Falloff) : EGravityFieldFalloff::Linear;
            Object.GravityField.Priority = Reader.I32();
            Object.GravityField.RadiusCm = Reader.Double();
            Object.GravityField.StrengthCmPerSecondSquared = Reader.Double();
            Object.GravityField.LocalCenter = Reader.Vector();
            if (!Reader.IsOk())
            {
                OutError = FString::Printf(TEXT("Truncated entity object at chunk row %u"), Index);
                return false;
            }
            if (!Object.EntityUUID.IsValid() || !Object.ModelUUID.IsValid()
                || SeenEntities.Contains(Object.EntityUUID) || !FV3DRuntimeSafety::IsFiniteVector(Object.Location))
            {
                UE_LOG(LogTemp, Warning, TEXT("Skipping corrupted entity row %u in .dat chunk."), Index);
                continue;
            }
            // Sanitize recoverable numeric drift instead of rejecting the entire chunk.
            if (!FV3DRuntimeSafety::IsFiniteQuat(Object.Rotation) || Object.Rotation.SizeSquared() <= 1.e-8)
                Object.Rotation = FQuat::Identity;
            else if (!Object.Rotation.IsNormalized())
                Object.Rotation.Normalize();
            if (!FV3DRuntimeSafety::IsFiniteVector(Object.Scale) || Object.Scale.IsNearlyZero(1.e-4))
                Object.Scale = FVector::OneVector;
            if (!FV3DRuntimeSafety::IsFiniteVector(Object.Velocity)) Object.Velocity = FVector::ZeroVector;
            if (!FV3DRuntimeSafety::IsFiniteVector(Object.AngularVelocity)) Object.AngularVelocity = FVector::ZeroVector;
            if (Enabled > 1 || Falloff > 1 || !Object.GravityField.IsValid())
                Object.GravityField = FGravityFieldSettings();
            SeenEntities.Add(Object.EntityUUID);
            Objects.Add(MoveTemp(Object));
        }
        if (!Reader.IsAtEnd())
        {
            OutError = TEXT("The entity chunk is truncated or contains trailing bytes");
            return false;
        }
        OutObjects = MoveTemp(Objects);
        return true;
    }

    bool SerializeState(const FWorldRuntimeState& State, TArray<uint8>& OutBytes, FString& OutError)
    {
        if (!FMath::IsFinite(State.WorldTime) || State.Players.Num() > MaxPlayers)
        {
            OutError = TEXT("The world runtime state contains invalid time or too many players");
            return false;
        }
        FWriter Writer(OutBytes, true, static_cast<int32>(FEntityArchiveStore::MaxStatePayloadBytes));
        Writer.U32(StatePayloadMagic);
        Writer.U16(PayloadVersion);
        Writer.U16(0);
        Writer.Float(State.WorldTime);
        Writer.String(State.SelectedPlayer, MaxPathBytes);
        Writer.U32(static_cast<uint32>(State.Players.Num()));
        TSet<FString> SeenPlayers;
        for (const FWorldPlayerRecord& Player : State.Players)
        {
            const FString PlayerKey = Player.PlayerId.ToLower();
            if (Player.PlayerId.IsEmpty() || SeenPlayers.Contains(PlayerKey)
                || !FV3DRuntimeSafety::IsFiniteVector(Player.Location) || !FMath::IsFinite(Player.Rotation.Pitch)
                || !FMath::IsFinite(Player.Rotation.Yaw) || !FMath::IsFinite(Player.Rotation.Roll)
                || !FMath::IsFinite(Player.Health) || !FMath::IsFinite(Player.Strength) || Player.Strength < 0.0f || Player.Level < 1
                || Player.Items.Num() > MaxItemsPerPlayer)
            {
                OutError = TEXT("The world runtime state contains an invalid player row");
                return false;
            }
            SeenPlayers.Add(PlayerKey);
            Writer.String(Player.PlayerId, MaxNameBytes);
            Writer.String(Player.DisplayName, MaxNameBytes);
            Writer.Vector(Player.Location);
            Writer.Double(Player.Rotation.Pitch);
            Writer.Double(Player.Rotation.Yaw);
            Writer.Double(Player.Rotation.Roll);
            Writer.Float(Player.Health);
            Writer.I32(Player.Level);
            Writer.String(Player.PlayerGameMode, MaxNameBytes);
            Writer.U32(static_cast<uint32>(Player.Items.Num()));
            for (const FString& Item : Player.Items)
            {
                Writer.String(Item, MaxPathBytes);
                if (!Writer.IsOk()) break;
            }
            if (!Writer.IsOk()) break;
            TSharedRef<FJsonObject> SerializedCustom = MakeShared<FJsonObject>();
            if (Player.CustomJson.IsValid())
            {
                SerializedCustom->Values = Player.CustomJson->Values;
            }
            SerializedCustom->SetNumberField(TEXT("Strength"), FMath::Clamp(Player.Strength, 0.0f, 100.0f));
            FString CustomJson;
            if (!JsonToString(SerializedCustom, CustomJson))
            {
                OutError = TEXT("A player custom JSON object could not be serialized");
                return false;
            }
            Writer.String(CustomJson, MaxJsonBytes);
            if (!Writer.IsOk()) break;
        }
        if (State.bHasWeatherState)
        {
            Writer.U32(WeatherStateTag);
            Writer.U8(State.bWeatherEnabled ? 1 : 0);
            Writer.String(State.WeatherPreset, MaxNameBytes);
            Writer.Float(FMath::IsFinite(State.WeatherIntensity) ? FMath::Clamp(State.WeatherIntensity, 0.0f, 10.0f) : 1.0f);
        }
        if (!Writer.IsOk() || OutBytes.Num() > FEntityArchiveStore::MaxStatePayloadBytes)
        {
            OutError = TEXT("The world runtime state exceeded a bounded field or byte limit");
            return false;
        }
        return true;
    }

    bool DeserializeState(const TArray<uint8>& Bytes, FWorldRuntimeState& OutState, FString& OutError)
    {
        FReader Reader(Bytes);
        const uint32 ReadMagic = Reader.U32();
        const uint16 ReadVersion = Reader.U16();
        (void)Reader.U16();
        FWorldRuntimeState State;
        State.WorldTime = Reader.Float();
        State.SelectedPlayer = Reader.String(MaxPathBytes);
        const uint32 Count = Reader.U32();
        if (!FMath::IsFinite(State.WorldTime)) State.WorldTime = 0.0f;
        if (!Reader.IsOk() || ReadMagic != StatePayloadMagic || ReadVersion != PayloadVersion
            || Count > MaxPlayers || Count > static_cast<uint32>(Reader.Remaining() / 76))
        {
            OutError = TEXT("The world runtime state header is invalid");
            return false;
        }
        TSet<FString> SeenPlayers;
        State.Players.Reserve(static_cast<int32>(Count));
        for (uint32 Index = 0; Index < Count; ++Index)
        {
            FWorldPlayerRecord& Player = State.Players.AddDefaulted_GetRef();
            Player.PlayerId = Reader.String(MaxNameBytes);
            Player.DisplayName = Reader.String(MaxNameBytes);
            Player.Location = Reader.Vector();
            const double Pitch = Reader.Double();
            const double Yaw = Reader.Double();
            const double Roll = Reader.Double();
            Player.Health = Reader.Float();
            Player.Level = Reader.I32();
            Player.PlayerGameMode = Reader.String(MaxNameBytes);
            const uint32 ItemCount = Reader.U32();
            const FString PlayerKey = Player.PlayerId.ToLower();
            if (!FV3DRuntimeSafety::IsFiniteVector(Player.Location)) Player.Location = FVector::ZeroVector;
            Player.Rotation = FMath::IsFinite(Pitch) && FMath::IsFinite(Yaw) && FMath::IsFinite(Roll)
                ? FRotator(Pitch, Yaw, Roll).GetNormalized() : FRotator::ZeroRotator;
            if (!FMath::IsFinite(Player.Health)) Player.Health = 100.0f;
            if (Player.Level < 1) Player.Level = 1;
            if (!Reader.IsOk() || Player.PlayerId.IsEmpty() || SeenPlayers.Contains(PlayerKey)
                || ItemCount > MaxItemsPerPlayer || ItemCount > static_cast<uint32>(Reader.Remaining() / 4))
            {
                OutError = FString::Printf(TEXT("Invalid player row %u in world runtime state"), Index);
                return false;
            }
            SeenPlayers.Add(PlayerKey);
            Player.Items.Reserve(static_cast<int32>(ItemCount));
            for (uint32 ItemIndex = 0; ItemIndex < ItemCount && Reader.IsOk(); ++ItemIndex)
                Player.Items.Add(Reader.String(MaxPathBytes));
            const FString CustomJson = Reader.String(MaxJsonBytes);
            FSafeJsonLimits Limits;
            Limits.MaxFileBytes = MaxJsonBytes;
            Limits.bAllowBackupRecovery = false;
            const FSafeJsonLoadResult Json = FSafeFileIO::ParseJsonText(
                CustomJson.IsEmpty() ? TEXT("{}") : CustomJson,
                FString::Printf(TEXT(".dat Player[%u]"), Index),
                Limits);
            if (!Reader.IsOk() || !Json.IsSuccess())
            {
                OutError = FString::Printf(TEXT("Invalid custom JSON for .dat player row %u"), Index);
                return false;
            }
            Player.CustomJson = Json.JsonObject;
            double LoadedStrength = 1.0;
            if (Player.CustomJson.IsValid()
                && Player.CustomJson->TryGetNumberField(TEXT("Strength"), LoadedStrength)
                && FMath::IsFinite(LoadedStrength))
            {
                Player.Strength = FMath::Clamp(static_cast<float>(LoadedStrength), 0.0f, 100.0f);
            }
            else
            {
                Player.Strength = 1.0f;
            }
        }
        if (!Reader.IsAtEnd())
        {
            const uint32 TrailingTag = Reader.U32();
            if (!Reader.IsOk() || TrailingTag != WeatherStateTag)
            {
                OutError = TEXT("The world runtime state is truncated or contains trailing bytes");
                return false;
            }
            State.bHasWeatherState = true;
            State.bWeatherEnabled = (Reader.U8() != 0);
            State.WeatherPreset = Reader.String(MaxNameBytes);
            const float LoadedIntensity = Reader.Float();
            State.WeatherIntensity = FMath::IsFinite(LoadedIntensity) ? FMath::Clamp(LoadedIntensity, 0.0f, 10.0f) : 1.0f;
            if (!Reader.IsOk() || !Reader.IsAtEnd())
            {
                OutError = TEXT("The world runtime state weather trailer is invalid");
                return false;
            }
        }
        OutState = MoveTemp(State);
        return true;
    }

    bool ReadRecordPayload(
        const FString& Path,
        const FEntityArchiveStore::FRecord& Record,
        int64 MaxBytes,
        TArray<uint8>& OutBytes,
        FString& OutError)
    {
        OutBytes.Reset();
        if (Record.Size == 0 || Record.Size > static_cast<uint64>(MaxBytes)
            || Record.Size > static_cast<uint64>(MAX_int32))
        {
            OutError = TEXT("The .dat record size is invalid");
            return false;
        }
        IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
        TUniquePtr<IFileHandle> Handle(PlatformFile.OpenRead(*Path, true));
        if (!Handle.IsValid())
        {
            OutError = TEXT("The .dat archive could not be opened for a record read");
            return false;
        }

        // Cache and validate the signed platform size once. Repeated Size() calls can be system
        // calls, and casting a negative error result to uint64 would otherwise make it look huge.
        const int64 PhysicalSize = Handle->Size();
        if (PhysicalSize < 0
            || Record.Offset > static_cast<uint64>(PhysicalSize)
            || Record.Size > static_cast<uint64>(PhysicalSize) - Record.Offset
            || !Handle->Seek(static_cast<int64>(Record.Offset)))
        {
            OutError = TEXT("The .dat record range is outside the current file");
            return false;
        }
        TArray<uint8> Bytes;
        Bytes.SetNumUninitialized(static_cast<int32>(Record.Size));
        if (!ReadExact(*Handle, Bytes.GetData(), Bytes.Num())
            || FCrc::MemCrc32(Bytes.GetData(), Bytes.Num()) != Record.Crc)
        {
            OutError = TEXT("The .dat record read or CRC validation failed");
            return false;
        }
        OutBytes = MoveTemp(Bytes);
        return true;
    }

    // A matching CRC is a fast candidate filter, not proof of equality. Verify the
    // committed range before skipping a write so an externally damaged payload can be repaired.
    bool RecordMatchesPayload(const FString& Path, const FEntityArchiveStore::FRecord& Record,
        const TArray<uint8>& Payload)
    {
        IPlatformFile& Files = FPlatformFileManager::Get().GetPlatformFile();
        TUniquePtr<IFileHandle> Handle(Files.OpenRead(*Path, true));
        if (!Handle || !Handle->Seek(static_cast<int64>(Record.Offset))) return false;
        TArray<uint8> Block;
        Block.SetNumUninitialized(FMath::Min(Payload.Num(), 64 * 1024));
        for (int32 Offset = 0; Offset < Payload.Num();)
        {
            const int32 Count = FMath::Min(Payload.Num() - Offset, Block.Num());
            if (!ReadExact(*Handle, Block.GetData(), Count)
                || FMemory::Memcmp(Block.GetData(), Payload.GetData() + Offset, Count) != 0) return false;
            Offset += Count;
        }
        return true;
    }

    FString MakeTemporaryArchivePath(const FString& ArchivePath)
    {
        return ArchivePath + TEXT(".tmp");
    }

    FString MakePreviousArchivePath(const FString& ArchivePath)
    {
        return ArchivePath + TEXT(".bak");
    }

    bool CreateEmptyArchiveFile(const FString& ArchivePath, FString& OutError)
    {
        IFileManager& FileManager = IFileManager::Get();
        if (!FileManager.MakeDirectory(*FPaths::GetPath(ArchivePath), true))
        {
            OutError = FString::Printf(TEXT("The .dat directory could not be created: %s"), *ArchivePath);
            return false;
        }

        TArray<uint8> EmptyDirectory;
        FEntityArchiveStore::FRecord EmptyState;
        TMap<FWorldChunkCoordinate, FEntityArchiveStore::FRecord> EmptyChunks;
        if (!SerializeDirectory(EmptyState, EmptyChunks, EmptyDirectory, OutError)) return false;

        FCommitFooter FirstFooter;
        FirstFooter.ReadMagic = FooterMagic;
        FirstFooter.Generation = 1;
        FirstFooter.DirectoryOffset = HeaderBytes;
        FirstFooter.DirectorySize = EmptyDirectory.Num();
        FirstFooter.DirectoryCrc = FCrc::MemCrc32(EmptyDirectory.GetData(), EmptyDirectory.Num());
        FirstFooter.CommittedSize = HeaderBytes + EmptyDirectory.Num() + CommitFooterBytes;
        const TArray<uint8> FooterBytes = SerializeFooter(FirstFooter);

        TArray<uint8> Header;
        Header.Reserve(HeaderBytes + EmptyDirectory.Num() + CommitFooterBytes);
        FWriter HeaderWriter(Header);
        HeaderWriter.U64(Magic);
        HeaderWriter.U32(Version);
        HeaderWriter.U32(HeaderBytes);
        Header.SetNumZeroed(HeaderBytes, EAllowShrinking::No);
        Header.Append(EmptyDirectory);
        Header.Append(FooterBytes);
        if (!HeaderWriter.IsOk() || FooterBytes.Num() != CommitFooterBytes)
        {
            OutError = TEXT("The initial .dat header or commit footer could not be serialized");
            return false;
        }
        const FSafeFileWriteResult Created = FSafeFileIO::SaveBinaryBlocking(
            Header, ArchivePath, FEntityArchiveStore::MaxChunkPayloadBytes);
        if (!Created.IsSuccess())
        {
            OutError = Created.Error;
            return false;
        }
        return true;
    }

    bool TryValidateArchiveFile(
        IPlatformFile& PlatformFile,
        const FString& ArchivePath,
        FCommitFooter& OutFooter,
        FEntityArchiveStore::FRecord& OutState,
        TMap<FWorldChunkCoordinate, FEntityArchiveStore::FRecord>& OutChunks,
        FString& OutError)
    {
        TUniquePtr<IFileHandle> Handle(PlatformFile.OpenRead(*ArchivePath));
        if (!Handle.IsValid())
        {
            OutError = TEXT("The .dat file is unreadable or has an invalid physical size");
            return false;
        }

        const int64 PhysicalSize = Handle->Size();
        if (PhysicalSize < HeaderBytes || PhysicalSize > MaxArchiveBytes)
        {
            OutError = TEXT("The .dat file is unreadable or has an invalid physical size");
            return false;
        }
        TArray<uint8> Header;
        Header.SetNumUninitialized(HeaderBytes);
        if (!ReadExact(*Handle, Header.GetData(), Header.Num()))
        {
            OutError = TEXT("The .dat fixed header could not be read");
            return false;
        }
        FReader HeaderReader(Header);
        const uint64 ReadMagic = HeaderReader.U64();
        const uint32 ReadVersion = HeaderReader.U32();
        const uint32 ReadHeaderSize = HeaderReader.U32();
        if (!HeaderReader.IsOk() || ReadMagic != Magic || ReadVersion != Version
            || ReadHeaderSize != HeaderBytes)
        {
            OutError = TEXT("The .dat magic, version or header size is invalid");
            return false;
        }

        return FindLatestValidFooter(
            *Handle, PhysicalSize, OutFooter, OutState, OutChunks, OutError);
    }

    // The previous footer remains valid if any write fails. Flush payloads and their
    // directory before publishing the footer so recovery cannot observe an incomplete generation.
    bool AppendArchiveCommit(
        const FString& ArchivePath,
        const int64 ExpectedBaseSize,
        const TArray<const TArray<uint8>*>& PayloadsToAppend,
        const TArray<uint8>& Directory,
        const uint64 NextGeneration,
        FString& OutError)
    {
        IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
        int64 TotalPayloadBytes = 0;
        for (const TArray<uint8>* Payload : PayloadsToAppend)
        {
            if (!Payload || Payload->IsEmpty())
            {
                OutError = TEXT("A .dat append contains an empty payload");
                return false;
            }
            if (TotalPayloadBytes > MaxArchiveBytes - Payload->Num())
            {
                OutError = TEXT("The .dat payloads exceed the archive safety limit");
                return false;
            }
            TotalPayloadBytes += Payload->Num();
        }

        const int64 DirectoryOffset = ExpectedBaseSize + TotalPayloadBytes;
        const int64 CommittedSize = DirectoryOffset + Directory.Num() + CommitFooterBytes;
        if (ExpectedBaseSize < HeaderBytes || CommittedSize > MaxArchiveBytes)
        {
            OutError = TEXT("The .dat resulting file size exceeds the archive safety limit");
            return false;
        }

        FCommitFooter Footer;
        Footer.ReadMagic = FooterMagic;
        Footer.Generation = NextGeneration;
        Footer.DirectoryOffset = static_cast<uint64>(DirectoryOffset);
        Footer.DirectorySize = static_cast<uint64>(Directory.Num());
        Footer.DirectoryCrc = FCrc::MemCrc32(Directory.GetData(), Directory.Num());
        Footer.CommittedSize = static_cast<uint64>(CommittedSize);
        const TArray<uint8> FooterBytes = SerializeFooter(Footer);
        if (FooterBytes.Num() != CommitFooterBytes)
        {
            OutError = TEXT("The .dat commit footer could not be serialized");
            return false;
        }

        TUniquePtr<IFileHandle> Dst(PlatformFile.OpenWrite(*ArchivePath, true, true));
        if (!Dst || Dst->Size() != ExpectedBaseSize || Dst->Tell() != ExpectedBaseSize)
        {
            OutError = TEXT("The .dat archive size changed before append");
            return false;
        }
        for (const TArray<uint8>* Payload : PayloadsToAppend)
        {
            if (!WriteExact(*Dst, Payload->GetData(), Payload->Num()))
            {
                OutError = TEXT("Failed to append .dat payload");
                return false;
            }
        }
        if (!WriteExact(*Dst, Directory.GetData(), Directory.Num()) || !Dst->Flush(true)
            || !WriteExact(*Dst, FooterBytes.GetData(), FooterBytes.Num()) || !Dst->Flush(true)
            || Dst->Tell() != CommittedSize)
        {
            OutError = TEXT("Failed to publish .dat commit footer");
            return false;
        }
        return true;
    }

    /**
     * Rewrites the .dat archive containing ONLY live RuntimeState + live ChunkRecords when dead
     * appended bytes exceed LiveBytes + 512 KiB, using the same atomic temp-file + backup swap.
     */
    bool WriteCompactedArchive(
        const FString& ArchivePath,
        const FEntityArchiveStore::FRecord& OldStateRecord,
        const TMap<FWorldChunkCoordinate, FEntityArchiveStore::FRecord>& OldChunks,
        const TArray<uint8>* NewStatePayload,
        const TMap<FWorldChunkCoordinate, TArray<uint8>>* NewChunkPayloads,
        const TSet<FWorldChunkCoordinate>* NewChunkSources,
        const uint64 NextGeneration,
        FEntityArchiveStore::FRecord& OutStateRecord,
        TMap<FWorldChunkCoordinate, FEntityArchiveStore::FRecord>& OutChunks,
        FString& OutError)
    {
        IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
        const FString TempPath = MakeTemporaryArchivePath(ArchivePath);
        PlatformFile.DeleteFile(*TempPath);

        TUniquePtr<IFileHandle> Src(PlatformFile.OpenRead(*ArchivePath));
        if (!Src.IsValid() || Src->Size() < HeaderBytes)
        {
            OutError = TEXT("Cannot open .dat archive for compaction");
            return false;
        }
        TArray<uint8> HeaderRaw;
        HeaderRaw.SetNumUninitialized(HeaderBytes);
        if (!ReadExact(*Src, HeaderRaw.GetData(), HeaderBytes))
        {
            OutError = TEXT("Failed to read .dat header during compaction");
            return false;
        }

        TUniquePtr<IFileHandle> Dst(PlatformFile.OpenWrite(*TempPath, false, false));
        if (!Dst.IsValid() || !WriteExact(*Dst, HeaderRaw.GetData(), HeaderBytes))
        {
            Dst.Reset();
            PlatformFile.DeleteFile(*TempPath);
            OutError = TEXT("Failed to initialize temporary file for .dat compaction");
            return false;
        }

        int64 Cursor = HeaderBytes;
        // Reuse a bounded buffer across all live ranges. Incremental CRC verifies the copy.
        TArray<uint8> CopyBuffer;
        constexpr int32 CopyBlockBytes = 256 * 1024;
        auto CopyOldRecord = [&](const FEntityArchiveStore::FRecord& OldRec, FEntityArchiveStore::FRecord& OutRec) -> bool
        {
            OutRec = OldRec;
            if (OldRec.Size == 0)
            {
                OutRec.Offset = 0;
                return true;
            }
            if (!Src->Seek(static_cast<int64>(OldRec.Offset))) return false;
            uint32 Crc = 0;
            for (uint64 Remaining = OldRec.Size; Remaining > 0;)
            {
                const int32 Count = static_cast<int32>(FMath::Min<uint64>(Remaining, CopyBlockBytes));
                CopyBuffer.SetNumUninitialized(Count, EAllowShrinking::No);
                if (!ReadExact(*Src, CopyBuffer.GetData(), Count) || !WriteExact(*Dst, CopyBuffer.GetData(), Count))
                    return false;
                Crc = FCrc::MemCrc32(CopyBuffer.GetData(), Count, Crc);
                Remaining -= Count;
            }
            OutRec.Offset = static_cast<uint64>(Cursor);
            Cursor += static_cast<int64>(OldRec.Size);
            return Crc == OldRec.Crc;
        };

        OutStateRecord = FEntityArchiveStore::FRecord();
        if (NewStatePayload && !NewStatePayload->IsEmpty())
        {
            if (!WriteExact(*Dst, NewStatePayload->GetData(), NewStatePayload->Num()))
            {
                Dst.Reset(); PlatformFile.DeleteFile(*TempPath);
                OutError = TEXT("Failed to write compacted runtime state");
                return false;
            }
            OutStateRecord.Offset = static_cast<uint64>(Cursor);
            OutStateRecord.Size = static_cast<uint64>(NewStatePayload->Num());
            OutStateRecord.Crc = FCrc::MemCrc32(NewStatePayload->GetData(), NewStatePayload->Num());
            Cursor += NewStatePayload->Num();
        }
        else if (!CopyOldRecord(OldStateRecord, OutStateRecord))
        {
            Dst.Reset(); PlatformFile.DeleteFile(*TempPath);
            OutError = TEXT("Failed to copy live runtime state during compaction");
            return false;
        }

        TSet<FWorldChunkCoordinate> AllCoords;
        for (const auto& P : OldChunks) AllCoords.Add(P.Key);
        if (NewChunkPayloads) for (const auto& P : *NewChunkPayloads) AllCoords.Add(P.Key);
        TArray<FWorldChunkCoordinate> SortedCoords = AllCoords.Array();
        SortedCoords.Sort(CoordinateLess);

        OutChunks.Reset();
        OutChunks.Reserve(SortedCoords.Num());
        for (const FWorldChunkCoordinate& Coord : SortedCoords)
        {
            if (NewChunkPayloads)
            {
                if (const TArray<uint8>* NewBuf = NewChunkPayloads->Find(Coord))
                {
                    if (!WriteExact(*Dst, NewBuf->GetData(), NewBuf->Num()))
                    {
                        Dst.Reset(); PlatformFile.DeleteFile(*TempPath);
                        OutError = TEXT("Failed to write new chunk during compaction");
                        return false;
                    }
                    FEntityArchiveStore::FRecord Rec;
                    Rec.Offset = static_cast<uint64>(Cursor);
                    Rec.Size = static_cast<uint64>(NewBuf->Num());
                    Rec.Crc = FCrc::MemCrc32(NewBuf->GetData(), NewBuf->Num());
                    Rec.bContainsGravitySource = NewChunkSources && NewChunkSources->Contains(Coord);
                    OutChunks.Add(Coord, Rec);
                    Cursor += NewBuf->Num();
                    continue;
                }
            }
            if (const FEntityArchiveStore::FRecord* OldRec = OldChunks.Find(Coord))
            {
                FEntityArchiveStore::FRecord NewRec;
                if (!CopyOldRecord(*OldRec, NewRec))
                {
                    Dst.Reset(); PlatformFile.DeleteFile(*TempPath);
                    OutError = TEXT("Failed to copy live chunk during compaction");
                    return false;
                }
                OutChunks.Add(Coord, NewRec);
            }
        }

        TArray<uint8> Directory;
        if (!SerializeDirectory(OutStateRecord, OutChunks, Directory, OutError))
        {
            Dst.Reset(); PlatformFile.DeleteFile(*TempPath);
            return false;
        }
        const int64 DirectoryOffset = Cursor;
        const int64 CommittedSize = DirectoryOffset + Directory.Num() + CommitFooterBytes;
        FCommitFooter Footer;
        Footer.ReadMagic = FooterMagic;
        Footer.Generation = NextGeneration;
        Footer.DirectoryOffset = static_cast<uint64>(DirectoryOffset);
        Footer.DirectorySize = static_cast<uint64>(Directory.Num());
        Footer.DirectoryCrc = FCrc::MemCrc32(Directory.GetData(), Directory.Num());
        Footer.CommittedSize = static_cast<uint64>(CommittedSize);
        const TArray<uint8> FooterBytes = SerializeFooter(Footer);
        if (FooterBytes.Num() != CommitFooterBytes
            || !WriteExact(*Dst, Directory.GetData(), Directory.Num())
            || !WriteExact(*Dst, FooterBytes.GetData(), FooterBytes.Num())
            || !Dst->Flush(true))
        {
            Dst.Reset(); PlatformFile.DeleteFile(*TempPath);
            OutError = TEXT("Failed to flush compacted .dat directory and footer");
            return false;
        }
        Src.Reset();
        Dst.Reset();

        if (PlatformFile.FileSize(*TempPath) != CommittedSize)
        {
            PlatformFile.DeleteFile(*TempPath);
            OutError = TEXT("Compacted .dat failed size verification");
            return false;
        }
        return true;
    }

    // Caller holds the directory write lock from the first rename until the new offsets are published.
    bool PromoteCompactedArchive(const FString& ArchivePath, FString& OutError)
    {
        IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
        const FString TempPath = MakeTemporaryArchivePath(ArchivePath);
        const FString PrevPath = MakePreviousArchivePath(ArchivePath);
        if (!PlatformFile.MoveFile(*PrevPath, *ArchivePath))
        {
            PlatformFile.DeleteFile(*TempPath);
            OutError = TEXT("Could not stage backup during .dat compaction");
            return false;
        }
        if (!PlatformFile.MoveFile(*ArchivePath, *TempPath))
        {
            if (PlatformFile.FileExists(*PrevPath) && !PlatformFile.FileExists(*ArchivePath))
            {
                PlatformFile.MoveFile(*ArchivePath, *PrevPath);
            }
            PlatformFile.DeleteFile(*TempPath);
            OutError = TEXT("Could not promote compacted .dat archive");
            return false;
        }
        if (PlatformFile.FileExists(*PrevPath))
        {
            PlatformFile.DeleteFile(*PrevPath);
        }
        return true;
    }

    uint64 ComputeLiveArchiveBytes(
        const FEntityArchiveStore::FRecord& StateRec,
        const TMap<FWorldChunkCoordinate, FEntityArchiveStore::FRecord>& Chunks)
    {
        uint64 Live = HeaderBytes + DirectoryHeaderBytes + CommitFooterBytes
            + static_cast<uint64>(Chunks.Num()) * DirectoryRowBytes + StateRec.Size;
        for (const auto& Pair : Chunks)
        {
            Live += Pair.Value.Size;
        }
        return Live;
    }
}

FString FEntityArchiveStore::MakeArchivePath(const FString& WorldRoot)
{
    const FString Normalized = FSafeFileIO::NormalizeFilePath(WorldRoot);
    if (Normalized.IsEmpty()) return FString();
    const FString WorldName = FPaths::GetCleanFilename(Normalized);
    const FString WorldsRoot = FPaths::GetPath(Normalized);
    return WorldName.IsEmpty() ? FString()
        : FPaths::Combine(FPaths::GetPath(WorldsRoot), TEXT("Data"), WorldName + TEXT(".dat"));
}

TSharedPtr<FEntityArchiveStore, ESPMode::ThreadSafe> FEntityArchiveStore::Open(
    const FString& WorldRoot,
    bool bCreateIfMissing,
    FString& OutError)
{
    auto Store = FindOrOpen(WorldRoot, bCreateIfMissing, OutError);
    // Claim any pending final checkpoint after releasing the registry lock. A reopen worker
    // can execute it directly without waiting on an unstarted worker or stalling other worlds.
    if (Store) Store->FlushFinalWrites();
    return Store;
}

TSharedPtr<FEntityArchiveStore, ESPMode::ThreadSafe> FEntityArchiveStore::FindOrOpen(
    const FString& WorldRoot,
    bool bCreateIfMissing,
    FString& OutError)
{
    using namespace EntityArchivePrivate;
    OutError.Reset();
    const FString ArchivePath = FSafeFileIO::NormalizeFilePath(MakeArchivePath(WorldRoot));
    if (ArchivePath.IsEmpty())
    {
        OutError = TEXT("The explicit world root cannot produce a .dat path");
        return nullptr;
    }

    // Use a single registry entry for case variants of Windows file paths. Fold only the
    // process registry key so two spelling variants cannot obtain independent writer mutexes.
    FString RegistryKey = ArchivePath;
#if PLATFORM_WINDOWS || PLATFORM_MAC
    RegistryKey.ToLowerInline();
#endif

    FScopeLock RegistryLock(&StoreRegistryMutex);
    if (const TWeakPtr<FEntityArchiveStore, ESPMode::ThreadSafe>* ExistingWeak =
            StoreRegistry.Find(RegistryKey))
    {
        if (TSharedPtr<FEntityArchiveStore, ESPMode::ThreadSafe> Existing = ExistingWeak->Pin())
        {
            return Existing;
        }
    }
    // Drop expired worlds when opening a different archive. Weak entries still own path strings.
    for (auto It = StoreRegistry.CreateIterator(); It; ++It)
        if (!It.Value().IsValid()) It.RemoveCurrent();

    IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
    const FString TempPath = MakeTemporaryArchivePath(ArchivePath);
    const FString PrevPath = MakePreviousArchivePath(ArchivePath);
    if (PlatformFile.FileExists(*TempPath))
    {
        PlatformFile.DeleteFile(*TempPath);
    }

    // An interrupted compaction in the supplied implementation staged its only live copy
    // under .prev. Recover that outstanding transaction before creating a new empty archive.
    if (!PlatformFile.FileExists(*ArchivePath) && !PlatformFile.FileExists(*PrevPath))
    {
        const FString StagedPath = ArchivePath + TEXT(".prev");
        if (PlatformFile.FileExists(*StagedPath) && !PlatformFile.MoveFile(*ArchivePath, *StagedPath))
        {
            OutError = TEXT("Could not recover the staged .dat archive");
            return nullptr;
        }
    }

    // Recover from an interrupted atomic swap if the primary was moved to .bak before a crash.
    if (!PlatformFile.FileExists(*ArchivePath) && PlatformFile.FileExists(*PrevPath))
    {
        if (!PlatformFile.MoveFile(*ArchivePath, *PrevPath))
        {
            OutError = TEXT("Could not restore the .dat backup");
            return nullptr;
        }
    }

    if (!PlatformFile.FileExists(*ArchivePath))
    {
        if (!bCreateIfMissing)
        {
            OutError = FString::Printf(TEXT("The .dat file is missing and cannot be created: %s"), *ArchivePath);
            return nullptr;
        }
        if (!CreateEmptyArchiveFile(ArchivePath, OutError))
        {
            return nullptr;
        }
    }

    FCommitFooter BestFooter;
    FRecord BestState;
    TMap<FWorldChunkCoordinate, FRecord> BestChunks;
    FString ValidationError;
    bool bValid = TryValidateArchiveFile(PlatformFile, ArchivePath, BestFooter, BestState, BestChunks, ValidationError);

    // If primary is corrupted and a .bak backup exists, try recovering from .bak.
    if (!bValid && PlatformFile.FileExists(*PrevPath))
    {
        FString BackupError;
        if (TryValidateArchiveFile(PlatformFile, PrevPath, BestFooter, BestState, BestChunks, BackupError))
        {
            if (!PlatformFile.DeleteFile(*ArchivePath) || !PlatformFile.MoveFile(*ArchivePath, *PrevPath))
            {
                OutError = TEXT("The validated .dat backup could not be restored");
                return nullptr;
            }
            UE_LOG(LogTemp, Warning, TEXT("[EntityArchive] Recovered corrupted .dat from backup journal: %s"), *ArchivePath);
            bValid = true;
        }
    }

    // If still corrupted and creation is allowed, quarantine the broken file and recreate cleanly
    // so corrupted save data can never lock world startup or freeze character movement.
    if (!bValid && bCreateIfMissing)
    {
        const FString QuarantinePath = ArchivePath + TEXT(".corrupt_") + FGuid::NewGuid().ToString();
        if (!PlatformFile.MoveFile(*QuarantinePath, *ArchivePath))
        {
            OutError = TEXT("The previous .dat archive could not be preserved for recovery");
            return nullptr;
        }
        UE_LOG(LogTemp, Error,
            TEXT("[EntityArchive] Quarantined corrupted .dat to %s (Reason=%s) and creating a clean archive."),
            *QuarantinePath, *ValidationError);
        if (!CreateEmptyArchiveFile(ArchivePath, OutError))
        {
            return nullptr;
        }
        bValid = TryValidateArchiveFile(PlatformFile, ArchivePath, BestFooter, BestState, BestChunks, ValidationError);
    }

    if (!bValid)
    {
        OutError = ValidationError.IsEmpty()
            ? TEXT("No valid .dat commit footer could be recovered")
            : ValidationError;
        return nullptr;
    }
    if (PlatformFile.FileExists(*PrevPath))
    {
        PlatformFile.DeleteFile(*PrevPath);
    }

    TSharedPtr<FEntityArchiveStore, ESPMode::ThreadSafe> Result =
        MakeShared<FEntityArchiveStore, ESPMode::ThreadSafe>();
    Result->Path = ArchivePath;
    Result->ChunkRecords = MoveTemp(BestChunks);
    for (const auto& Pair : Result->ChunkRecords)
        if (Pair.Value.bContainsGravitySource) Result->GravitySourceChunks.Add(Pair.Key);
    Result->RuntimeStateRecord = BestState;
    Result->Generation = BestFooter.Generation;
    Result->NextWriteOrder = BestFooter.Generation;
    StoreRegistry.Add(RegistryKey, Result);
    return Result;
}

void FEntityArchiveStore::FinishSession(TFunction<void(FEntityArchiveStore&)> FinalWrite)
{
    {
        FScopeLock Lock(&FinalWriteMutex);
        FinalWrites.Add(MoveTemp(FinalWrite));
    }
    if (!FSafeFileIO::RunTrackedWorker([Store = AsShared()] { Store->FlushFinalWrites(); }, true))
    {
        // During shutdown a new worker can be rejected. Complete the accepted snapshot here.
        FlushFinalWrites();
    }
}

void FEntityArchiveStore::FlushFinalWrites()
{
    FScopeLock Lock(&FinalWriteMutex);
    for (auto& Write : FinalWrites) Write(*this);
    FinalWrites.Empty();
}

uint64 FEntityArchiveStore::GetGeneration() const
{
    FReadScopeLock Lock(DirectoryLock);
    return Generation;
}

bool FEntityArchiveStore::ContainsChunk(
    const FWorldChunkCoordinate& Coordinate) const
{
    // A shared lock lets callers skip an OS read for an absent spatial cell while other ranges load.
    FReadScopeLock Lock(DirectoryLock);
    return ChunkRecords.Contains(Coordinate);
}

int64 FEntityArchiveStore::EstimateChunkLoadBytes(const FWorldChunkCoordinate& Coordinate) const
{
    FReadScopeLock Lock(DirectoryLock);
    const FRecord* Record = ChunkRecords.Find(Coordinate);
    if (!Record) return 0;
    // The bounded decoder requires at least 212 encoded bytes for every output object. Both
    // arrays overlap while decoding; reserve both instead of charging only the on-disk range.
    const int64 Bytes = static_cast<int64>(Record->Size);
    return EntityArchivePrivate::EstimateChunkPeakBytes(Bytes);
}

bool FEntityArchiveStore::LoadChunk(
    const FWorldChunkCoordinate& Coordinate,
    TArray<FWorldChunkObject>& OutObjects,
    FString& OutError,
    const int64 MaxTransientBytes) const
{
    using namespace EntityArchivePrivate;
    OutObjects.Reset();
    OutError.Reset();
    TArray<uint8> Bytes;
    {
        // Offsets are valid in this file layout until the read handle closes. Decoding
        // happens after releasing the shared lock so compaction can publish immediately.
        FReadScopeLock Lock(DirectoryLock);
        const FRecord* Record = ChunkRecords.Find(Coordinate);
        if (!Record) return true;
        if (EstimateChunkPeakBytes(static_cast<int64>(Record->Size)) > MaxTransientBytes)
        {
            OutError = TEXT("Entity chunk changed size after memory admission; retry required");
            return false;
        }
        if (!ReadRecordPayload(Path, *Record, MaxChunkPayloadBytes, Bytes, OutError)) return false;
    }
    return DeserializeChunk(Bytes, OutObjects, OutError);
}

FSafeFileWriteResult FEntityArchiveStore::SaveChunk(
    const FWorldChunkCoordinate& Coordinate,
    const TArray<FWorldChunkObject>& Objects,
    uint64 WriteOrder)
{
    using namespace EntityArchivePrivate;
    if (WriteOrder == 0) WriteOrder = ReserveChunkWrite(Coordinate);
    TMap<FWorldChunkCoordinate, TArray<uint8>> Payloads;
    TArray<uint8>& Payload = Payloads.Add(Coordinate);
    FString Error;
    if (!SerializeChunk(Objects, Payload, Error))
        return MakeWriteResult(Path, ESafeFileIOStatus::SerializeFailed, Error);
    TSet<FWorldChunkCoordinate> Sources;
    if (Objects.ContainsByPredicate([](const FWorldChunkObject& Object) { return Object.GravityField.bEnabled; }))
        Sources.Add(Coordinate);
    TMap<FWorldChunkCoordinate, uint64> Orders;
    Orders.Add(Coordinate, WriteOrder);
    const auto Status = CommitChunkRecords(Payloads, Sources, Orders, Error);
    return MakeWriteResult(Path, Status, Error, Status == ESafeFileIOStatus::Success ? Payload.Num() : 0);
}

FSafeFileWriteResult FEntityArchiveStore::SaveChunks(
    const TMap<FWorldChunkCoordinate, TArray<FWorldChunkObject>>& Chunks,
    const TMap<FWorldChunkCoordinate, uint64>& WriteOrders)
{
    using namespace EntityArchivePrivate;
    if (Chunks.IsEmpty() || Chunks.Num() != WriteOrders.Num())
    {
        return MakeWriteResult(Path, ESafeFileIOStatus::SerializeFailed,
            TEXT("A .dat chunk batch requires matching non-empty payload/order maps"));
    }
    if (Chunks.Num() > MaxChunks)
    {
        return MakeWriteResult(Path, ESafeFileIOStatus::SerializeFailed,
            TEXT("A .dat chunk batch exceeds the configured chunk-count safety limit"));
    }

    TMap<FWorldChunkCoordinate, TArray<uint8>> Payloads;
    TSet<FWorldChunkCoordinate> Sources;
    int64 TotalPayloadBytes = 0;
    for (const TPair<FWorldChunkCoordinate, TArray<FWorldChunkObject>>& Pair : Chunks)
    {
        if (!WriteOrders.Contains(Pair.Key))
        {
            return MakeWriteResult(Path, ESafeFileIOStatus::SerializeFailed,
                TEXT("A .dat chunk batch is missing a reserved write order"));
        }
        TArray<uint8> Bytes;
        FString Error;
        if (!SerializeChunk(Pair.Value, Bytes, Error))
        {
            return MakeWriteResult(Path, ESafeFileIOStatus::SerializeFailed, Error);
        }
        // Check before addition. Besides protecting the result byte count, this prevents a
        // maliciously large batch from wrapping and bypassing the archive cap before commit.
        if (TotalPayloadBytes > MaxArchiveBytes - static_cast<int64>(Bytes.Num()))
        {
            return MakeWriteResult(Path, ESafeFileIOStatus::SerializeFailed,
                TEXT("A .dat chunk batch exceeds the archive-size safety limit"));
        }
        TotalPayloadBytes += static_cast<int64>(Bytes.Num());
        Payloads.Add(Pair.Key, MoveTemp(Bytes));
        for (const auto& Object : Pair.Value)
            if (Object.GravityField.bEnabled) { Sources.Add(Pair.Key); break; }
    }

    FString Error;
    const auto Status = CommitChunkRecords(Payloads, Sources, WriteOrders, Error);
    return MakeWriteResult(Path, Status, Error, Status == ESafeFileIOStatus::Success ? TotalPayloadBytes : 0);
}

bool FEntityArchiveStore::LoadRuntimeState(
    FWorldRuntimeState& OutState,
    bool& bOutMissing,
    FString& OutError) const
{
    using namespace EntityArchivePrivate;
    OutState = FWorldRuntimeState();
    bOutMissing = false;
    OutError.Reset();
    TArray<uint8> Bytes;
    {
        FReadScopeLock Lock(DirectoryLock);
        if (RuntimeStateRecord.Size == 0)
        {
            bOutMissing = true;
            return true;
        }
        if (!ReadRecordPayload(Path, RuntimeStateRecord, MaxStatePayloadBytes, Bytes, OutError)) return false;
    }
    return DeserializeState(Bytes, OutState, OutError);
}

uint64 FEntityArchiveStore::ReserveChunkWrite(const FWorldChunkCoordinate& Coordinate)
{
    FScopeLock Lock(&OrderMutex);
    const uint64 Order = ++NextWriteOrder;
    LatestChunkWriteOrders.FindOrAdd(Coordinate) = Order;
    return Order;
}

uint64 FEntityArchiveStore::ReserveRuntimeStateWrite()
{
    FScopeLock Lock(&OrderMutex);
    const uint64 Order = ++NextWriteOrder;
    LatestRuntimeStateWriteOrder = Order;
    return Order;
}

FSafeFileWriteResult FEntityArchiveStore::SaveRuntimeState(
    const FWorldRuntimeState& State,
    uint64 WriteOrder)
{
    using namespace EntityArchivePrivate;
    if (WriteOrder == 0) WriteOrder = ReserveRuntimeStateWrite();
    TArray<uint8> Bytes;
    FString Error;
    if (!SerializeState(State, Bytes, Error))
        return MakeWriteResult(Path, ESafeFileIOStatus::SerializeFailed, Error);
    if (!CommitRuntimeState(Bytes, WriteOrder, Error))
        return MakeWriteResult(Path, ESafeFileIOStatus::CommitFailed, Error);
    return MakeWriteResult(Path, ESafeFileIOStatus::Success, FString(), Bytes.Num());
}

bool FEntityArchiveStore::CommitRuntimeState(
    const TArray<uint8>& Payload,
    uint64 WriteOrder,
    FString& OutError)
{
    using namespace EntityArchivePrivate;
    if (Payload.IsEmpty() || Payload.Num() > MaxStatePayloadBytes || WriteOrder == 0)
    {
        OutError = TEXT("A .dat runtime-state commit has an invalid payload or write order");
        return false;
    }

    FScopeLock Commit(&CommitMutex);
    {
        FScopeLock Order(&OrderMutex);
        if (LatestRuntimeStateWriteOrder != WriteOrder) return true;
    }
    IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
    const int64 AppendOffset = PlatformFile.FileSize(*Path);
    if (AppendOffset < HeaderBytes || AppendOffset > MaxArchiveBytes
        || Payload.Num() > MaxArchiveBytes - AppendOffset)
    {
        OutError = TEXT("The .dat append offset or resulting file size is invalid");
        return false;
    }

    FRecord NewRecord;
    NewRecord.Offset = static_cast<uint64>(AppendOffset);
    NewRecord.Size = static_cast<uint64>(Payload.Num());
    NewRecord.Crc = FCrc::MemCrc32(Payload.GetData(), Payload.Num());

    // Skip redundant disk I/O when runtime state is byte-for-byte identical to the committed record.
    if (RuntimeStateRecord.Size == NewRecord.Size && RuntimeStateRecord.Crc == NewRecord.Crc
        && RecordMatchesPayload(Path, RuntimeStateRecord, Payload))
    {
        return true;
    }

    const uint64 NextGen = Generation + 1;
    const uint64 LiveBytes = ComputeLiveArchiveBytes(NewRecord, ChunkRecords);
    if (static_cast<uint64>(AppendOffset) > LiveBytes * 2 + CompactionSlackBytes)
    {
        FRecord CompactedState;
        TMap<FWorldChunkCoordinate, FRecord> CompactedChunks;
        if (WriteCompactedArchive(Path, RuntimeStateRecord, ChunkRecords, &Payload, nullptr, nullptr,
                NextGen, CompactedState, CompactedChunks, OutError))
        {
            FWriteScopeLock Publish(DirectoryLock);
            if (!PromoteCompactedArchive(Path, OutError)) return false;
            RuntimeStateRecord = CompactedState;
            ChunkRecords = MoveTemp(CompactedChunks);
            Generation = NextGen;
            return true;
        }
        // Fall through to standard append commit if compaction failed unexpectedly.
        OutError.Reset();
    }

    TArray<uint8> Directory;
    if (!SerializeDirectory(NewRecord, ChunkRecords, Directory, OutError)) return false;

    const TArray<const TArray<uint8>*> PayloadsToAppend = { &Payload };
    if (!AppendArchiveCommit(Path, AppendOffset, PayloadsToAppend, Directory, NextGen, OutError))
    {
        return false;
    }

    FWriteScopeLock Publish(DirectoryLock);
    RuntimeStateRecord = NewRecord;
    Generation = NextGen;
    return true;
}

ESafeFileIOStatus FEntityArchiveStore::CommitChunkRecords(
    const TMap<FWorldChunkCoordinate, TArray<uint8>>& Payloads,
    const TSet<FWorldChunkCoordinate>& Sources,
    const TMap<FWorldChunkCoordinate, uint64>& WriteOrders,
    FString& OutError)
{
    using namespace EntityArchivePrivate;
    if (Payloads.IsEmpty() || Payloads.Num() != WriteOrders.Num())
    {
        OutError = TEXT("A .dat batch commit requires matching payload and order maps");
        return ESafeFileIOStatus::CommitFailed;
    }

    FScopeLock Commit(&CommitMutex);
    {
        FScopeLock Orders(&OrderMutex);
        for (const TPair<FWorldChunkCoordinate, TArray<uint8>>& Pair : Payloads)
        {
            const uint64* Order = WriteOrders.Find(Pair.Key);
            if (!Order || *Order == 0 || Pair.Value.IsEmpty()
                || Pair.Value.Num() > MaxChunkPayloadBytes)
            {
                OutError = TEXT("A .dat batch contains an invalid payload or write order");
                return ESafeFileIOStatus::CommitFailed;
            }
            if (LatestChunkWriteOrders.FindRef(Pair.Key) != *Order)
            {
                // A crossing is indivisible. The caller must retain all rows until
                // a fresh batch can commit them under a single footer.
                OutError = TEXT("A newer reservation superseded this .dat chunk batch");
                return ESafeFileIOStatus::Superseded;
            }
        }
    }

    IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
    const int64 AppendOffset = PlatformFile.FileSize(*Path);
    if (AppendOffset < HeaderBytes || AppendOffset > MaxArchiveBytes)
    {
        OutError = TEXT("The .dat batch append offset is invalid");
        return ESafeFileIOStatus::CommitFailed;
    }

    TArray<FWorldChunkCoordinate> Coordinates;
    Payloads.GetKeys(Coordinates);
    Coordinates.Sort(CoordinateLess);

    TMap<FWorldChunkCoordinate, FRecord> CandidateChunks;
    TArray<const TArray<uint8>*> PayloadsToAppend;
    PayloadsToAppend.Reserve(Coordinates.Num());
    int64 Cursor = AppendOffset;
    // Most autosaves contain unchanged cells. Copy the directory only after the first changed row.
    bool bAnyChunkChanged = false;
    for (const FWorldChunkCoordinate& Coordinate : Coordinates)
    {
        const TArray<uint8>& Payload = Payloads.FindChecked(Coordinate);
        const uint32 PayloadCrc = FCrc::MemCrc32(Payload.GetData(), Payload.Num());
        const bool bHasGravity = Sources.Contains(Coordinate);
        if (const FRecord* Existing = ChunkRecords.Find(Coordinate))
        {
            if (Existing->Size == static_cast<uint64>(Payload.Num())
                && Existing->Crc == PayloadCrc
                && Existing->bContainsGravitySource == bHasGravity && RecordMatchesPayload(Path, *Existing, Payload))
            {
                continue;
            }
        }
        if (!bAnyChunkChanged)
        {
            CandidateChunks = ChunkRecords;
            bAnyChunkChanged = true;
        }
        if (Cursor > MaxArchiveBytes - Payload.Num())
        {
            OutError = TEXT("The .dat batch payloads exceed the archive safety limit");
            return ESafeFileIOStatus::CommitFailed;
        }
        FRecord Record;
        Record.Offset = static_cast<uint64>(Cursor);
        Record.Size = static_cast<uint64>(Payload.Num());
        Record.Crc = PayloadCrc;
        Record.bContainsGravitySource = bHasGravity;
        CandidateChunks.Add(Coordinate, Record);
        PayloadsToAppend.Add(&Payload);
        Cursor += Payload.Num();
    }
    if (!bAnyChunkChanged)
    {
        return ESafeFileIOStatus::Success;
    }

    const uint64 NextGen = Generation + 1;
    const uint64 LiveBytes = ComputeLiveArchiveBytes(RuntimeStateRecord, CandidateChunks);
    FRecord CompactedState;
    bool bCompacted = false;
    if (static_cast<uint64>(AppendOffset) > LiveBytes * 2 + CompactionSlackBytes)
    {
        TMap<FWorldChunkCoordinate, FRecord> CompactedChunks;
        if (WriteCompactedArchive(Path, RuntimeStateRecord, ChunkRecords, nullptr, &Payloads, &Sources,
                NextGen, CompactedState, CompactedChunks, OutError))
        {
            CandidateChunks = MoveTemp(CompactedChunks);
            bCompacted = true;
        }
        OutError.Reset();
    }
    if (!bCompacted)
    {
        TArray<uint8> Directory;
        if (!SerializeDirectory(RuntimeStateRecord, CandidateChunks, Directory, OutError)
            || !AppendArchiveCommit(Path, AppendOffset, PayloadsToAppend, Directory, NextGen, OutError))
            return ESafeFileIOStatus::CommitFailed;
    }

    FWriteScopeLock Publish(DirectoryLock);
    if (bCompacted)
    {
        if (!PromoteCompactedArchive(Path, OutError)) return ESafeFileIOStatus::CommitFailed;
        RuntimeStateRecord = CompactedState;
    }
    ChunkRecords = MoveTemp(CandidateChunks);
    for (const auto& Coordinate : Coordinates)
    {
        if (Sources.Contains(Coordinate)) GravitySourceChunks.Add(Coordinate);
        else GravitySourceChunks.Remove(Coordinate);
    }
    Generation = NextGen;
    return ESafeFileIOStatus::Success;
}

void FEntityArchiveStore::GetGravitySourceChunks(TArray<FWorldChunkCoordinate>& OutCoordinates) const
{
    FReadScopeLock Lock(DirectoryLock);
    OutCoordinates = GravitySourceChunks.Array();
}
