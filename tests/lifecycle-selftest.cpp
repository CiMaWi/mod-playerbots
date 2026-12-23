/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the lifecycle rules (src/Bot/LifecycleRules.h): the events a login schedules by kind of random
// bot, the eight console commands for each kind, creation due for a new character, a bot made at a level and an
// established bot, the creation step by the character's origin (stream, replacement, made at level, startup fill:
// global progression GP14), the list of bots still to be created, and the kind by its inputs.
#include <iostream>
#include <string>

#include "LifecycleRules.h"

using LifecycleRules::ConsoleCommand;
using LifecycleRules::Kind;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << name << "\n";
}

void CheckLogin()
{
    auto const schedules = [](Kind kind, bool randomize, bool teleport)
    {
        LifecycleRules::LoginSchedule const login = LifecycleRules::AtLogin(kind);
        return login.randomize == randomize && login.teleport == teleport;
    };
    Check(schedules(Kind::Persistent, false, false), "login: a persistent bot gets no event");
    Check(schedules(Kind::ArenaServer, false, true), "login: arena server, teleport only");
    Check(schedules(Kind::ArenaLab, true, true), "login: arena lab, both");
    Check(schedules(Kind::Upstream, true, true), "login: upstream, both");
}

void CheckConsole()
{
    struct Name
    {
        char const* name;
        ConsoleCommand command;
    };
    static Name const NAMES[] = {
        {"init", ConsoleCommand::Init},         {"level", ConsoleCommand::Level},
        {"levelup", ConsoleCommand::LevelUp},   {"refresh", ConsoleCommand::Refresh},
        {"teleport", ConsoleCommand::Teleport}, {"grind", ConsoleCommand::Grind},
        {"revive", ConsoleCommand::Revive},     {"change_strategy", ConsoleCommand::ChangeStrategy}};
    struct KindName
    {
        char const* name;
        Kind kind;
    };
    static KindName const KINDS[] = {{"persistent", Kind::Persistent},
                                     {"arena server", Kind::ArenaServer},
                                     {"arena lab", Kind::ArenaLab},
                                     {"upstream", Kind::Upstream}};

    for (Name const& entry : NAMES)
    {
        ConsoleCommand command = ConsoleCommand::Init;
        bool const found = LifecycleRules::ConsoleCommandOf(entry.name, command);
        Check(found && command == entry.command, std::string("console name ") + entry.name);

        for (KindName const& kind : KINDS)
        {
            // every command refused for a persistent bot (refresh too), every one run for the other kinds
            bool const expected = kind.kind != Kind::Persistent;
            Check(LifecycleRules::ConsoleAllowed(entry.command, kind.kind) == expected,
                  std::string("console ") + entry.name + ", " + kind.name);
        }
    }

    ConsoleCommand command = ConsoleCommand::Init;
    Check(!LifecycleRules::ConsoleCommandOf("clear", command), "console clear is not a lifecycle command");
    Check(!LifecycleRules::ConsoleCommandOf("p", command), "console prefix p is not a command");
}

