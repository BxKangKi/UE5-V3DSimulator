// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#if WITH_DEV_AUTOMATION_TESTS
#include "Async/Async.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "System/EntityArchive.h"
#include "System/SafeFileIO.h"
#include "Setting/GameSettings.h"
#include "UI/SettingsMenuWidget.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DJsonNoBackupTest,
    "V3DSimulator.Settings.NoJsonBackups",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FV3DJsonNoBackupTest::RunTest(const FString&)
{
    const FString Root = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Automation"), FGuid::NewGuid().ToString());
    ON_SCOPE_EXIT { IFileManager::Get().DeleteDirectory(*Root, false, true); };
    const FString Path = FPaths::Combine(Root, TEXT("settings.json"));
    TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
    for (int32 Revision = 0; Revision < 3; ++Revision)
    {
        Json->SetNumberField(TEXT("MaxRenderDistanceMeters"), 1024 << Revision);
        TestTrue(TEXT("Save JSON"), FSafeFileIO::SaveJsonBlocking(Json, Path).IsSuccess());
        TestFalse(TEXT("No persistent backup"), IFileManager::Get().FileExists(*(Path + TEXT(".bak"))));
    }
    const FSafeJsonLoadResult Loaded = FSafeFileIO::LoadJsonBlocking(Path);
    if (TestTrue(TEXT("Latest primary can be read"), Loaded.IsSuccess()))
        TestEqual(TEXT("Last revision is retained"), Loaded.JsonObject->GetNumberField(TEXT("MaxRenderDistanceMeters")), 4096.0);
    Json->SetNumberField(TEXT("MaxRenderDistanceMeters"), 1024);
    TestTrue(TEXT("Create-if-missing accepts existing file"), FSafeFileIO::CreateJsonIfMissingBlocking(Json, Path).IsSuccess());
    const FSafeJsonLoadResult Unchanged = FSafeFileIO::LoadJsonBlocking(Path);
    if (TestTrue(TEXT("Author document still reads"), Unchanged.IsSuccess()))
        TestEqual(TEXT("Template creation does not replace author JSON"), Unchanged.JsonObject->GetNumberField(TEXT("MaxRenderDistanceMeters")), 4096.0);
    TArray<FString> Files;
    IFileManager::Get().FindFiles(Files, *FPaths::Combine(Root, TEXT("*")), true, false);
    TestEqual(TEXT("Successful saves leave only the primary file"), Files.Num(), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DCurrentDataFolderTest,
    "V3DSimulator.Streaming.CurrentDataFolder",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FV3DCurrentDataFolderTest::RunTest(const FString&)
{
    const FString Root = FSafeFileIO::NormalizeFilePath(FPaths::Combine(
        FPaths::ProjectSavedDir(), TEXT("Automation"), FGuid::NewGuid().ToString()));
    ON_SCOPE_EXIT { IFileManager::Get().DeleteDirectory(*Root, false, true); };
    const FString WorldRoot = FPaths::Combine(Root, TEXT("Worlds"), TEXT("TestWorld"));
    const FString NewPath = FPaths::Combine(Root, TEXT("Data"), TEXT("TestWorld.dat"));
    const FString LegacyPath = FPaths::Combine(Root, TEXT("Worlds"), TEXT("Data"), TEXT("TestWorld.dat"));
    TestEqual(TEXT("Data is a sibling of Worlds"), FEntityArchiveStore::MakeArchivePath(WorldRoot), NewPath);
    FString Error;
    auto Store = FEntityArchiveStore::Open(WorldRoot, true, Error);
    if (!TestTrue(TEXT("Create archive fixture"), Store.IsValid())) return false;
    FWorldRuntimeState State;
    State.WorldTime = 123.0f;
    TestTrue(TEXT("Commit fixture state"), Store->SaveRuntimeState(State).IsSuccess());
    const uint64 Generation = Store->GetGeneration();
    Store.Reset();
    IFileManager::Get().MakeDirectory(*FPaths::GetPath(LegacyPath), true);
    if (!TestTrue(TEXT("Seed legacy layout"), FPlatformFileManager::Get().GetPlatformFile().MoveFile(*LegacyPath, *NewPath))) return false;
    Store = FEntityArchiveStore::Open(WorldRoot, false, Error);
    TestFalse(TEXT("Old directory is not read or moved"), Store.IsValid());
    TestTrue(TEXT("Unrelated file is preserved"), IFileManager::Get().FileExists(*LegacyPath));
    TestFalse(TEXT("Read-only open does not create a current archive"), IFileManager::Get().FileExists(*NewPath));
    TestTrue(TEXT("Place fixture at its current location"), FPlatformFileManager::Get().GetPlatformFile().MoveFile(*NewPath, *LegacyPath));
    Store = FEntityArchiveStore::Open(WorldRoot, false, Error);
    if (TestTrue(TEXT("Current location reads"), Store.IsValid()))
        TestEqual(TEXT("Committed state is preserved"), Store->GetGeneration(), Generation);
    Store.Reset();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DEntityArchiveCompactionTest,
    "V3DSimulator.Streaming.EntityCompactionAndReopen",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FV3DEntityArchiveCompactionTest::RunTest(const FString&)
{
    const FString Root = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Automation"), FGuid::NewGuid().ToString());
    ON_SCOPE_EXIT { IFileManager::Get().DeleteDirectory(*Root, false, true); };
    const FString WorldRoot = FPaths::Combine(Root, TEXT("Worlds"), TEXT("Compaction"));
    FString Error;
    auto Store = FEntityArchiveStore::Open(WorldRoot, true, Error);
    if (!TestTrue(TEXT("Create save"), Store.IsValid())) return false;

    FWorldRuntimeState State;
    State.WorldTime = 123.0f;
    if (!TestTrue(TEXT("Save initial state"), Store->SaveRuntimeState(State).IsSuccess())) return false;
    const FWorldChunkCoordinate Cell{1, 2, 3};
    FWorldChunkObject Object;
    Object.ModelUUID = FGuid::NewGuid();
    Object.EntityUUID = FGuid::NewGuid();
    TArray<FWorldChunkObject> Rows{Object};
    if (!TestTrue(TEXT("Save initial cell"), Store->SaveChunk(Cell, Rows).IsSuccess())) return false;
    const uint64 Before = Store->GetGeneration();
    TestTrue(TEXT("Unchanged save succeeds"), Store->SaveChunk(Cell, Rows).IsSuccess());
    TestEqual(TEXT("Unchanged save does not append a generation"), Store->GetGeneration(), Before);

    const FWorldChunkCoordinate OtherCell{4, 5, 6};
    TMap<FWorldChunkCoordinate, TArray<FWorldChunkObject>> Batch;
    Batch.Add(Cell, Rows);
    Batch.Add(OtherCell, Rows);
    TMap<FWorldChunkCoordinate, uint64> Orders;
    Orders.Add(Cell, Store->ReserveChunkWrite(Cell));
    Orders.Add(OtherCell, Store->ReserveChunkWrite(OtherCell));
    Store->ReserveChunkWrite(Cell);
    TestTrue(TEXT("One obsolete row rejects the entire atomic batch"),
        Store->SaveChunks(Batch, Orders).Status == ESafeFileIOStatus::Superseded);
    TestFalse(TEXT("Unwritten row is not acknowledged or published"), Store->ContainsChunk(OtherCell));

    // An interrupted large append leaves enough unreferenced tail to trigger compaction.
    TArray<uint8> Tail;
    Tail.SetNumZeroed(768 * 1024);
    if (!TestTrue(TEXT("Seed interrupted append"), FFileHelper::SaveArrayToFile(
        Tail, *Store->GetPath(), &IFileManager::Get(), FILEWRITE_Append))) return false;
    auto Reader = Async(EAsyncExecution::ThreadPool, [Store, Cell, Id = Object.EntityUUID]()
    {
        for (int32 Iteration = 0; Iteration < 96; ++Iteration)
        {
            TArray<FWorldChunkObject> Result;
            FString ReadError;
            if (!Store->LoadChunk(Cell, Result, ReadError) || Result.Num() != 1 || Result[0].EntityUUID != Id)
                return false;
        }
        return true;
    });
    Rows[0].GravityField.bEnabled = true;
    TestTrue(TEXT("Compacted gravity-bearing chunk committed"), Store->SaveChunk(Cell, Rows).IsSuccess());
    TestTrue(TEXT("Readers retain a consistent directory/file pair"), Reader.Get());
    TestTrue(TEXT("Compaction discarded the uncommitted tail"), IFileManager::Get().FileSize(*Store->GetPath()) < Tail.Num());
    TArray<FWorldChunkCoordinate> Gravity;
    Store->GetGravitySourceChunks(Gravity);
    TestTrue(TEXT("Gravity index updated before reopening"), Gravity.Contains(Cell));

    const uint64 FinalOrder = Store->ReserveRuntimeStateWrite();
    Store->FinishSession([FinalOrder](FEntityArchiveStore& FinalStore)
    {
        FWorldRuntimeState LastState;
        LastState.WorldTime = 456.0f;
        FinalStore.SaveRuntimeState(LastState, FinalOrder);
    });
    auto Reopened = FEntityArchiveStore::Open(WorldRoot, false, Error);
    if (!TestTrue(TEXT("Immediate reopen succeeds"), Reopened.IsValid())) return false;
    bool bMissing = true;
    if (TestTrue(TEXT("Reopened state available"), Reopened->LoadRuntimeState(State, bMissing, Error)))
    {
        TestFalse(TEXT("Final state exists"), bMissing);
        TestEqual(TEXT("Reopen observes the previous session's final checkpoint"), State.WorldTime, 456.0f);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FV3DShadowDistancePersistenceTest,
    "V3DSimulator.Settings.ShadowDistancePersistence",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FV3DShadowDistancePersistenceTest::RunTest(const FString&)
{
    UGameSettings* Settings = NewObject<UGameSettings>();
    const TSharedRef<FJsonObject> OldSettings = MakeShared<FJsonObject>();
    TestTrue(TEXT("Older settings remain readable"), Settings->Deserialization(OldSettings));
    TestEqual(TEXT("Missing field gets extended default"), Settings->ShadowDistanceMeters, 2048);
    Settings->ShadowDistanceMeters = 4096;
    UGameSettings* Restored = NewObject<UGameSettings>();
    TestTrue(TEXT("Shadow setting round trips"), Restored->Deserialization(Settings->Serialization()));
    TestEqual(TEXT("Shadow distance restored"), Restored->ShadowDistanceMeters, 4096);
    Settings->SetKeyMappingOverride(TEXT("Chat"), EKeys::Y);
    Settings->bEditorDarkMode = true;
    UGameSettings* RestoredControls = NewObject<UGameSettings>();
    TestTrue(TEXT("Controls & editor settings round trip"), RestoredControls->Deserialization(Settings->Serialization()));
    TestEqual(TEXT("Custom chat key restored"), RestoredControls->GetKeyMappingOverride(TEXT("Chat")), EKeys::Y);
    TestTrue(TEXT("Editor dark mode restored"), RestoredControls->bEditorDarkMode);
    Restored->MaxRenderDistanceMeters = 1024;
    TestEqual(TEXT("Effective distance does not exceed geometry coverage"), Restored->GetEffectiveShadowDistanceCentimeters(), 102400.0f);
    for (int32 Q = 0; Q < 4; ++Q)
    {
        Restored->ApplyQualityProfile(static_cast<EQualitySettings>(Q));
        TestEqual(TEXT("Shadow range follows selected preset"), Restored->GetClampedShadowDistanceMeters(), 512 << Q);
        TestEqual(TEXT("Profile still matches after round trip"), Restored->GetQualityProfileIndex(), Q);
    }
    const USettingsMenuWidget* Widget = GetDefault<USettingsMenuWidget>();
    TestTrue(TEXT("Setting appears in generated UI"), Widget->GetSettingFieldList().Contains(ESettingsField::ShadowDistanceMeters));
    const TArray<FText> Options = Widget->GetSettingOptionTexts(ESettingsField::ShadowDistanceMeters);
    if (TestEqual(TEXT("All distance choices available"), Options.Num(), 32))
    {
        TestEqual(TEXT("Minimum option"), Options[0].ToString(), FString(TEXT("256 m")));
        TestEqual(TEXT("Maximum option"), Options.Last().ToString(), FString(TEXT("8192 m")));
    }
    return true;
}
#endif
