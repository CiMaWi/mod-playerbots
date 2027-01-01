/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_DISTANCESTRATEGY_H
#define _PLAYERBOT_DISTANCESTRATEGY_H

#include <string>
#include <vector>

#include "Strategy.h"

class PlayerbotAI;

// Open-world fights (VW13, VW14): the distance to an enemy player that suits the bot's way to fight, by its instant
// tools, one rule for all classes. "attacker at hand" -> "hold off" (HoldOffAction.h) for who fights from a distance,
// below the defensives that save a life now and above everything else; "enemy keeps away" -> "keep at hand"
// (KeepAtHandAction.h) for who fights at hand, below its interrupts. Every bot has it. In
// battlegrounds and arenas both answer only where a test side switched them on (Tune.h, hold.off and keep.near), but
// "hold off" also in arenas while nobody in the match is known to heal. Beside a healer an arena's healers and ranged
// damage dealers have "attacker unslowed" -> "hold off slow" instead: slows and roots only
class DistanceStrategy : public Strategy
{
public:
    DistanceStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
    std::string const getName() override { return "distance"; }
};

#endif
