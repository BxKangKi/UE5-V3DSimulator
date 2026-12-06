// Copyright © 2026 BxKangKi. Licensed under the MIT License.

/**
 * @file SimulatorCommandSubsystem.cpp
 * Role: Defines this source unit's responsibility within V3DSimulator.
 * Key responsibilities: Implements the behavior exposed by this source unit's public API.
 * UObject and Actor access stays on the game thread; worker tasks receive detached native data only.
 */

#include "System/SimulatorCommandSubsystem.h"

#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "HAL/PlatformTime.h"
#include "Misc/DefaultValueHelper.h"
#include "Misc/Parse.h"
#include "System/GameManagerSubSystem.h"
#include "System/SimulationScriptSubsystem.h"
#include "System/SimulationCommandObject.h"
#include "System/WorldObjectStreamingSubsystem.h"
#include "Model/WorldSceneStreamingSubsystem.h"
#include "TimerManager.h"
#include "Character/CharacterController.h"
#include "Character/CharacterComponent.h"
#include "Weather/WeatherSubsystem.h"
#include "World/WorldData.h"
#include "Character/PlayerCharacterController.h"
#include "EngineUtils.h"
#include "Model/DynamicActor.h"
#include "Vehicle/VehiclePawn.h"
#include "Script/V3DScriptSubsystem.h"

namespace
{
    bool IsCommandName(const FString& Value, const TCHAR* Expected)
    {
        return Value.Equals(Expected, ESearchCase::IgnoreCase);
    }
}

void USimulatorCommandSubsystem::Deinitialize()
{
    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(PendingTeleportTimer);
    }
    ClearTeleportStreamingFocus();
    PendingTeleport = FPendingTeleportRequest();
    Super::Deinitialize();
}

bool USimulatorCommandSubsystem::ExecuteCommand(
    APlayerController* RequestingController,
    const FString& CommandLine,
    FString& OutMessage)
{
    OutMessage.Reset();

    if (!IsValid(RequestingController) || RequestingController->GetGameInstance() != GetGameInstance())
    {
        OutMessage = TEXT("Command rejected: invalid player controller.");
        return false;
    }

    if (CommandLine.Len() > 1024)
    {
        OutMessage = TEXT("Command rejected: line exceeds 1024 characters.");
        return true;
    }
    TArray<FString> Tokens;
    Tokenize(CommandLine, Tokens);
    if (Tokens.IsEmpty())
    {
        return false;
    }

    FString Command = Tokens[0];
    Command.RemoveFromStart(TEXT("/"));
    Tokens.RemoveAt(0, 1, EAllowShrinking::No);

    if (IsCommandName(Command, TEXT("help")))
    {
        ExecuteHelp(RequestingController, Tokens, OutMessage);
        return true;
    }

    if (IsCommandName(Command, TEXT("msg")))
    {
        ExecuteMsg(RequestingController, CommandLine, OutMessage);
        return true;
    }

    if (!USimulationScriptSubsystem::CanRequest(RequestingController))
    {
        OutMessage = TEXT("Command rejected: authority/cheats permission is missing.");
        return true;
    }

    if (IsCommandName(Command, TEXT("sim")))
    {
        UWorld* CmdWorld = RequestingController->GetWorld();
        auto* Scripts = CmdWorld ? CmdWorld->GetSubsystem<USimulationScriptSubsystem>() : nullptr;
        if (!Scripts) { OutMessage = TEXT("Simulation scripts are unavailable."); return true; }
        if (Tokens.Num() == 1 && IsCommandName(Tokens[0], TEXT("list")))
        {
            TArray<FString> Names;
            for (FName Name : Scripts->GetCommandNames())
                if (auto* Object = Scripts->GetCommandObject(Name); Object && Object->GetDefinition().bAllowChat) Names.Add(Name.ToString());
            OutMessage = Names.IsEmpty() ? TEXT("No simulation commands defined. Use /function list for Lua 5.5 commands in scripts/*.lua.") : FString::Join(Names, TEXT(", "));
        }
        else if (Tokens.Num() == 2 && IsCommandName(Tokens[0], TEXT("run"))) Scripts->ExecuteNamed(RequestingController, FName(*Tokens[1]), OutMessage);
        else OutMessage = TEXT("Usage: /sim list | /sim run <name>");
        return true;
    }
    if (IsCommandName(Command, TEXT("weather")))
    {
        ExecuteWeather(RequestingController, Tokens, OutMessage);
        return true;
    }
    if (IsCommandName(Command, TEXT("time")))
    {
        ExecuteTime(RequestingController, Tokens, OutMessage);
        return true;
    }
    if (IsCommandName(Command, TEXT("tp")))
    {
        ExecuteTeleport(RequestingController, Tokens, OutMessage);
        return true;
    }
    if (IsCommandName(Command, TEXT("gamerule")))
    {
        ExecuteGameRule(RequestingController, Tokens, OutMessage);
        return true;
    }
    if (IsCommandName(Command, TEXT("function")))
    {
        ExecuteFunction(RequestingController, Tokens, OutMessage);
        return true;
    }
    if (IsCommandName(Command, TEXT("kill")))
    {
        ExecuteKill(RequestingController, Tokens, OutMessage);
        return true;
    }

    return false;
}

