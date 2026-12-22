/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FIGHTLINKRULES_H
#define _PLAYERBOT_FIGHTLINKRULES_H

#include <cstdint>

// Whom a unit fights, as a player at the bot's place can tell (open-world fights VW1). A caster that never swings has
// no victim: its selected target, which a client shows, tells. A selection outlives a fight and may rest on somebody
// the unit does not mean, so alone it says nothing: it needs a hostile act behind it. Game-free for the selftest
// (tests/awareness-rules-selftest.cpp); 0 is nobody
namespace FightLinkRules
{
// What shows that a unit is hostile to another one
struct HostileActs
{
    bool reference = false;  // the two are in PvP combat with each other, where the bot can know it
    bool victim = false;     // the other one is its victim
    bool cast = false;       // a harmful spell on its cast bar while the other one is its selected target
};

constexpr bool Hostile(HostileActs const& acts) { return acts.reference || acts.victim || acts.cast; }

struct LinkFacts
{
    bool player = false;  // a player; a pet and a creature go by their victim alone
    bool inCombat = false;
    std::uint64_t victim = 0;
    std::uint64_t selected = 0;
    // The selected unit is a player or a player's unit, lives, and the two may attack each other
    bool selectedIsFoe = false;
    HostileActs acts;  // towards the selected unit
};

// The selection goes before the victim: a caster's victim may be left from an earlier swing. A selected creature does
// not count, a player who fights creatures goes by the victim
constexpr std::uint64_t FightsWhom(LinkFacts const& facts)
{
    bool const bySelection =
        facts.player && facts.inCombat && facts.selected != 0 && facts.selectedIsFoe && Hostile(facts.acts);
    return bySelection ? facts.selected : facts.victim;
}

// Whether a unit already in PvP combat with the bot attacks it: it strikes the bot's side or has the bot or its pet
// selected. Either is enough: one that swings at the bot while it selects another still attacks it
constexpr bool Threatens(bool strikesSide, std::uint64_t selected, std::uint64_t bot, std::uint64_t pet)
{
    return strikesSide || (selected != 0 && (selected == bot || selected == pet));
}
}  // namespace FightLinkRules

#endif
