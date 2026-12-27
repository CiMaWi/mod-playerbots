/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ELITEQUESTRULES_H
#define _PLAYERBOT_ELITEQUESTRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

#include "AwarenessRules.h"
#include "QuestIndex.h"

// Groups and guilds WS3a (plan 3.9 point 8, decisions WS.16 and WS.37): whether a party's fight strength holds against
// an elite or group quest's target, and how many members it lacks when it does not. One function (FightStrength) over
// awareness's current pure rules: each member at its learned worth and health, the target by awareness's table
// (rank and level; the quest's own, QuestRecord::foeLevel), awareness's reserve kept once. Awareness 2's AS24 replaces
// FightStrength's inside. Pure: no game object, no config, no state. tests/elite-quest-selftest.cpp checks it
namespace Planner
{
namespace EliteQuest
{
constexpr std::size_t MAX_PARTY = 4;  // WS.3: a quest group is at most four

// A member as the strength reads it: its learned worth in hundredths (Awareness::WorthHundredths; 0 unknown: the
// login prior, AwarenessRules::MemberWorth), its health in percent and its level
struct Fighter
{
    std::uint32_t worthHundredths{0};
    std::uint8_t healthPct{100};
    std::uint8_t level{0};
};

// A quest's target: its level and rank (AwarenessRules::Rank's number)
struct Foe
{
    std::uint8_t level{0};
    std::uint8_t rank{0};
};

// A party's fight strength in thousandths at the level of its lowest member (`level`): every member whole (`whole`)
// less the most any one member's reserve takes (`drop`). size 0: no party asked, no elite quest holds
struct Party
{
    std::uint32_t whole{0};
    std::uint32_t drop{0};
    std::uint8_t level{0};
    std::uint8_t size{0};

