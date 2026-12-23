/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FIGHTLISTRULES_H
#define _PLAYERBOT_FIGHTLISTRULES_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Who is in the bot's fight, and why (open-world fights VW5): the one answer for every rule that asks. Two values read
// it: "fight list" gives every entry, creatures too, nearest first and without a cap; "fight enemies" gives the
// tactics their view of it in a fight with players. An enemy the bot would only like to attack is not in its fight,
// and "attackers" stays what it was. Game-free for the selftest (tests/fight-list-rules-selftest.cpp)
namespace FightListRules
{
// Why a unit is in the fight, a bit each
enum Why : std::uint8_t
{
    WHY_REF = 1 << 0,      // in PvP combat with the bot (the engine ends it 5 s after the last hostile act)
    WHY_ON_BOT = 1 << 1,   // it fights the bot or its pet, shown by a hostile act (FightLinkRules.h)
    WHY_ON_MATE = 1 << 2,  // the same towards a group member in reach
    WHY_MINE = 1 << 3,     // the bot's own target, or its duel opponent
    WHY_THREAT = 1 << 4    // on "attackers"
};

struct WhyWord
{
    Why bit;
    std::string_view word;
};

constexpr std::array<WhyWord, 5> WHY_WORDS = {
    {{WHY_REF, "ref"}, {WHY_ON_BOT, "onbot"}, {WHY_ON_MATE, "onmate"}, {WHY_MINE, "mine"}, {WHY_THREAT, "threat"}}};

enum class UnitKind : std::uint8_t
{
    Player,
    Pet,  // any unit a player controls
    Creature
};

// What the engine says of one candidate now
struct Facts
{
    // On the bot's map, alive, attackable, near enough and seen by the bot: an enemy that hides leaves the list at once
    bool present = false;
    bool reference = false;
    std::uint64_t fightsWhom = 0;  // Awareness::FightsWhom: only where a hostile act shows it; 0 nobody
    bool ownTarget = false;
    bool duelOpponent = false;
    bool attacker = false;
};

// The bot's side as the links name it
struct OurSide
{
    std::uint64_t bot = 0;
    std::uint64_t pet = 0;
    std::vector<std::uint64_t> mates;  // the group members in reach, without the bot
};

inline std::uint8_t WhyOf(Facts const& facts, OurSide const& side)
{
    std::uint8_t why = 0;
    if (facts.reference)
        why |= WHY_REF;
    if (facts.fightsWhom && (facts.fightsWhom == side.bot || facts.fightsWhom == side.pet))
        why |= WHY_ON_BOT;
    if (facts.fightsWhom && std::find(side.mates.begin(), side.mates.end(), facts.fightsWhom) != side.mates.end())
        why |= WHY_ON_MATE;
    if (facts.ownTarget || facts.duelOpponent)
        why |= WHY_MINE;
    if (facts.attacker)
        why |= WHY_THREAT;
    return why;
}

// In an instance, a battleground or an arena the list is "attackers" as it stands
constexpr bool Admits(Facts const& facts, std::uint8_t why, bool openWorld)
{
    return openWorld ? facts.present && why != 0 : (why & WHY_THREAT) != 0;
}

struct Entry
{
    std::uint64_t guid = 0;
    float yards = 0.0f;
    UnitKind kind = UnitKind::Creature;
    std::uint8_t why = 0;
};

using List = std::vector<Entry>;

inline void Order(List& list)
{
    std::sort(list.begin(), list.end(), [](Entry const& left, Entry const& right)
              { return left.yards != right.yards ? left.yards < right.yards : left.guid < right.guid; });
}

// The tactics' view in an open-world fight with players: the nearest players and pets, at most `cap`
inline std::vector<std::uint64_t> TacticView(List const& ordered, std::size_t cap)
{
    std::vector<std::uint64_t> view;
    for (Entry const& entry : ordered)
    {
        if (view.size() >= cap)
            break;
        if (entry.kind != UnitKind::Creature)
            view.push_back(entry.guid);
    }
    return view;
}

// A player or pet that fights the bot or its group and is not on "attackers"; the bot's own pick alone does not fight
constexpr bool Fights(Entry const& entry)
{
    return entry.kind != UnitKind::Creature && !(entry.why & WHY_THREAT) &&
           (entry.why & (WHY_REF | WHY_ON_BOT | WHY_ON_MATE)) != 0;
}

// A player or pet counted beside the core's attackers: it fights the bot itself and does not swing at it
constexpr bool CountsWithoutSwing(UnitKind kind, bool fightsBot, bool swingsAtBot)
{
    return kind != UnitKind::Creature && fightsBot && !swingsAtBot;
}

// "ref+onbot"
inline std::string WhyText(std::uint8_t why)
{
    std::string text;
    for (WhyWord const& entry : WHY_WORDS)
        if (why & entry.bit)
        {
            if (!text.empty())
                text += '+';
            text += entry.word;
        }
    return text.empty() ? "-" : text;
}

// The bits of a text as WhyText writes it; 0 for an unknown word
inline std::uint8_t WhyFrom(std::string_view text)
{
    std::uint8_t why = 0;
    while (!text.empty())
    {
        std::size_t const plus = text.find('+');
        std::string_view const word = text.substr(0, plus);
        auto const entry = std::find_if(WHY_WORDS.begin(), WHY_WORDS.end(),
                                        [word](WhyWord const& candidate) { return candidate.word == word; });
        if (entry == WHY_WORDS.end())
            return 0;
        why |= entry->bit;
        text = plus == std::string_view::npos ? std::string_view() : text.substr(plus + 1);
    }
    return why;
}
}  // namespace FightListRules

#endif
