/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_STEERINGSOURCERULES_H
#define _PLAYERBOT_STEERINGSOURCERULES_H

#include <algorithm>
#include <cstddef>

#include "SteeringRanks.h"
#include "SteeringRules.h"

// What the rank table's sources and the rule need of each other: the rank count the rule holds, and which raw movement
// orders the entries of the list refuse
namespace Steering
{
static_assert(static_cast<std::size_t>(Rank::Count) <= SteeringRules::RANKS_MAX, "the rule holds RANKS_MAX ranks");

// Whether only the fight's own sources hold entries, Fight, Shift and Stand, or none does (FP3): then the bot's own
// move, turn or stop goes through and the sources wait for it; beside any other source it is refused. A bot behind
// cover (StandHide) refuses it too: that walk would lead it out into the cast
inline bool OnlyFightSources(SteeringRules::List const& list)
{
    for (std::size_t i = 0; i < list.count; ++i)
        if (list.entries[i].rank == RankValue(Rank::StandHide))
            return false;
    return SteeringRules::OnlySources(list, FIGHT_SOURCES);
}

// Whether the bot flees by the layer, from creatures or from enemy players: the fight's sources give way to both, and
// neither looks for players to keep away from beside its own entries
inline bool HoldsFlight(SteeringRules::List const& list)
{
    return SteeringRules::Holds(list, SourceValue(Source::Flight)) ||
           SteeringRules::Holds(list, SourceValue(Source::PvpFlight));
}

// The wish for air where the bot is now (water-movement WM11b): `air` in the place of the breath's entry, whose lapse
// stays. Where air is not straight up the flight yields: a corner behind a fleeing bot would not draw it (AS.47)
inline void StateAir(SteeringRules::List& list, SteeringRules::Entry const& air, bool straight)
{
    std::size_t kept = 0;
    for (std::size_t i = 0; i < list.count; ++i)
    {
        SteeringRules::Entry entry = list.entries[i];
        if (!straight && entry.kind == SteeringRules::Kind::AwayFrom)
            continue;
        if (entry.source == SourceValue(Source::Breath))
        {
            std::uint32_t const endsAtMs = entry.endsAtMs;
            entry = air;
            entry.source = SourceValue(Source::Breath);
            entry.endsAtMs = endsAtMs;
        }
        list.entries[kept++] = entry;
    }
    list.count = kept;
}

// The entries the land rule takes: all but the levels, which it cannot read
inline std::size_t WithoutLevels(SteeringRules::List const& list, SteeringRules::Entry* out)
{
    auto const end = list.entries.begin() + static_cast<std::ptrdiff_t>(list.count);
    return static_cast<std::size_t>(std::copy_if(list.entries.begin(), end, out, [](SteeringRules::Entry const& entry)
                                                 { return entry.span != SteeringRules::Span::Height; }) -
                                    out);
}

inline bool IsWalk(Raw raw)
{
#ifdef STEERING_RULES_MUTANTS
    if (SteeringRules::mutant == SteeringRules::Mutant::OrderIsNoWalk)
        return raw == Raw::Move;
#endif
    return raw != Raw::Turn;
}

// The refusal by kind: SteeringRules::RefusesRaw, but an order goes before a hide. `hides`: the bot is behind cover,
// also in a step in which its place was shut and no entry says so
inline bool RefusesRaw(SteeringRules::List const& list, bool watching, Raw raw, bool hides = false)
{
    bool fightOnly = OnlyFightSources(list) && !hides;
    bool order = raw == Raw::Order;
#ifdef STEERING_RULES_MUTANTS
    order = order && SteeringRules::mutant != SteeringRules::Mutant::OrderRefused;
#endif
    fightOnly = fightOnly || (order && SteeringRules::OnlySources(list, FIGHT_SOURCES));
    return SteeringRules::RefusesRaw(SteeringRules::Active(list) || hides, watching, fightOnly);
}

// AZ20b: whether a raw order ends the stay of a bot that only stood (`stood`) and is let through: a walk of its own,
// for somebody has work for it again. A stop or a turn does not, nor any order while another source holds the bot too.
// The stay of a recovery and of a rest beside a player refuses every order as before
inline bool EndsStandStay(SteeringRules::List const& list, bool stood, Raw raw)
{
#ifdef STEERING_RULES_MUTANTS
    if (SteeringRules::mutant == SteeringRules::Mutant::StandHoldsOrder)
        return false;
#endif
    return stood && (raw == Raw::Own || raw == Raw::Order) && SteeringRules::Active(list) &&
           SteeringRules::OnlySources(list, SourceBit(Source::Recover));
}
}  // namespace Steering

#endif
