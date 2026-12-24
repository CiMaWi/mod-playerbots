/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FLEEATTACKERSACTION_H
#define _PLAYERBOT_FLEEATTACKERSACTION_H

#include <vector>

#include "FleeRules.h"
#include "MovementActions.h"
#include "Value.h"

class PlayerbotAI;

namespace FleeRules
{
struct Foe;
}

namespace Steering
{
struct FlightWay;
}

// The bot's flight from attacking enemy players ("flee flight"), reset when the bot dies; its stand ends with the
// fight episode (FleeRules::EpisodeEnd). The value holds the flight for the context's life (the trigger keeps a
// pointer)
class FleeFlightValue : public ManualSetValue<FleeRules::Flight&>
{
public:
    FleeFlightValue(PlayerbotAI* botAI) : ManualSetValue<FleeRules::Flight&>(botAI, data) {}

private:
    FleeRules::Flight data = FleeRules::Flight();
};

// The bot flees from the enemy players in PvP combat with it until the flight's outcome (FleeRules: escaped, cornered
// or bound; a Flee world-log row). It orders no move: it states what the bot runs from to the steering layer
// (FleeEntries.h, Steering::Source::PvpFlight), anew at each of its turns, and the layer takes the steps (world PvP
// WP63). The strategy that wants the flight holds a trigger that asks Due()
class FleeAttackersAction : public MovementAction
{
public:
    FleeAttackersAction(PlayerbotAI* botAI) : MovementAction(botAI, "flee attackers") {}

    bool isUseful() override;
    bool Execute(Event event) override;

    // For that trigger (O(1), the flight it holds); `wants`: the strategy's own reason to flee now (FleeRules::Due)
    static bool Due(PlayerbotAI* botAI, FleeRules::Flight const& flight, bool wants);

private:
    // The enemy players in PvP combat with the bot, nearest first (a pet stands for its owner, where he is; no totems)
    std::vector<Unit*> Pursuers() const;
    // The bot's own spells for its flight (FlightTools.h), pressed on the run; the fight_answer row
    void PressFlightTool(FleeRules::Flight const& flight, std::vector<Unit*> const& pursuers, uint32 nowMs);
    // The flight's tools against its pursuers (HinderRules.h), in its first moment and when one is on the bot again:
    // true while it holds the turn (the press, or the turn towards the pursuer); the fight_answer rows
    bool HinderPursuer(FleeRules::Flight& flight, std::vector<Unit*> const& pursuers, float nearestYards, uint32 nowMs);
    void End(FleeRules::Flight& flight, FleeRules::Outcome outcome, uint32 foes, float nearestYards, uint32 nowMs);
    // The way out of a bay, by one search of the mesh (FleeWay.h); `way` stays empty without one
    void WayRound(FleeRules::Foe const* foes, std::size_t count, Steering::FlightWay& way) const;
    // The flight's entries onto the layer, with its step at once: true while the layer moves the bot, false while it
    // may fight back where it stands
    bool Run(FleeRules::Flight& flight, std::vector<Unit*> const& pursuers, bool canMove, uint32 nowMs);
};

#endif
