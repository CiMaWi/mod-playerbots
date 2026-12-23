/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_OCCASION_H
#define _PLAYERBOT_OCCASION_H

#include <array>
#include <vector>

#include "Common.h"
#include "PvpTestRecordRules.h"

class PlayerbotAI;

// Occasions (PvP test bench VT7): "a tactic would have had its chance now". A match record holds, per bot and kind, how
// often and when first (bots[].occasions{kind:{n,firstMs}}, read by the hub's tools/lib/pvp-stats.js). An occasion is
// noted on the base's path, so a side without the tactic counts it too (decision VT.6).
//
// Adding a kind takes one row at the end of PVPTEST_OCCASIONS and one call
//     ::Occasion::Note(botAI, ::Occasion::Kind::<Name>);
// The call goes where the tactic switched on and off both pass, never inside the tactic's own strategy, trigger or
// action, and once per chance, not once per tick. It does nothing unless the bot's match counts. A kind that no open
// base file can answer is read by a function of its own that Occasion::Update calls (Occasion.cpp). The record writer
// and the offline selftest need no edit.
//
// X(enumerator, record name)
// clang-format off
#define PVPTEST_OCCASIONS(X) \
    /* an enemy casts what this bot has a ready tool to stop, in reach and sight, whether or not a partner claimed it; \
       once per cast and bot (the bot's own kicks, silences and stuns; no pet spells) */ \
    X(StoppableCast, "stoppableCast") \
    /* the bot's own fight danger (ItemUse::GetFightDanger) reached FreeRules::DANGER_LINE from below */ \
    X(DangerCrossed, "dangerCrossed")
// clang-format on

namespace Occasion
{
enum class Kind : uint8
{
#define PVPTEST_OCCASION_ENUM(name, key) name,
    PVPTEST_OCCASIONS(PVPTEST_OCCASION_ENUM)
#undef PVPTEST_OCCASION_ENUM
        Count
};

constexpr uint32 COUNT = static_cast<uint32>(Kind::Count);

constexpr std::array<char const*, COUNT> NAMES = {
#define PVPTEST_OCCASION_NAME(name, key) key,
    PVPTEST_OCCASIONS(PVPTEST_OCCASION_NAME)
#undef PVPTEST_OCCASION_NAME
};

// One counting bot's occasions and what Update keeps between its looks; part of PvpTestCounterBlock, so a new match
// starts it fresh
struct State
{
    std::array<PvpTestRecordRules::OccasionStamp, COUNT> Stats{};
    // The bot's kicks, silences and stuns, read at the match's first look
    std::vector<uint32> Tools;
    bool ToolsRead = false;
    PvpTestRecordRules::CastMemory Casts;
    bool InDanger = false;
    uint32 CastMs = 0;
    uint32 DangerMs = 0;
    uint32 MeleeMs = 0;
    uint32 SightMs = 0;
    uint64 LostPartner = 0;
};

// The bot's map thread. Nothing happens unless the bot's match counts
void Note(PlayerbotAI* botAI, Kind kind);

// From the bot's update while its match counts (PlayerbotAI::Observe): the occasions no base file notes, and the two
// samples that every side needs counted the same way (tactics.meleeDistX10/meleeDistN/meleeNearMs and
// tactics.partnerLosLostMs)
void Update(PlayerbotAI* botAI);
}  // namespace Occasion

#endif