bool USimulatorCommandSubsystem::IsSimulatorCommand(const TCHAR* CommandLine)
{
    if (!CommandLine)
    {
        return false;
    }

    const TCHAR* Cursor = CommandLine;
    FString Name = FParse::Token(Cursor, false);
    Name.RemoveFromStart(TEXT("/"));
    return IsCommandName(Name, TEXT("help")) ||
        IsCommandName(Name, TEXT("weather")) ||
        IsCommandName(Name, TEXT("time")) ||
        IsCommandName(Name, TEXT("tp")) ||
        IsCommandName(Name, TEXT("gamerule")) ||
        IsCommandName(Name, TEXT("sim")) ||
        IsCommandName(Name, TEXT("msg")) ||
        IsCommandName(Name, TEXT("function")) ||
        IsCommandName(Name, TEXT("kill"));
}

bool USimulatorCommandSubsystem::ExecuteHelp(
    APlayerController* Controller,
    const TArray<FString>& Args,
    FString& OutMessage) const
{
    UWorld* World = IsValid(Controller) ? Controller->GetWorld() : nullptr;

    auto CollectCustomSimNames = [World]() -> TArray<FString>
    {
        TArray<FString> Names;
        if (World)
        {
            if (auto* Scripts = World->GetSubsystem<USimulationScriptSubsystem>())
            {
                for (FName Name : Scripts->GetCommandNames())
                {
                    if (auto* Object = Scripts->GetCommandObject(Name); Object && Object->GetDefinition().bAllowChat)
                    {
                        Names.Add(Name.ToString());
                    }
                }
            }
        }
        return Names;
    };

    auto CollectLuaFunctionNames = [World]() -> TArray<FString>
    {
        if (World)
        {
            if (UV3DScriptSubsystem* LuaSub = World->GetSubsystem<UV3DScriptSubsystem>())
            {
                return LuaSub->GetExposedLuaFunctionNames();
            }
        }
        return TArray<FString>();
    };

    if (!Args.IsEmpty())
    {
        FString Topic = Args[0].TrimStartAndEnd();
        Topic.RemoveFromStart(TEXT("/"));

        if (IsCommandName(Topic, TEXT("help")))
        {
            OutMessage =
                TEXT("/help [command]\n")
                TEXT("  Show the command list or detailed usage for a specific command.\n")
                TEXT("  Examples: /help  |  /help tp  |  /help weather");
            return true;
        }
        if (IsCommandName(Topic, TEXT("weather")))
        {
            OutMessage =
                TEXT("/weather <clear|rain|snow> [timer <seconds>|timer=<seconds>|<seconds>]\n")
                TEXT("  Change the active world weather preset and optional duration in seconds (>= 0).\n")
                TEXT("  If duration is omitted, the world's configured default range is used.\n")
                TEXT("  Examples: /weather rain  |  /weather snow timer 120  |  /weather clear 60");
            return true;
        }
        if (IsCommandName(Topic, TEXT("time")))
        {
            OutMessage =
                TEXT("/time <dt|sec|day> <value>\n")
                TEXT("  Adjust or set the active world time.\n")
                TEXT("  Modes: dt (add offset seconds), sec (set time-of-day in seconds), day (set day number).\n")
                TEXT("  Examples: /time sec 43200  |  /time dt 3600  |  /time day 2");
            return true;
        }
        if (IsCommandName(Topic, TEXT("tp")))
        {
            OutMessage =
                TEXT("/tp <x|~[offset]> <y|~[offset]> <z|~[offset]> [playerName]\n")
                TEXT("  Teleport yourself or a named player to world coordinates (cm).\n")
                TEXT("  Prefix a coordinate with ~ for a relative offset from the target's current position.\n")
                TEXT("  Examples: /tp 0 0 200  |  /tp ~ ~ ~500  |  /tp 1000 -500 120 Player1");
            return true;
        }
        if (IsCommandName(Topic, TEXT("gamerule")))
        {
            OutMessage =
                TEXT("/gamerule [list | creativeRagdoll [true|false]]\n")
                TEXT("  List, query, or modify world game rules (accepts true/false, 1/0, on/off, enable/disable).\n")
                TEXT("  Rules: creativeRagdoll - allow/disallow ragdoll physics in creative play.\n")
                TEXT("  Examples: /gamerule list  |  /gamerule creativeRagdoll  |  /gamerule creativeRagdoll false");
            return true;
        }
        if (IsCommandName(Topic, TEXT("sim")))
        {
            TArray<FString> Lines;
            Lines.Add(TEXT("/sim list | /sim run <name>"));
            Lines.Add(TEXT("  List or execute chat-enabled simulation script commands."));
            Lines.Add(TEXT("  Examples: /sim list  |  /sim run reset"));
            const TArray<FString> CustomNames = CollectCustomSimNames();
            if (!CustomNames.IsEmpty())
            {
                Lines.Add(TEXT("  Available: ") + FString::Join(CustomNames, TEXT(", ")));
            }
            OutMessage = FString::Join(Lines, TEXT("\n"));
            return true;
        }
        if (IsCommandName(Topic, TEXT("msg")))
        {
            OutMessage =
                TEXT("/msg <message>\n")
                TEXT("  Broadcast a chat message to all connected players.\n")
                TEXT("  Example: /msg Hello everyone!");
            return true;
        }
        if (IsCommandName(Topic, TEXT("function")))
        {
            TArray<FString> Lines;
            Lines.Add(TEXT("/function list | /function <name> [args...]"));
            Lines.Add(TEXT("  List or invoke Lua 5.5 functions exposed via expose(\"name\", fn) in scripts/*.lua."));
            Lines.Add(TEXT("  Examples: /function list  |  /function spawn_car 100 200"));
            const TArray<FString> LuaNames = CollectLuaFunctionNames();
            if (!LuaNames.IsEmpty())
            {
                Lines.Add(TEXT("  Exposed: ") + FString::Join(LuaNames, TEXT(", ")));
            }
            OutMessage = FString::Join(Lines, TEXT("\n"));
            return true;
        }
        if (IsCommandName(Topic, TEXT("kill")))
        {
            OutMessage =
                TEXT("/kill <actorName|@all>\n")
                TEXT("  Destroy matching dynamic actors and vehicles in the world, or @all to clear all of them.\n")
                TEXT("  Examples: /kill @all  |  /kill Sedan");
            return true;
        }

        OutMessage = FString::Printf(TEXT("Unknown command '%s'. Type /help to list available commands."), *Topic);
        return false;
    }

    TArray<FString> Lines;
    Lines.Add(TEXT("Available commands (type /help <command> for details & examples):"));
    Lines.Add(TEXT("  /help [command] - Show command list or detailed help for one command"));
    Lines.Add(TEXT("  /weather <clear|rain|snow> [timer <sec>] - Set weather preset and optional duration"));
    Lines.Add(TEXT("  /time <dt|sec|day> <value> - Adjust or set world time"));
    Lines.Add(TEXT("  /tp <x> <y> <z> [playerName] - Teleport to coordinates (~ for relative)"));
    Lines.Add(TEXT("  /gamerule [list|creativeRagdoll [true|false]] - Query or change game rules"));
    Lines.Add(TEXT("  /sim list | /sim run <name> - List or run script commands"));
    Lines.Add(TEXT("  /msg <message> - Broadcast a message to chat"));
    Lines.Add(TEXT("  /function list | /function <name> [args...] - List or run an exposed Lua function"));
    Lines.Add(TEXT("  /kill <actorName|@all> - Destroy matching dynamic actors and vehicles"));

    const TArray<FString> CustomNames = CollectCustomSimNames();
    if (!CustomNames.IsEmpty())
    {
        Lines.Add(TEXT("Custom /sim commands: ") + FString::Join(CustomNames, TEXT(", ")));
    }
    const TArray<FString> LuaNames = CollectLuaFunctionNames();
    if (!LuaNames.IsEmpty())
    {
        Lines.Add(TEXT("Exposed /function commands: ") + FString::Join(LuaNames, TEXT(", ")));
    }
    OutMessage = FString::Join(Lines, TEXT("\n"));
    return true;
}