void CheckCreation()
{
    using LifecycleRules::CreationStep;
    using LifecycleRules::CreationStepOf;
    Check(LifecycleRules::CreationDue(false, false, 0), "creation due: a new character");
    Check(LifecycleRules::CreationDue(false, false, 3599), "creation due: a character below an hour played");
    Check(LifecycleRules::CreationDue(false, true, 0), "creation due: a bot made at a level");
    Check(!LifecycleRules::CreationDue(false, false, 3600), "no creation: an hour played");
    Check(!LifecycleRules::CreationDue(false, false, 500000), "no creation: an established bot");

    // marked made_at_level, 2 h played: the mark is dropped (a decision row), no creation
    Check(CreationStepOf(false, true, false, 7200) == CreationStep::DropMark,
          "WU35: a played marked bot drops its mark");
    Check(!LifecycleRules::CreationDue(false, true, 7200), "WU35: no creation for a played character with the mark");
    // the created mark holds, whatever the played time and the other marks
    Check(CreationStepOf(true, false, false, 600) == CreationStep::None, "WU35: a created bot is not created again");
    Check(CreationStepOf(true, true, false, 0) == CreationStep::None,
          "WU35: a created bot's stale mark creates nothing");
    Check(!LifecycleRules::CreationDue(true, false, 1200), "WU35: lost played time does not create a created bot");
    Check(CreationStepOf(false, false, false, 7200) == CreationStep::None, "WU35: a played unmarked bot: nothing");
    Check(CreationStepOf(false, true, false, 0) == CreationStep::Create, "WU35: an unplayed marked bot is created");

    // Invariant over every input: a creation only for a bot without the created mark, without the as_player mark and
    // under an hour played; a dropped mark only for a marked, played, uncreated bot; the created mark alone only for
    // an uncreated as_player bot; the factory's incremental randomize only where the manager would create it
    uint32_t const playedValues[] = {0, 1, 599, 3599, 3600, 3601, 7200, 45756, 500000};
    bool invariant = true;
    bool asPlayerNeverCreates = true;
    for (bool created : {false, true})
        for (bool marked : {false, true})
            for (bool asPlayer : {false, true})
                for (uint32_t played : playedValues)
                {
                    CreationStep const step = CreationStepOf(created, marked, asPlayer, played);
                    if (step == CreationStep::Create && (created || asPlayer || played >= 3600))
                        invariant = false;
                    if (step == CreationStep::DropMark && (created || !marked || asPlayer || played < 3600))
                        invariant = false;
                    if (step == CreationStep::AsPlayer && (created || !asPlayer))
                        invariant = false;
                    if (asPlayer && step == CreationStep::Create)
                        asPlayerNeverCreates = false;
                    bool const factory = LifecycleRules::RandomizeAllowed(false, true, created, played);
                    if (factory != (CreationStepOf(created, false, false, played) == CreationStep::Create))
                        invariant = false;
                }
    Check(invariant, "WU35: creation happens once (every created, mark, as_player and played input)");
    Check(asPlayerNeverCreates, "GP14: an as_player bot never gets the factory's creation (any created, played)");
}

// GP14: one case per origin of a persistent bot's character, its marks as set at the save, then the manager's first
// look at no played time, after an hour of play before the pass (a stop, a long first session), and once created
void CheckOrigin()
{
    using LifecycleRules::CreationStep;
    using LifecycleRules::CreationStepOf;
    using LifecycleRules::Origin;
    struct OriginCase
    {
        Origin origin;
        char const* name;
        CreationStep first;   // at the first pass, no played time
        CreationStep played;  // at the first pass after an hour played
        bool atOnce;          // the first step does not wait for an idle bot
    };
    OriginCase const cases[] = {
        {Origin::Stream, "stream", CreationStep::AsPlayer, CreationStep::AsPlayer, true},
        {Origin::Replacement, "replacement", CreationStep::AsPlayer, CreationStep::AsPlayer, true},
        {Origin::Resize, "made at level", CreationStep::Create, CreationStep::DropMark, true},
        {Origin::StartupFill, "startup fill", CreationStep::Create, CreationStep::None, false},
    };
    for (OriginCase const& c : cases)
    {
        bool const madeAtLevel = LifecycleRules::MarksMadeAtLevel(c.origin);
        bool const asPlayer = LifecycleRules::MarksAsPlayer(c.origin);
        std::string const name = std::string("GP14 origin ") + c.name;
        CreationStep const first = CreationStepOf(false, madeAtLevel, asPlayer, 0);
        Check(first == c.first, name + ": its first pass");
        Check(CreationStepOf(false, madeAtLevel, asPlayer, 3600) == c.played, name + ": its first pass after an hour");
        Check(
            (LifecycleRules::LookAt(first, madeAtLevel, false, true) == LifecycleRules::CreationLook::Run) == c.atOnce,
            name + ": the first step's wait");
        Check(CreationStepOf(true, madeAtLevel, asPlayer, 0) == CreationStep::None, name + ": once created, nothing");
        Check(!(madeAtLevel && asPlayer), name + ": one mark at most");
    }
}

