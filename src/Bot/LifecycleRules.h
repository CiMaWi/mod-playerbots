/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LIFECYCLERULES_H
#define _PLAYERBOT_LIFECYCLERULES_H

#include <cstdint>
#include <string_view>

#include "../Ai/World/Rpg/StartingHistoryRules.h"

// Which timed events of the random bot manager a random bot gets (randomize, teleport, dead and revive), as pure
// rules: the server (RandomPlayerbotMgr) and tests/lifecycle-selftest.cpp run the same code. A persistent bot is not
// given upstream's lifecycle: it is randomized once, as its creation, and never refreshed (it pays its own way). The
// arena kinds keep today's behaviour.
namespace LifecycleRules
{
enum class Kind : uint8_t
{
    Persistent,   // a random bot of a living world (BotKind::IsPersistentBot)
    ArenaServer,  // the ladder's arena server (LadderMgr::IsHostedOnly)
    ArenaLab,     // Playerbots.ArenaOnly.Enable
    Upstream      // a random bot no role of ours covers: upstream's lifecycle unchanged
};

enum class Event : uint8_t
{
    Randomize,
    Teleport,  // upstream's refresh and teleport for the level
    Death      // the bot is dead: upstream's "dead" and "revive" events
};

// What the manager does when an event comes due (or, for Death, when it finds the bot dead)
enum class Outcome : uint8_t
{
    None,                // nothing: the event is never set for this kind, and an old row of it is ignored
    Creation,            // the creation randomize, once; the event is set again for the randomize time as the guard
    Randomize,           // upstream: Randomize, then reschedule for the randomize time
    RefreshAndTeleport,  // upstream: Refresh, RandomTeleportForLevel, then reschedule for the teleport interval
    ReviveByEvents,      // upstream: mark "dead", set "revive" for the revive time, then Revive
    ReviveInPlace,       // resurrected where it stands
    ReleaseAndRunBack    // the manager leaves the bot alone; its dead strategy releases and runs back
};

// The events the login schedules
struct LoginSchedule
{
    bool randomize;
    bool teleport;
};

// The kinds do not overlap on our instances (a living world is neither arena role nor ArenaOnly); the order is the
// one the manager tests them in
constexpr Kind KindOf(bool persistentBot, bool arenaLab, bool arenaServer)
{
    if (persistentBot)
        return Kind::Persistent;
    if (arenaLab)
        return Kind::ArenaLab;
    if (arenaServer)
        return Kind::ArenaServer;
    return Kind::Upstream;
}

// The lasting mark of a created persistent bot (an event of the manager that never expires; upkeep WU35)
constexpr char const* CreatedEvent = "created";

// Whether the factory sets a bot's gold at its level (NQ4): a level-1 character keeps its start money, as the
// level-1 stream's bots do; from level 2 the factory's own range applies. Creation and Refresh both ask.
inline bool FactorySetsMoney(uint32_t level) { return level >= 2; }

// Creation happens once (upkeep WU35). What a persistent bot's creation asks of the manager: nothing (created, or a
// character that has played an hour or more), the creation, or the drop of a made_at_level mark on a character that
// has played (one decision row upkeep created/skipped_played, no factory call). The mark never expires, so a marked
// bot busy for hours would otherwise be created over its earned progress (night lab5-20261119-054001: 17 bots).
// AsPlayer (global progression GP14): the created mark alone, no factory call, for a bot that starts as a player's
// character (one decision row upkeep created/as_player)
enum class CreationStep : uint8_t
{
    None,
    Create,
    DropMark,
    AsPlayer,
};

// Where a persistent bot's character comes from (GP14): the startup fill (RandomPlayerbotFactory, no mark), the
// level-1 stream and a retired bot's replacement (made at the class's start level: they start as a player's
// character), the population resize (made at a level above it: it needs the factory's creation)
enum class Origin : uint8_t
{
    StartupFill,
    Stream,
    Replacement,
    Resize,
};

// The never-expiring marks an origin leaves on its new character, set as soon as the character is saved (a stop
// before the bot's first manager pass keeps them)
constexpr bool MarksMadeAtLevel(Origin origin) { return origin == Origin::Resize; }
constexpr bool MarksAsPlayer(Origin origin) { return origin == Origin::Stream || origin == Origin::Replacement; }

// created: the bot's lasting created mark; madeAtLevel: its made_at_level mark (the population resize); asPlayer: its
// as_player mark (the stream, a replacement; it gets nothing, so its played time does not matter); a new character by
// played time (under an hour)
inline CreationStep CreationStepOf(bool created, bool madeAtLevel, bool asPlayer, uint32_t playedSeconds)
{
    if (created)
        return CreationStep::None;
    if (asPlayer)
        return CreationStep::AsPlayer;
    if (StartingHistory::NewCharacter(playedSeconds))
        return CreationStep::Create;
    return madeAtLevel ? CreationStep::DropMark : CreationStep::None;
}

// A persistent bot still to be created by the factory: not created yet and under an hour played (marked
// made_at_level or not; an as_player bot is never created by the factory, its callers do not ask)
inline bool CreationDue(bool created, bool madeAtLevel, uint32_t playedSeconds)
{
    return CreationStepOf(created, madeAtLevel, false, playedSeconds) == CreationStep::Create;
}

// Whether the step runs at the bot's first manager pass whatever the bot is doing (before WorldTravel::IsBusy and the
// randomize event): a marked bot's step (as_player always: it gives nothing, and an unmarked new character would
// meanwhile count as one the factory may randomize). A new character without a mark is created at an idle pass whose
// randomize event has run out, so the held, unmarked bots of a test lab are left alone
constexpr bool StepsAtOnce(CreationStep step, bool madeAtLevel)
{
    return step == CreationStep::AsPlayer || (madeAtLevel && step != CreationStep::None);
}

// Whether the factory may randomize the bot: one that keeps its possessions (a persistent bot nobody at a game client
// leads) only as its creation (CreationDue) or by a full init, so every randomize that runs gives the fresh kit
inline bool RandomizeAllowed(bool fullInit, bool keepsPossessions, bool created, uint32_t playedSeconds)
{
    return fullInit || !keepsPossessions || CreationDue(created, false, playedSeconds);
}

constexpr LoginSchedule AtLogin(Kind kind, bool creationDue)
{
    switch (kind)
    {
        case Kind::Persistent:
            return {creationDue, false};
        case Kind::ArenaServer:
            return {false, true};
        case Kind::ArenaLab:
        case Kind::Upstream:
            return {true, true};
    }
    return {false, false};
}

// belowMinLevel: the bot is below Playerbots.RandomBotMinLevel (only an arena lab reads it: such a new character
// still gets upstream's first randomize)
constexpr Outcome WhenDue(Kind kind, Event event, bool creationDue, bool belowMinLevel)
{
    if (kind == Kind::ArenaLab && belowMinLevel)
        kind = Kind::Upstream;

    switch (event)
    {
        case Event::Randomize:
            if (kind == Kind::Persistent)
                return creationDue ? Outcome::Creation : Outcome::None;
            return kind == Kind::Upstream ? Outcome::Randomize : Outcome::None;
        case Event::Teleport:
            return kind == Kind::Upstream || kind == Kind::ArenaServer ? Outcome::RefreshAndTeleport : Outcome::None;
        case Event::Death:
            if (kind == Kind::Persistent)
                return Outcome::ReleaseAndRunBack;
            return kind == Kind::ArenaLab ? Outcome::ReviveInPlace : Outcome::ReviveByEvents;
    }
    return Outcome::None;
}

// The console's "playerbots rndbot <command>" commands that randomize, refresh, teleport or revive a bot
enum class ConsoleCommand : uint8_t
{
    Init,
    Level,
    LevelUp,
    Refresh,
    Teleport,
    Grind,
    Revive,
    ChangeStrategy
};

struct ConsoleName
{
    std::string_view name;
    ConsoleCommand command;
};

constexpr ConsoleName CONSOLE_NAMES[] = {
    {"init", ConsoleCommand::Init},         {"level", ConsoleCommand::Level},
    {"levelup", ConsoleCommand::LevelUp},   {"refresh", ConsoleCommand::Refresh},
    {"teleport", ConsoleCommand::Teleport}, {"grind", ConsoleCommand::Grind},
    {"revive", ConsoleCommand::Revive},     {"change_strategy", ConsoleCommand::ChangeStrategy}};

// By the handler table's exact key; false for a command these rules do not cover
constexpr bool ConsoleCommandOf(std::string_view name, ConsoleCommand& command)
{
    for (ConsoleName const& entry : CONSOLE_NAMES)
    {
        if (entry.name == name)
        {
            command = entry.command;
            return true;
        }
    }
    return false;
}

// A persistent bot refuses every one of them; the other kinds run them all
constexpr bool ConsoleAllowed(ConsoleCommand /*command*/, Kind kind) { return kind != Kind::Persistent; }
}  // namespace LifecycleRules

#endif