bool USimulatorCommandSubsystem::ExecuteWeather(
    APlayerController* Controller,
    const TArray<FString>& Args,
    FString& OutMessage)
{
    if (Args.Num() < 1 || Args.Num() > 3)
    {
        OutMessage = TEXT("Usage: weather <clear|rain|snow> [timer <seconds>|timer=<seconds>|seconds]");
        return false;
    }

    const FString Preset = Args[0].ToLower();
    if (Preset != TEXT("clear") && Preset != TEXT("rain") && Preset != TEXT("snow"))
    {
        OutMessage = TEXT("Weather must be clear, rain, or snow.");
        return false;
    }

    // Keep the short positional form for convenience, while also accepting the explicit
    // `timer` form requested by level/chat command UX. Both reach the same subsystem API.
    double Duration = -1.0;
    if (Args.Num() >= 2)
    {
        FString DurationToken;
        if (Args[1].Equals(TEXT("timer"), ESearchCase::IgnoreCase))
        {
            if (Args.Num() != 3)
            {
                OutMessage = TEXT("Usage: weather <clear|rain|snow> timer <seconds>");
                return false;
            }
            DurationToken = Args[2];
        }
        else if (Args[1].StartsWith(TEXT("timer="), ESearchCase::IgnoreCase))
        {
            if (Args.Num() != 2)
            {
                OutMessage = TEXT("Use either timer=<seconds> or timer <seconds>, not both.");
                return false;
            }
            DurationToken = Args[1].RightChop(6);
        }
        else
        {
            if (Args.Num() != 2)
            {
                OutMessage = TEXT("Usage: weather <clear|rain|snow> [timer <seconds>|timer=<seconds>|seconds]");
                return false;
            }
            DurationToken = Args[1];
        }

        if (!ParseFiniteDouble(DurationToken, Duration) || Duration < 0.0)
        {
            OutMessage = TEXT("Weather duration must be a finite number >= 0 seconds.");
            return false;
        }
    }

    UGameInstance* GameInstance = Controller->GetGameInstance();
    UWeatherSubsystem* Weather = IsValid(GameInstance)
        ? GameInstance->GetSubsystem<UWeatherSubsystem>()
        : nullptr;
    if (!IsValid(Weather))
    {
        OutMessage = TEXT("Weather subsystem is unavailable.");
        return false;
    }

    // clear is still an enabled simulated state: the effect actor is unloaded immediately and the
    // duration controls when the weather timer expires (auto-assigned from level range if omitted).
    if (!Weather->ApplyWeather(Preset, 1.0f, true, static_cast<float>(Duration), true))
    {
        OutMessage = TEXT("Weather command failed.");
        return false;
    }

    const float ActiveDuration = Duration >= 0.0
        ? static_cast<float>(Duration)
        : Weather->GetRemainingWeatherDurationSeconds();
    OutMessage = FString::Printf(TEXT("Weather set to %s for %.2f seconds."), *Preset, ActiveDuration);
    return true;
}

