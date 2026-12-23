/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TEAMREAD_H
#define PLAYERBOTS_TEAMREAD_H

#include <array>

#include "Define.h"
#include "ObjectGuid.h"
#include "TeamReadRules.h"
#include "WindowRules.h"

class PlayerbotAI;

// Arena team play (VA3): what a bot reads of its team's fight in an arena (TeamReadRules.h holds the rules). The only
// code that touches units for it, on the map thread of the reading bot. Everything read is shown to a player: health,
// buffs, controls, casts seen before; of a mate its goals. Made when asked, at most every READ_MS; nobody asks, no cost
namespace TeamRead
{
constexpr uint32 READ_MS = 750;    // a window or a lead lasts seconds; at 500 the reading cost 1.3 % of the update
constexpr uint32 KNOWN_MS = 2000;  // an enemy's role and cooldowns: a second more or less decides nothing [E]

struct Store
{
    // An enemy player the bot was shown in this match; one that left its sight stays, with nothing known
    struct Foe
    {
        ObjectGuid guid;
        uint8 playerClass = 0;
        bool alive = true;
        // What moves slowly, looked up every KNOWN_MS
        uint32 knownMs = 0;
        bool known = false;
        bool heals = false;
        bool spent = false;      // a breaker, a defence or an immunity, and none of the kind is back
        bool noBreaker = false;  // its breakers are spent: the next control holds
        bool answers = false;    // a defence, an immunity or an escape may be ready
    };

    uint32 instanceId = 0;
    uint32 readMs = 0;
    bool read = false;
    std::array<Foe, TeamReadRules::MEMBERS_MAX> foes{};
    std::size_t foeCount = 0;
    // Whether a mate heals: its talents, which do not change in a match
    struct Mate
    {
        ObjectGuid guid;
        bool heals = false;
    };
    std::array<Mate, TeamReadRules::MEMBERS_MAX> mates{};
    std::size_t mateCount = 0;
    bool contact = false;
    uint32 contactMs = 0;
    TeamReadRules::State state;
    TeamReadRules::Race race;
    // A counted match: the last push that ended without a death, until its price was counted; 0: none
    uint32 failedMs = 0;
    bool pushPaid = false;

    // The bot's own big damage cooldowns, listed once a match
    static constexpr std::size_t BIG_MAX = 16;
    std::array<uint32, BIG_MAX> big{};
    std::size_t bigCount = 0;
    bool bigListed = false;
    uint32 nextOwnMs = 0;  // until the first of them is ready, 0: now
    WindowRules::Window window;
    float shutOutS = 0.0f;  // the healer of the window is out of control for at most so long

    // A counted match: the reading that was counted last; whoever asked for the readings, each is counted once
    struct Counted
    {
        bool any = false;
        uint32 readMs = 0;
        TeamReadRules::State state;
        WindowRules::Window window;
        float shutOutS = 0.0f;
    };
    Counted counted;
};

// The phase of the bot's team as the bot reads it; Even outside a running arena
TeamReadRules::Phase PhaseOf(PlayerbotAI* botAI);

// The chance to kill one enemy as the bot reads it (WindowRules.h): one read for everybody who acts on it
struct Window
{
    static constexpr uint32 NEVER = 0xffffffff;

    bool open = false;
    ObjectGuid victim;         // whom the team kills
    ObjectGuid shutOut;        // the healer who must not act meanwhile, empty: none
    bool lockVictim = false;   // the victim may still defend itself or get away
    uint8 why = 0;             // WindowRules::Why, also while none is open
    uint32 openMs = 0;         // open for so long
    uint32 nextOwnMs = NEVER;  // until the bot's own next big cooldown is ready, 0: now, NEVER: it has none
};
Window WindowOf(PlayerbotAI* botAI);

// A counted match: reads, and counts how the phases go and whether the mates read the same
void Tick(PlayerbotAI* botAI);
}  // namespace TeamRead

#endif
