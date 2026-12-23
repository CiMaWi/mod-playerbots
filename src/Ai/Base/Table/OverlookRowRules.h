/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_OVERLOOKROWRULES_H
#define PLAYERBOTS_OVERLOOKROWRULES_H

#include <algorithm>
#include <iterator>
#include <string_view>

#include "Overlook.h"
#include "SpecTable.h"

// Which consideration a table row stands for (skill-reaction VS18a), read from its kind, subject and terms. A bot that
// overlooks it plays its next-best row, so a row is left out only where another button remains for the moment. Pure:
// the selftest `overlook` walks every row of every class
namespace OverlookRowRules
{
// The registered triggers a Spender row waits for that are no chance to see: the leave to spend at all, the bot's
// place, a reason to wait, an answer to a cast (it has the reaction's delay) or the only finisher of the moment.
// Without their rows a bot would stand with nothing to press (Shadow's whole rotation asks "damage mana")
inline constexpr std::string_view NO_CHANCE[] = {
    "damage mana",        "healer should attack", "healer should attack and not blanketing",
    "enemy within melee", "no gargoyle due",      "long target life",
    "earth slot free",    "cast to ground",       "ferocious bite time",
};

// A term that says a moment has come. Costs (combo points, power) and what must not be there are no such term
constexpr bool IsChance(spec::Term const& term)
{
    switch (term.atom)
    {
        case spec::Atom::None:
        case spec::Atom::PowerAtLeast:
        case spec::Atom::PowerBelow:
        case spec::Atom::Combo:
        case spec::Atom::Lacks:
        case spec::Atom::TargetLacks:
        case spec::Atom::Solo:
        case spec::Atom::Grouped:
        case spec::Atom::CastAtMe:
            return false;
        case spec::Atom::Trigger:
            return std::find(std::begin(NO_CHANCE), std::end(NO_CHANCE), term.name) == std::end(NO_CHANCE);
        default:
            return true;
    }
}

constexpr bool HasTerm(spec::Row const& row, spec::Atom atom)
{
    for (std::uint8_t i = 0; i < row.whenCount; ++i)
        if (row.when[i].atom == atom)
            return true;
    return false;
}

// The area rows that are the tank's taunts: nobody overlooks that the enemies run to the others
inline constexpr std::string_view AREA_TAUNTS[] = {"challenging roar", "challenging shout"};

// The consideration without which the row is not seen
constexpr Overlook::Kind OfRow(spec::Row const& row)
{
    switch (row.kind)
    {
        case spec::Kind::Proc:
            return Overlook::Kind::Proc;
        case spec::Kind::Renewal:
            // a ward against the cast at the bot is an answer, with the reaction's own delay
            if (HasTerm(row, spec::Atom::CastAtMe))
                return Overlook::Kind::None;
            return row.subject == spec::Subject::Target || row.subject == spec::Subject::TargetMine ||
                           row.subject == spec::Subject::Attacker
                       ? Overlook::Kind::Refresh
                       : Overlook::Kind::Upkeep;
        case spec::Kind::Cooldown:
            return row.use == spec::CooldownUse::Damage ? Overlook::Kind::Cooldown : Overlook::Kind::None;
        case spec::Kind::Aoe:
            return std::find(std::begin(AREA_TAUNTS), std::end(AREA_TAUNTS), row.action) == std::end(AREA_TAUNTS)
                       ? Overlook::Kind::Area
                       : Overlook::Kind::None;
        case spec::Kind::Spender:
            // a button for the bot's own low health is a heal (the paladins' under Divine Shield)
            if (HasTerm(row, spec::Atom::HealthBelow))
                return Overlook::Kind::None;
            return std::any_of(row.when.begin(), row.when.begin() + row.whenCount, IsChance) ? Overlook::Kind::Situation
                                                                                             : Overlook::Kind::None;
        default:
            return Overlook::Kind::None;
    }
}

// A row whose own rule can keep a ready cooldown (Overlook::Kind::Keep). The rule holds big spells only
// (CombatRecord::BigCooldown), which the table does not say
constexpr bool Keeps(spec::Row const& row)
{
    return row.kind == spec::Kind::Cooldown && row.use == spec::CooldownUse::Damage && row.instead.empty();
}
}  // namespace OverlookRowRules

#endif