bool USimulatorCommandSubsystem::ExecuteTime(
    APlayerController* Controller,
    const TArray<FString>& Args,
    FString& OutMessage)
{
    if (Args.Num() != 2)
    {
        OutMessage = TEXT("Usage: time <dt|sec|day> <value>");
        return false;
    }

    double Value = 0.0;
    if (!ParseFiniteDouble(Args[1], Value))
    {
        OutMessage = TEXT("Time value must be a finite number.");
        return false;
    }

    UGameManagerSubSystem* GameManager = UGameManagerSubSystem::GetSubSystem(Controller);
    if (!IsValid(GameManager) || !IsValid(GameManager->GetWorldData()))
    {
        OutMessage = TEXT("World time is unavailable.");
        return false;
    }

    const FString Mode = Args[0].ToLower();
    bool bSuccess = false;
    if (Mode == TEXT("dt"))
    {
        bSuccess = GameManager->AddWorldTimeSeconds(Value);
    }
    else if (Mode == TEXT("sec"))
    {
        bSuccess = GameManager->SetWorldTimeSeconds(Value);
    }
    else if (Mode == TEXT("day"))
    {
        bSuccess = GameManager->SetWorldDay(Value);
    }
    else
    {
        OutMessage = TEXT("Time mode must be dt, sec, or day.");
        return false;
    }

    if (!bSuccess)
    {
        OutMessage = TEXT("Time command was rejected by the active world.");
        return false;
    }

    OutMessage = FString::Printf(TEXT("Time %s applied: %.3f"), *Mode, Value);
    return true;
}