    std::uint32_t Ours() const { return whole - drop; }
};

// WS.37, the one function: the party's fight strength as awareness's JudgeTarget weighs a side, once from each
// member's view (that member at its health less RESERVE, the others whole); the party holds only what every member's
// view holds, so the reserve is kept once, by the member whose reserve takes the most. A member or health more never
// lowers it. Each member by awareness's one member weighing (AwarenessRules::WeighMember, WS.43), so a party reads
// here the number awareness's side gives it
inline Party FightStrength(std::span<Fighter const> members)
{
    Party party;
    if (members.empty())
        return party;
    party.level = std::min_element(members.begin(), members.end(),
                                   [](Fighter const& a, Fighter const& b) { return a.level < b.level; })
                      ->level;
    for (Fighter const& member : members)
    {
        AwarenessRules::Weighed const weighed = AwarenessRules::WeighMember(
            member.worthHundredths, member.level - party.level, static_cast<double>(member.healthPct) / 100.0);
        party.whole += weighed.whole;
        party.drop = std::max(party.drop, weighed.whole - weighed.kept);
        ++party.size;
    }
    return party;
}

// PX13 (PX.8): a lone bot as its quest log reads it, planner and executor alike: its strength unhurt, so a wounded
// recount drops no need of an elite quest it works; each single fight is still awareness's to judge
inline Party LoneParty(std::uint32_t worthHundredths, std::uint8_t level)
{
    std::array<Fighter, 1> const self{Fighter{worthHundredths, 100, level}};
    return FightStrength(self);
}

// The target's strength by awareness's table at full health, at `level` as the party's level
inline std::uint32_t FoeStrength(Foe foe, std::uint8_t level)
{
    std::size_t const rank = std::min<std::size_t>(foe.rank, AwarenessRules::STRENGTH.rank.size() - 1);
    return AwarenessRules::StrengthByShare(AwarenessRules::STRENGTH.rank[rank], foe.level - level, 1.0);
}

// Whether the party holds against the target: its strength at least the target's (AwarenessRules::Takes)
inline bool Holds(Party const& party, Foe foe)
{
    return party.size && AwarenessRules::Takes(party.Ours(), FoeStrength(foe, party.level));
}

// Groups-guilds WS16b (WS.40): a fight's strength judged at `judgedLevel` (a node's danger entry, thousandths) at
// `level` as the party's level, by awareness's level rule (StrengthByShare)
inline std::uint32_t StrengthAt(std::uint32_t strength, std::uint8_t judgedLevel, std::uint8_t level)
{
    return AwarenessRules::StrengthByShare(static_cast<double>(strength) / 1000.0,
                                           static_cast<int>(judgedLevel) - static_cast<int>(level), 1.0);
}

// Whether the party holds against a fight of `strength` judged at `judgedLevel`: Holds' rule for a remembered fight
inline bool HoldsStrength(Party const& party, std::uint32_t strength, std::uint8_t judgedLevel)
{
    return party.size && AwarenessRules::Takes(party.Ours(), StrengthAt(strength, judgedLevel, party.level));
}

// Groups-guilds WS20b (WS.80): the band an elite request asks, the join rule's level gap below and above `level`
// (the party's: EliteOffer::level), within 1 and `maxLevel`. Its floor is the level the missing members are counted at
inline std::uint8_t BandFloor(std::uint8_t level, std::uint8_t gap)
{
    return level > gap ? static_cast<std::uint8_t>(level - gap) : std::uint8_t{1};
}
inline std::uint8_t BandTop(std::uint8_t level, std::uint8_t gap, std::uint8_t maxLevel)
{
    return static_cast<std::uint8_t>(std::clamp<int>(level + gap, std::max<int>(level, 1), std::max<int>(maxLevel, 1)));
}

// Groups-2 GR6 (WS.80, GR.15): where an elite ask is made, once at the goal's start. The offer's node when its ground
// is not deadly, else the nearest point toward the asker within `yell` (the core's yell range) whose ground is not
// deadly: the straight line from the node to the asker, at most ASK_PLACE_STEPS steps of `step` yards, each point's
// height the ground's (`height`: its z, none where the map has none). The ground is judged at BandFloor(level, gap),
// the weakest member the ask would call (the level the slots are counted at), whatever the asker's own level: a member
// at the band's floor may find a place deadly that a stronger asker does not. `deadly(x, y, z, level)` reads
// awareness's ground. None within reach: no ask
constexpr std::uint32_t ASK_PLACE_STEPS = 12;

struct AskPoint
{
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

template <class Deadly, class Height>
std::optional<AskPoint> AskLine(AskPoint node, AskPoint asker, float yell, float step, std::uint8_t level,
                                std::uint8_t gap, Deadly const& deadly, Height const& height)
{
    float const dx = asker.x - node.x;
    float const dy = asker.y - node.y;
    float const dz = asker.z - node.z;
    float const yards = std::sqrt(dx * dx + dy * dy + dz * dz);
    float const reach = std::min(yell, yards);
    std::uint8_t const judged = BandFloor(level, gap);
    for (std::uint32_t i = 0; i <= ASK_PLACE_STEPS; ++i)
    {
        float const along = std::min(static_cast<float>(i) * step, reach);
        float const share = yards > 0.0f ? along / yards : 0.0f;
        AskPoint point{node.x + dx * share, node.y + dy * share, node.z + dz * share};
        if (i)
            if (std::optional<float> const ground = height(point.x, point.y, point.z))
                point.z = *ground;
        if (!deadly(point.x, point.y, point.z, judged))
            return point;
        if (along >= reach)
            break;
    }
    return std::nullopt;
}

// The party with `count` newcomers of the band at its floor (BandFloor of the party's level and `gap`): each another
// player's base (awareness's table) that far below the party's level and at full health, so each counts whole and
// keeps the reserve in its own view. A gap of 0 counts them at the party's level
inline Party WithNewcomers(Party party, std::uint32_t count, std::uint8_t gap)
{
    if (!count)
        return party;
    int const below = static_cast<int>(BandFloor(party.level, gap)) - static_cast<int>(party.level);
    AwarenessRules::Weighed const newcomer =
        AwarenessRules::Weigh(AwarenessRules::STRENGTH.otherPlayer, std::min(below, 0), 1.0);
    party.whole += count * newcomer.whole;
    party.drop = std::max(party.drop, newcomer.whole - newcomer.kept);
    party.size = static_cast<std::uint8_t>(party.size + count);
    return party;
}

// The slots the party lacks against the target (any role, the band): the fewest newcomers at the band's floor with
// whom it holds (WithNewcomers), within `cap` members in all, so a request filled at its floor still holds (WS.80); 0
// when it holds already, when no party was asked or when even a full party at the floor would not hold
inline std::uint32_t MissingSlots(Party const& party, Foe foe, std::size_t cap, std::uint8_t gap)
{
    if (!party.size || Holds(party, foe))
        return 0;
    for (std::uint32_t count = 1; party.size + count <= cap; ++count)
        if (Holds(WithNewcomers(party, count, gap), foe))
            return count;
    return 0;
}

// Whether `a` is the stronger target, read at the higher of the two levels
inline bool Stronger(Foe a, Foe b)
{
    std::uint8_t const level = std::max(a.level, b.level);
    return FoeStrength(a, level) > FoeStrength(b, level);
}

// A quest's target: the strongest creature its kill objectives name (QuestRecord::foeLevel); without one the quest
// itself at its level (its minimum level when it scales), elite when the quest is
inline Foe FoeOf(QuestRecord const& quest)
{
    if (quest.foeLevel)
        return {quest.foeLevel, quest.foeRank};
    std::int32_t const level = quest.level > 0 ? quest.level : static_cast<std::int32_t>(quest.minLevel);
    auto const rank = quest.Has(QuestFlag::ELITE) ? AwarenessRules::Rank::Elite : AwarenessRules::Rank::Normal;
    return {static_cast<std::uint8_t>(std::clamp<std::int32_t>(level, 1, std::numeric_limits<std::uint8_t>::max())),
            static_cast<std::uint8_t>(rank)};
}

// The quests no party strength opens: dungeon, raid and PvP quests and those ended only inside a dungeon
constexpr std::uint16_t NEVER_FLAGS = QuestFlag::DUNGEON | QuestFlag::RAID | QuestFlag::PVP | QuestFlag::DUNGEON_ENDER;

// Whether the party may list and take the elite or group quest: not one of NEVER_FLAGS, and its strength holds
// against the quest's target
inline bool Allows(QuestRecord const& quest, Party const& party)
{
    return !(quest.flags & NEVER_FLAGS) && Holds(party, FoeOf(quest));
}
}  // namespace EliteQuest
}  // namespace Planner

#endif
