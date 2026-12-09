/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ENGAGETARGETVALUE_H
#define PLAYERBOTS_ENGAGETARGETVALUE_H

#include "Value.h"

class PlayerbotAI;
class Unit;

// Questing-3 QT35 (QT.22): the enemy the bot is about to engage, whoever chose the fight, which a stealth opener asks
// for: an enemy player's attack, else the target the running status holds (the quest executor's pursuit, the gather
// status's creature), else grind's pick, else the dps target (a group's or a battleground's fight). O(1): one guid and
// the values it falls back to
class EngageTargetValue : public UnitCalculatedValue
{
public:
    EngageTargetValue(PlayerbotAI* botAI, std::string const name = "engage target")
        : UnitCalculatedValue(botAI, name, 1)
    {
    }

    Unit* Calculate() override;
};

#endif