bool USimulatorCommandSubsystem::ExecuteTeleport(
    APlayerController* Controller,
    const TArray<FString>& Args,
    FString& OutMessage)
{
    if (Args.Num() < 3)
    {
        OutMessage = TEXT("Usage: tp <x|~[offset]> <y|~[offset]> <z|~[offset]> [playerName]");
        return false;
    }

    if (PendingTeleport.bActive)
    {
        OutMessage = TEXT("Teleport rejected: another destination is still being preloaded.");
        return false;
    }

    FString PlayerName;
    if (Args.Num() >= 4)
    {
        PlayerName = Args[3];
        for (int32 Index = 4; Index < Args.Num(); ++Index)
        {
            PlayerName += TEXT(" ");
            PlayerName += Args[Index];
        }
    }

    APlayerController* TargetController = ResolveTargetPlayer(Controller, PlayerName);
    APawn* TargetPawn = IsValid(TargetController) ? TargetController->GetPawn() : nullptr;
    if (!IsValid(TargetPawn))
    {
        OutMessage = TEXT("Target player/pawn was not found.");
        return false;
    }

    UWorld* World = TargetPawn->GetWorld();
    if (!World || World != Controller->GetWorld())
    {
        OutMessage = TEXT("Teleport failed because the target world is unavailable.");
        return false;
    }

    const FVector CurrentLocation = TargetPawn->GetActorLocation();
    auto ParseTeleportCoordinate = [](const FString& Token, const double BaseCoordinate, double& OutValue) -> bool
    {
        const FString Trimmed = Token.TrimStartAndEnd();
        if (Trimmed.StartsWith(TEXT("~")))
        {
            if (!FMath::IsFinite(BaseCoordinate))
            {
                return false;
            }
            const FString OffsetText = Trimmed.Mid(1).TrimStartAndEnd();
            if (OffsetText.IsEmpty())
            {
                OutValue = BaseCoordinate;
                return true;
            }
            double Offset = 0.0;
            if (!ParseFiniteDouble(OffsetText, Offset))
            {
                return false;
            }
            OutValue = BaseCoordinate + Offset;
            return FMath::IsFinite(OutValue);
        }
        return ParseFiniteDouble(Trimmed, OutValue);
    };

    double X = 0.0;
    double Y = 0.0;
    double Z = 0.0;
    if (!ParseTeleportCoordinate(Args[0], CurrentLocation.X, X)
        || !ParseTeleportCoordinate(Args[1], CurrentLocation.Y, Y)
        || !ParseTeleportCoordinate(Args[2], CurrentLocation.Z, Z))
    {
        OutMessage = TEXT("Teleport coordinates must be finite numbers or ~ relative offsets.");
        return false;
    }

    constexpr double MaxCoordinateMagnitude = 1.0e9;
    if (FMath::Abs(X) > MaxCoordinateMagnitude || FMath::Abs(Y) > MaxCoordinateMagnitude || FMath::Abs(Z) > MaxCoordinateMagnitude)
    {
        OutMessage = TEXT("Teleport coordinate exceeds the simulator safety limit.");
        return false;
    }

    const FVector Destination(X, Y, Z);
    const FString TargetName = IsValid(TargetController->PlayerState)
        ? TargetController->PlayerState->GetPlayerName()
        : TargetController->GetName();

    // Add the destination as a second streaming observer before moving the Pawn. The current player
    // area remains resident until both the 512 m object chunks and every intersecting static model
    // (including its internal fine chunks) report completion.
    PendingTeleport.RequestingController = Controller;
    PendingTeleport.TargetController = TargetController;
    PendingTeleport.Destination = Destination;
    PendingTeleport.TargetName = TargetName;
    PendingTeleport.StartedAtSeconds = FPlatformTime::Seconds();
    PendingTeleport.bActive = true;

    if (PrepareTeleportDestination(World, Destination))
    {
        const bool bMoved = TargetPawn->TeleportTo(
            Destination, TargetPawn->GetActorRotation(), false, true);
        if (bMoved)
        {
            if (ACharacterController* CharacterPawn = Cast<ACharacterController>(TargetPawn))
            {
                if (UCharacterComponent* CharComp = CharacterPawn->GetCharacterComponent(); IsValid(CharComp))
                {
                    CharComp->NotifyCharacterTeleported();
                }
            }
            if (UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(TargetPawn))
            {
                Manager->SetPlayerLocation(TargetPawn->GetActorLocation(), TargetPawn);
            }
            ClearTeleportStreamingFocus();
            ResetPendingTeleport();
            OutMessage = FString::Printf(
                TEXT("Teleported %s to %.3f %.3f %.3f"), *TargetName, X, Y, Z);
            return true;
        }

        ClearTeleportStreamingFocus();
        ResetPendingTeleport();
        OutMessage = TEXT("Teleport failed because the destination was rejected.");
        return false;
    }

    SchedulePendingTeleportCheck();
    OutMessage = FString::Printf(
        TEXT("Preloading destination for %s at %.3f %.3f %.3f; teleport will occur when the area is fully ready."),
        *TargetName, X, Y, Z);
    return true;
}

bool USimulatorCommandSubsystem::PrepareTeleportDestination(
    UWorld* World,
    const FVector& Destination) const
{
    if (!World
        || !FMath::IsFinite(Destination.X)
        || !FMath::IsFinite(Destination.Y)
        || !FMath::IsFinite(Destination.Z))
    {
        return false;
    }

    bool bObjectAreaReady = true;
    if (UWorldObjectStreamingSubsystem* Chunks = World->GetSubsystem<UWorldObjectStreamingSubsystem>())
    {
        if (Chunks->IsRunning())
        {
            Chunks->SetPriorityStreamingFocus(Destination);
            bObjectAreaReady = Chunks->IsAreaLoaded(Destination);
        }
    }

    bool bSceneAreaReady = true;
    if (UWorldSceneStreamingSubsystem* Scenes = UWorldSceneStreamingSubsystem::Get(World))
    {
        if (Scenes->IsActiveForWorld(World))
        {
            Scenes->SetPriorityStreamingFocus(Destination);
            bSceneAreaReady = Scenes->IsLocationReady(Destination);
        }
    }

    return bObjectAreaReady && bSceneAreaReady;
}

void USimulatorCommandSubsystem::SchedulePendingTeleportCheck()
{
    if (!PendingTeleport.bActive) return;
    APlayerController* TargetController = PendingTeleport.TargetController.Get();
    UWorld* World = IsValid(TargetController) ? TargetController->GetWorld() : GetWorld();
    if (!World)
    {
        ClearTeleportStreamingFocus();
        ResetPendingTeleport();
        return;
    }

    World->GetTimerManager().SetTimer(
        PendingTeleportTimer,
        this,
        &USimulatorCommandSubsystem::ProcessPendingTeleport,
        TeleportPollIntervalSeconds,
        false);
}

