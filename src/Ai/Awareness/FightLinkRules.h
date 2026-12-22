/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FIGHTLINKRULES_H
#define _PLAYERBOT_FIGHTLINKRULES_H

#include <cstdint>

// Whom a unit fights, as a player at the bot's place can tell (open-world fights VW1). A caster that never swings has
// no victim: whom it casts at tells, and between its casts the target it has selected, which a client shows. A
// selection outlives a fight and may rest on somebody the unit does not mean, so alone it says nothing: it needs a
// hostile act behind it. Game-free for the selftest (tests/awareness-rules-selftest.cpp); 0 is nobody
namespace FightLinkRules
{
struct LinkFacts
{
    bool player = false;  // a player; a pet and a creature go by their victim alone
    bool inCombat = false;
    std::uint64_t victim = 0;
    // The unit target of the harmful spell on its cast bar, where that is a foe (a player or a player's unit that lives
    // and may be attacked). The engine puts a caster in combat only when the spell goes off
    std::uint64_t castsAt = 0;
    std::uint64_t selected = 0;
    bool selectedIsFoe = false;
    // It is in PvP combat with the selected unit, where the bot can know it
    bool reference = false;
};

// The cast goes first, then the selection, then the victim: a caster's victim may be left from an earlier swing. A
// selected creature does not count, a player who fights creatures goes by the victim
constexpr std::uint64_t FightsWhom(LinkFacts const& facts)
{
    if (facts.player && facts.castsAt)
        return facts.castsAt;
    if (facts.player && facts.inCombat && facts.selected && facts.selectedIsFoe && facts.reference)
        return facts.selected;
    return facts.victim;
}

// Whether a unit already in PvP combat with the bot attacks it: it strikes the bot's side or has the bot or its pet
// selected. Either is enough: one that swings at the bot while it selects another still attacks it
constexpr bool Threatens(bool strikesSide, std::uint64_t selected, std::uint64_t bot, std::uint64_t pet)
{
    return strikesSide || (selected != 0 && (selected == bot || selected == pet));
}
}  // namespace FightLinkRules

#endif