// The list of bots still to be created: who goes on it at the login, and what one look decides
void CheckPending()
{
    using LifecycleRules::CreationLook;
    using LifecycleRules::CreationPending;
    using LifecycleRules::CreationStep;
    using LifecycleRules::LookAt;
    Check(!CreationPending(CreationStep::None, false, false), "list: a created or established bot stays off it");
    Check(CreationPending(CreationStep::Create, false, false), "list: a new character");
    Check(!CreationPending(CreationStep::Create, false, true), "list: a lab's held new character stays off it");
    Check(CreationPending(CreationStep::Create, true, true), "list: a bot made at a level, held or not");
    Check(CreationPending(CreationStep::AsPlayer, false, true), "list: an as_player bot, held or not");
    Check(CreationPending(CreationStep::DropMark, true, true), "list: a mark to drop, held or not");

    for (bool away : {false, true})
        for (bool busy : {false, true})
        {
            std::string const name = std::string("look") + (away ? ", away" : "") + (busy ? ", busy" : "") + ": ";
            // busy stands for a group too (WorldTravel::IsBusy): it never holds an as_player bot back
            Check(LookAt(CreationStep::AsPlayer, false, away, busy) == CreationLook::Run, name + "as_player runs");
            Check(LookAt(CreationStep::DropMark, true, away, busy) == CreationLook::Run, name + "a mark is dropped");
            Check(LookAt(CreationStep::None, true, away, busy) == CreationLook::Leave, name + "a done bot leaves");
            Check(LookAt(CreationStep::Create, true, away, busy) == (away ? CreationLook::Wait : CreationLook::Run),
                  name + "made at a level waits only while away");
            Check(LookAt(CreationStep::Create, false, away, busy) ==
                      (away || busy ? CreationLook::Wait : CreationLook::Run),
                  name + "a new character waits for an idle moment");
        }

    Check(std::string(LifecycleRules::AsPlayerReason(3599)) == "as_player", "row: as_player under an hour played");
    Check(std::string(LifecycleRules::AsPlayerReason(3600)) == "as_player_late", "row: a catch-up says late");
}

void CheckRandomizeAllowed()
{
    uint32_t const played = StartingHistory::NEW_CHARACTER_PLAYED_SECONDS;
    Check(!LifecycleRules::RandomizeAllowed(false, true, false, played), "randomize: not for an established keeper");
    Check(!LifecycleRules::RandomizeAllowed(false, true, false, played * 100), "randomize: also not after a long life");
    Check(LifecycleRules::RandomizeAllowed(false, true, false, 0), "randomize: a keeper's creation");
    Check(LifecycleRules::RandomizeAllowed(false, true, false, played - 1),
          "randomize: the first hour counts as creation");
    Check(!LifecycleRules::RandomizeAllowed(false, true, true, 0), "randomize: not again for a created keeper (WU35)");
    Check(LifecycleRules::RandomizeAllowed(true, true, true, played), "randomize: a full init (operator command)");
    Check(LifecycleRules::RandomizeAllowed(false, false, true, played), "randomize: a bot that keeps nothing");
}

void CheckKind()
{
    Check(LifecycleRules::KindOf(true, false, false) == Kind::Persistent, "kind: persistent");
    Check(LifecycleRules::KindOf(true, true, true) == Kind::Persistent, "kind: persistent first");
    Check(LifecycleRules::KindOf(false, false, true) == Kind::ArenaServer, "kind: arena server");
    Check(LifecycleRules::KindOf(false, true, false) == Kind::ArenaLab, "kind: arena lab");
    Check(LifecycleRules::KindOf(false, true, true) == Kind::ArenaLab, "kind: arena lab before arena server");
    Check(LifecycleRules::KindOf(false, false, false) == Kind::Upstream, "kind: upstream");
}

// NQ4: the factory sets a bot's gold from level 2 on; a level-1 character keeps its start money. The amount from
// level 2 is the factory's own range (not checked here): the start money of level 1 is the server's setting, which
// this selftest does not know, so only whether the factory sets gold is checked.
void CheckFactoryMoney()
{
    Check(!LifecycleRules::FactorySetsMoney(1), "NQ4: no gold set for a bot made at level 1");
    Check(LifecycleRules::FactorySetsMoney(2), "NQ4: gold set for a bot made at level 2");
    Check(LifecycleRules::FactorySetsMoney(80), "NQ4: gold set for a bot made at the top level");
    bool everyLevelFromTwo = true;
    for (uint32_t level = 2; level <= 80; ++level)
        everyLevelFromTwo = everyLevelFromTwo && LifecycleRules::FactorySetsMoney(level);
    Check(everyLevelFromTwo, "NQ4: gold set for every level from 2 to 80");
}
}  // namespace

int main()
{
    CheckLogin();
    CheckConsole();
    CheckCreation();
    CheckOrigin();
    CheckPending();
    CheckRandomizeAllowed();
    CheckKind();
    CheckFactoryMoney();

    std::cout << "lifecycle selftest: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