void USimulatorCommandSubsystem::ProcessPendingTeleport()
{
    if (!PendingTeleport.bActive) return;

    APlayerController* TargetController = PendingTeleport.TargetController.Get();
    APawn* TargetPawn = IsValid(TargetController) ? TargetController->GetPawn() : nullptr;
    UWorld* World = IsValid(TargetPawn) ? TargetPawn->GetWorld() : nullptr;
    if (!World || !IsValid(TargetPawn))
    {
        SendTeleportStatus(TEXT("Teleport cancelled because the target player/pawn is no longer available."));
        ClearTeleportStreamingFocus();
        ResetPendingTeleport();
        return;
    }

    if (FPlatformTime::Seconds() - PendingTeleport.StartedAtSeconds > TeleportLoadTimeoutSeconds)
    {
        SendTeleportStatus(FString::Printf(
            TEXT("Teleport to %.3f %.3f %.3f timed out while waiting for streaming."),
            PendingTeleport.Destination.X, PendingTeleport.Destination.Y, PendingTeleport.Destination.Z));
        ClearTeleportStreamingFocus();
        ResetPendingTeleport();
        return;
    }

    if (!PrepareTeleportDestination(World, PendingTeleport.Destination))
    {
        SchedulePendingTeleportCheck();
        return;
    }

    const FVector Destination = PendingTeleport.Destination;
    const FString TargetName = PendingTeleport.TargetName;
    const bool bMoved = TargetPawn->TeleportTo(
        Destination, TargetPawn->GetActorRotation(), false, true);
    if (bMoved)
    {
        if (ACharacterController* CharacterPawn = Cast<ACharacterController>(TargetPawn))
        {
            if (UCharacterComponent* CharComp = CharacterPawn->GetCharacterComponent(); IsValid(CharComp))
            {
                CharComp->NotifyCharacterTeleported();
            }
        }
        if (UGameManagerSubSystem* Manager = UGameManagerSubSystem::GetSubSystem(TargetPawn))
        {
            Manager->SetPlayerLocation(TargetPawn->GetActorLocation(), TargetPawn);
        }
        SendTeleportStatus(FString::Printf(
            TEXT("Teleported %s to %.3f %.3f %.3f after destination streaming completed."),
            *TargetName, Destination.X, Destination.Y, Destination.Z));
    }
    else
    {
        SendTeleportStatus(TEXT("Teleport failed because the fully streamed destination was rejected."));
    }

    ClearTeleportStreamingFocus();
    ResetPendingTeleport();
}

void USimulatorCommandSubsystem::ClearTeleportStreamingFocus()
{
    UWorld* World = nullptr;
    if (APlayerController* TargetController = PendingTeleport.TargetController.Get())
    {
        World = TargetController->GetWorld();
    }
    if (!World) World = GetWorld();
    if (!World) return;

    if (UWorldObjectStreamingSubsystem* Chunks = World->GetSubsystem<UWorldObjectStreamingSubsystem>())
    {
        Chunks->ClearPriorityStreamingFocus();
    }
    if (UWorldSceneStreamingSubsystem* Scenes = UWorldSceneStreamingSubsystem::Get(World))
    {
        Scenes->ClearPriorityStreamingFocus();
    }
}

void USimulatorCommandSubsystem::ResetPendingTeleport()
{
    if (APlayerController* TargetController = PendingTeleport.TargetController.Get())
    {
        if (UWorld* TargetWorld = TargetController->GetWorld())
        {
            TargetWorld->GetTimerManager().ClearTimer(PendingTeleportTimer);
        }
    }
    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(PendingTeleportTimer);
    }
    PendingTeleport = FPendingTeleportRequest();
}

void USimulatorCommandSubsystem::SendTeleportStatus(const FString& Message) const
{
    if (APlayerController* RequestingController = PendingTeleport.RequestingController.Get())
    {
        RequestingController->ClientMessage(Message);
    }
}


