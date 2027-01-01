/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FLIGHTGATERULES_H
#define _PLAYERBOT_FLIGHTGATERULES_H

#include <span>

#include "../../Bot/Engine/Table/SpecTable.h"
#include "AwarenessRules.h"

// The flight's gate over the spec tables' rows (AS12a, AS12b). Apart from AwarenessRules.h so that the picture's
// rules stay std only and the spec table stays out of the planner header's include closure (improvement CS37).
// Game-free for the selftest (tests/awareness-rules-selftest.cpp)
namespace AwarenessRules
{
// AS12a (AS.28): a spec-table row as the flight's gate reads it. `castTime`: its spell has a cast time or is
// channelled; it fails while the layer moves the bot, and such tools come in a later step
struct FlightGateRow
{
    spec::Kind kind = spec::Kind::Filler;
    spec::Purpose purpose = spec::Purpose::Close;
    spec::HealScope scope = spec::HealScope::One;
    bool castTime = false;
};

// Whether the gate reads the row. A tool cast first before a fight is due before it alone: its row makes the tool no
// attack in a flight. A small defence's row stands in arenas only, where the enemies are players and nobody flees: it
// opens no flight to its tool
constexpr bool FlightGateReads(spec::Row const& row) { return !spec::IsHoldFirst(row) && !spec::IsSmallDefence(row); }

// Whether a row's action may run: always outside a flight; during one only an instant tool of AS.28's four purposes:
// survive (a defensive; a heal of the bot: scope Self, or of one whose target is the bot itself), get away (a move
// tool of purpose Escape), hinder (a control row), get free (a move tool of purpose Free: its own mask and rule decide
// when a hold is worth breaking, CF.210). Attacks, taunts and the pet's rows stay refused
constexpr bool FlightRowPasses(FleeMoments const& moments, FlightGateRow const& row, bool healsBot)
{
    if (!moments.fleeing)
        return true;
    if (row.castTime)
        return false;
    switch (row.kind)
    {
        case spec::Kind::Defensive:
        case spec::Kind::Shed:  // CF.253: a threat shed is a defensive's kind of tool
        case spec::Kind::Control:
            return true;
        case spec::Kind::MoveTool:
            return row.purpose == spec::Purpose::Escape || (row.purpose == spec::Purpose::Free);
        case spec::Kind::Heal:
            return row.scope == spec::HealScope::Self || (row.scope == spec::HealScope::One && healsBot);
        default:
            return false;
    }
}

// AS12b (AS.36, tentative; the one list to change): the kinds that strike or attack. A name with one of them is
// refused in a flight, whatever its other rows
constexpr bool FlightAttackKind(spec::Kind kind)
{
    switch (kind)
    {
        case spec::Kind::Builder:
        case spec::Kind::Spender:
        case spec::Kind::Filler:
        case spec::Kind::Opener:
        case spec::Kind::Aoe:
        case spec::Kind::Proc:
        case spec::Kind::Cooldown:
        case spec::Kind::Redirect:  // as a Cooldown row of use Threat was refused
        case spec::Kind::Taunt:
        case spec::Kind::Pet:
        case spec::Kind::Interrupt:
            return true;
        default:
            return false;
    }
}

// An action's name may stand for several rows (the cat's dash closes in and escapes; Hand of Freedom dispels a party
// member and frees the bot). AS12b (AS.36, tentative): during a flight it passes when one of its rows passes and none
// of them is an attack kind, so a gap closer's or an attack's name never slips through; no row: refused
constexpr bool FlightNamePasses(FleeMoments const& moments, std::span<FlightGateRow const> rows, bool healsBot)
{
    if (!moments.fleeing)
        return true;
    bool passes = false;
    for (FlightGateRow const& row : rows)
    {
        if (FlightAttackKind(row.kind))
            return false;
        passes = passes || FlightRowPasses(moments, row, healsBot);
    }
    return passes;
}
}  // namespace AwarenessRules

#endif
