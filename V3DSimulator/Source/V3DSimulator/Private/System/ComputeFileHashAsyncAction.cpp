// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Copyright © 2026 Epic Games, Inc. All rights reserved.

/**
 * @file ComputeFileHashAsyncAction.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "System/ComputeFileHashAsyncAction.h"
#include "HAL/PlatformFileManager.h"
#include "Engine/World.h"
#include "Misc/SecureHash.h"
#include "System/SafeFileIO.h"

UComputeFileHashAsyncAction *UComputeFileHashAsyncAction::ComputeFileHashAsync(UObject *WorldContextObject, const FString &FilePath)
{
    if (!ensureMsgf(IsInGameThread(),
        TEXT("UComputeFileHashAsyncAction::ComputeFileHashAsync must create its UObject on the game thread")))
    {
        return nullptr;
    }

    UComputeFileHashAsyncAction *Action = NewObject<UComputeFileHashAsyncAction>();
    Action->WorldContextObject = WorldContextObject;
    Action->TargetFilePath = FilePath;
    return Action;
}

void UComputeFileHashAsyncAction::Activate()
{
    if (!ensureMsgf(IsInGameThread(), TEXT("UComputeFileHashAsyncAction::Activate must run on the game thread")))
    {
        return;
    }

    if (bActivated || bCompleted) return;
    bActivated = true;
    if (!WorldContextObject.IsValid())
    {
        Complete(TEXT("Invalid Context"));
        return;
    }
    RegisterWithGameInstance(WorldContextObject.Get());
    TWeakObjectPtr<UComputeFileHashAsyncAction> WeakThis(this);
    const TSharedRef<TAtomic<bool>, ESPMode::ThreadSafe> Cancellation =
        MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
    HashCancellation = Cancellation;

    // Only the path and a native cancellation token are used by the worker. In particular,
    // checking a UObject's weak validity from this thread would race with world/GC teardown.
    const bool bWorkerQueued = FSafeFileIO::RunTrackedWorker(
        [WeakThis, Cancellation, FilePath = MoveTemp(TargetFilePath)]()
    {
        const auto ShouldCancel = [&Cancellation]()
        {
            return Cancellation->Load() || FSafeFileIO::IsShuttingDown();
        };
        const auto Compute = [&FilePath, &ShouldCancel]() -> FString
        {
            if (ShouldCancel()) return FString();
            IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
            TUniquePtr<IFileHandle> FileHandle(PlatformFile.OpenRead(*FilePath));
            if (!FileHandle.IsValid()) return TEXT("File Not Found");

            const int64 TotalSize = FileHandle->Size();
            if (TotalSize < 0) return TEXT("Read Error");

            // Allocate after checking the size, and retain at most 256 KiB regardless of file
            // size. Empty/small files no longer reserve a full buffer. RAII closes the handle
            // and frees these bytes BEFORE the game-thread completion is queued.
            constexpr int32 BufferSize = 256 * 1024;
            TArray<uint8> Buffer;
            Buffer.SetNumUninitialized(static_cast<int32>(FMath::Min<int64>(BufferSize, TotalSize)));
            FSHA1 Sha;
            int64 ReadBytes = 0;
            while (ReadBytes < TotalSize)
            {
                // Shutdown must not wait for a multi-gigabyte hash to finish. Check between
                // bounded reads; an already-blocked operating-system read cannot be cancelled.
                if (ShouldCancel()) return FString();
                const int32 ToRead = static_cast<int32>(
                    FMath::Min<int64>(BufferSize, TotalSize - ReadBytes));
                if (!FileHandle->Read(Buffer.GetData(), ToRead)) return TEXT("Read Error");
                Sha.Update(Buffer.GetData(), ToRead);
                ReadBytes += ToRead;
            }
            if (ShouldCancel()) return FString();
            Sha.Final();
            uint8 Hash[20];
            Sha.GetHash(Hash);
            return BytesToHex(Hash, UE_ARRAY_COUNT(Hash));
        };

        FString Result = Compute();
        // Accepted work always reaches terminal cleanup, even if shutdown begins while it is
        // queued. The callback only drops ownership in that case; it never broadcasts or starts
        // new rendering/UObject work during the module's drain.
        FSafeFileIO::DispatchTrackedGameThread(
            [WeakThis, Cancellation, Result = MoveTemp(Result)]()
        {
            if (UComputeFileHashAsyncAction* Self = WeakThis.Get())
            {
                UObject* Context = Self->WorldContextObject.Get();
                UWorld* World = Context ? Context->GetWorld() : nullptr;
                const bool bPublishResult = !Cancellation->Load() && !FSafeFileIO::IsShuttingDown()
                    && IsValid(Context) && (!World || !World->bIsTearingDown);
                Self->Complete(Result, bPublishResult);
            }
        }, true);
    }, true);

    if (!bWorkerQueued)
    {
        // Activate runs on the game thread, so an unscheduled action can be released immediately.
        Complete(TEXT("Hash Unavailable"));
    }
}

void UComputeFileHashAsyncAction::Complete(const FString& Result, const bool bPublishResult)
{
    if (bCompleted) return;
    // Latch before broadcasting: a Blueprint callback may call Activate again.
    bCompleted = true;
    if (HashCancellation.IsValid()) HashCancellation->Store(true);
    HashCancellation.Reset();
    if (bPublishResult) OnCompleted.Broadcast(Result);
    OnCompleted.Clear();
    WorldContextObject.Reset();
    SetReadyToDestroy();
}

void UComputeFileHashAsyncAction::BeginDestroy()
{
    // The token has an independent lifetime: the worker can observe cancellation after this
    // UObject has been collected without dereferencing the object or its weak context.
    if (HashCancellation.IsValid()) HashCancellation->Store(true);
    HashCancellation.Reset();
    Super::BeginDestroy();
}
