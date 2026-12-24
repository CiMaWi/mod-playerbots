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

class PlayerbotAI;

// Arena team play (VA3): what a bot reads of its team's fight in an arena (TeamReadRules.h holds the rules). The only
// code that touches units for it, on the map thread of the reading bot. Everything read is shown to a player: health,
// buffs, controls, casts seen before; of a mate its goals. Made when asked, at most every READ_MS; nobody asks, no cost
namespace TeamRead
{
constexpr uint32 READ_MS = 750;    // a lead lasts seconds
constexpr uint32 KNOWN_MS = 2000;  // an enemy's role: a second more or less decides nothing [E]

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

    // A counted match: the reading that was counted last; whoever asked for the readings, each is counted once
    struct Counted
    {
        bool any = false;
        uint32 readMs = 0;
        TeamReadRules::State state;
    };
    Counted counted;
};

// The phase of the bot's team as the bot reads it; Even outside a running arena
TeamReadRules::Phase PhaseOf(PlayerbotAI* botAI);

// A counted match: reads, and counts how the phases go and whether the mates read the same
void Tick(PlayerbotAI* botAI);
}  // namespace TeamRead

#endif