bool USimulatorCommandSubsystem::ExecuteGameRule(
    APlayerController* Controller,
    const TArray<FString>& Args,
    FString& OutMessage)
{
    UGameManagerSubSystem* GameManager = UGameManagerSubSystem::GetSubSystem(Controller);
    if (!IsValid(GameManager))
    {
        OutMessage = TEXT("Game rules are unavailable.");
        return false;
    }

    if (Args.IsEmpty() || IsCommandName(Args[0], TEXT("list")))
    {
        OutMessage = FString::Printf(
            TEXT("Game rules:\n  creativeRagdoll = %s"),
            GameManager->IsCreativeRagdollEnabled() ? TEXT("true") : TEXT("false"));
        return true;
    }

    const FString RuleName = Args[0].ToLower();
    if (RuleName == TEXT("creativeragdoll") || RuleName == TEXT("creative_ragdoll"))
    {
        if (Args.Num() == 1)
        {
            OutMessage = FString::Printf(
                TEXT("gamerule creativeRagdoll = %s"),
                GameManager->IsCreativeRagdollEnabled() ? TEXT("true") : TEXT("false"));
            return true;
        }

        const FString ValueToken = Args[1].ToLower();
        bool bNewValue = false;
        if (ValueToken == TEXT("true") || ValueToken == TEXT("1") || ValueToken == TEXT("on") || ValueToken == TEXT("enable"))
        {
            bNewValue = true;
        }
        else if (ValueToken == TEXT("false") || ValueToken == TEXT("0") || ValueToken == TEXT("off") || ValueToken == TEXT("disable"))
        {
            bNewValue = false;
        }
        else
        {
            OutMessage = TEXT("Usage: /gamerule creativeRagdoll [true|false]");
            return false;
        }

        GameManager->SetCreativeRagdollEnabled(bNewValue);
        OutMessage = FString::Printf(
            TEXT("gamerule creativeRagdoll set to %s"),
            bNewValue ? TEXT("true") : TEXT("false"));
        return true;
    }

    OutMessage = TEXT("Unknown game rule. Available rules: creativeRagdoll");
    return false;
}

void USimulatorCommandSubsystem::Tokenize(const FString& Input, TArray<FString>& OutTokens)
{
    OutTokens.Reset();

    const TCHAR* Cursor = *Input;
    while (Cursor && *Cursor)
    {
        FString Token = FParse::Token(Cursor, false);
        if (Token.IsEmpty())
        {
            break;
        }
        OutTokens.Add(MoveTemp(Token));
    }
}

bool USimulatorCommandSubsystem::ParseFiniteDouble(const FString& Token, double& OutValue)
{
    OutValue = 0.0;
    return FDefaultValueHelper::ParseDouble(Token, OutValue) && FMath::IsFinite(OutValue);
}

APlayerController* USimulatorCommandSubsystem::ResolveTargetPlayer(
    APlayerController* RequestingController,
    const FString& PlayerName)
{
    if (!IsValid(RequestingController) || PlayerName.IsEmpty())
    {
        return RequestingController;
    }

    UWorld* World = RequestingController->GetWorld();
    if (!World)
    {
        return nullptr;
    }

    for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
    {
        APlayerController* Candidate = It->Get();
        if (!IsValid(Candidate))
        {
            continue;
        }

        const FString CandidateName = IsValid(Candidate->PlayerState)
            ? Candidate->PlayerState->GetPlayerName()
            : Candidate->GetName();
        if (CandidateName.Equals(PlayerName, ESearchCase::IgnoreCase))
        {
            return Candidate;
        }
    }

    return nullptr;
}

bool USimulatorCommandSubsystem::ExecuteMsg(
    APlayerController* Controller,
    const FString& RawCommandLine,
    FString& OutMessage)
{
    FString Trimmed = RawCommandLine.TrimStartAndEnd();
    Trimmed.RemoveFromStart(TEXT("/"));
    int32 SpaceIdx = INDEX_NONE;
    if (!Trimmed.FindChar(TEXT(' '), SpaceIdx))
    {
        OutMessage = TEXT("Usage: /msg <message>");
        return false;
    }

    const FString Body = Trimmed.Mid(SpaceIdx + 1).TrimStartAndEnd();
    if (Body.IsEmpty())
    {
        OutMessage = TEXT("Usage: /msg <message>");
        return false;
    }

    FString SenderName = TEXT("Player");
    if (IsValid(Controller))
    {
        if (const APlayerState* PS = Controller->PlayerState; IsValid(PS) && !PS->GetPlayerName().IsEmpty())
        {
            SenderName = PS->GetPlayerName();
        }
        else
        {
            SenderName = Controller->GetName();
        }
    }

    const FString Formatted = FString::Printf(TEXT("[%s] %s"), *SenderName, *Body);
    if (UWorld* World = IsValid(Controller) ? Controller->GetWorld() : nullptr)
    {
        for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
        {
            APlayerController* PC = It->Get();
            if (!IsValid(PC)) continue;
            if (APlayerCharacterController* SimPC = Cast<APlayerCharacterController>(PC))
            {
                SimPC->ClientSimulationCommandResult(Formatted);
            }
            else
            {
                PC->ClientMessage(Formatted);
            }
        }
    }

    // Already broadcast to every player controller's chat widget; keep OutMessage empty to avoid duplicate echo.
    OutMessage.Reset();
    return true;
}

bool USimulatorCommandSubsystem::ExecuteFunction(
    APlayerController* Controller,
    const TArray<FString>& Args,
    FString& OutMessage)
{
    UWorld* World = IsValid(Controller) ? Controller->GetWorld() : nullptr;
    UV3DScriptSubsystem* ScriptSub = World ? World->GetSubsystem<UV3DScriptSubsystem>() : nullptr;
    if (!ScriptSub)
    {
        OutMessage = TEXT("Lua script subsystem is unavailable.");
        return false;
    }

    if (Args.IsEmpty())
    {
        OutMessage = TEXT("Usage: /function list | /function <name> [args...]");
        return false;
    }

    if (Args.Num() == 1 && IsCommandName(Args[0], TEXT("list")))
    {
        const TArray<FString> Names = ScriptSub->GetExposedLuaFunctionNames();
        OutMessage = Names.IsEmpty()
            ? TEXT("No exposed Lua functions found. Use expose(\"name\", fn) in scripts/*.lua.")
            : TEXT("Exposed Lua functions: ") + FString::Join(Names, TEXT(", "));
        return true;
    }

    const FString& FuncName = Args[0];
    TArray<FString> CallArgs;
    if (Args.Num() > 1)
    {
        CallArgs.Reserve(Args.Num() - 1);
        for (int32 i = 1; i < Args.Num(); ++i)
        {
            CallArgs.Add(Args[i]);
        }
    }

    FString Result;
    FString Error;
    if (!ScriptSub->ExecuteExposedLuaFunction(FuncName, CallArgs, Result, Error))
    {
        OutMessage = Error.IsEmpty()
            ? FString::Printf(TEXT("Failed to execute Lua function '%s'."), *FuncName)
            : Error;
        return false;
    }

    OutMessage = Result.IsEmpty()
        ? FString::Printf(TEXT("Executed Lua function '%s'."), *FuncName)
        : FString::Printf(TEXT("%s -> %s"), *FuncName, *Result);
    return true;
}

bool USimulatorCommandSubsystem::ExecuteKill(
    APlayerController* Controller,
    const TArray<FString>& Args,
    FString& OutMessage)
{
    if (Args.IsEmpty())
    {
        OutMessage = TEXT("Usage: /kill <actorName|@all>");
        return false;
    }

    UWorld* World = IsValid(Controller) ? Controller->GetWorld() : nullptr;
    if (!World)
    {
        OutMessage = TEXT("World is unavailable.");
        return false;
    }

    const FString TargetSpec = FString::Join(Args, TEXT(" ")).TrimStartAndEnd();
    const bool bKillAll = TargetSpec.Equals(TEXT("@all"), ESearchCase::IgnoreCase)
        || TargetSpec.Equals(TEXT("*"), ESearchCase::IgnoreCase);

    TArray<AActor*> Matches;
    for (TActorIterator<ADynamicActor> It(World); It; ++It)
    {
        ADynamicActor* Dyn = *It;
        if (!IsValid(Dyn) || Dyn->IsActorBeingDestroyed()) continue;

        if (bKillAll
            || Dyn->GetObjectName().Equals(TargetSpec, ESearchCase::IgnoreCase)
            || Dyn->GetDisplayName().Equals(TargetSpec, ESearchCase::IgnoreCase)
            || Dyn->GetBaseName().Equals(TargetSpec, ESearchCase::IgnoreCase)
            || Dyn->GetName().Equals(TargetSpec, ESearchCase::IgnoreCase))
        {
            Matches.Add(Dyn);
        }
    }

    for (TActorIterator<AVehiclePawn> It(World); It; ++It)
    {
        AVehiclePawn* Vehicle = *It;
        if (!IsValid(Vehicle) || Vehicle->IsActorBeingDestroyed()) continue;

        if (bKillAll
            || Vehicle->GetObjectName().Equals(TargetSpec, ESearchCase::IgnoreCase)
            || Vehicle->GetBaseName().Equals(TargetSpec, ESearchCase::IgnoreCase)
            || Vehicle->GetName().Equals(TargetSpec, ESearchCase::IgnoreCase))
        {
            Matches.Add(Vehicle);
        }
    }

    if (Matches.IsEmpty())
    {
        OutMessage = FString::Printf(TEXT("No dynamic actor or vehicle matched '%s'."), *TargetSpec);
        return false;
    }

    UV3DScriptSubsystem* ScriptSub = World->GetSubsystem<UV3DScriptSubsystem>();
    UWorldObjectStreamingSubsystem* Chunks = (World->GetNetMode() != NM_Client)
        ? World->GetSubsystem<UWorldObjectStreamingSubsystem>() : nullptr;
    int32 DestroyedCount = 0;
    for (AActor* Actor : Matches)
    {
        if (!IsValid(Actor) || Actor->IsActorBeingDestroyed()) continue;
        if (AVehiclePawn* Vehicle = Cast<AVehiclePawn>(Actor); Vehicle && Vehicle->IsOccupied())
        {
            Vehicle->ForceExitVehicle();
        }
        if (Chunks && Chunks->IsRunning()) Chunks->UnregisterObject(Actor, false);
        if (ScriptSub) ScriptSub->UnregisterActor(Actor);
        if (Actor->Destroy())
        {
            ++DestroyedCount;
        }
    }
    if (DestroyedCount > 0 && Chunks && Chunks->IsRunning())
    {
        Chunks->RequestObjectCheckpoint();
    }

    OutMessage = FString::Printf(TEXT("Killed %d actor(s) matching '%s'."), DestroyedCount, *TargetSpec);
    return DestroyedCount > 0;
}
