/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ENEMYHEALERTARGETVALUE_H
#define PLAYERBOTS_ENEMYHEALERTARGETVALUE_H

#include <string>

#include "NamedObjectContext.h"
#include "Value.h"

class PlayerbotAI;
class Unit;

// The cast a tool takes (combat-foundation CF15b, CF.125 (4)): one value per tool, qualified by the tool's spell, for
// both interrupt rows; the stoppable cast with enough left and no seen claim, by rank (GroupClaims::Pick)
class InterruptPickValue : public UnitCalculatedValue, public Qualified
{
public:
    InterruptPickValue(PlayerbotAI* botAI) : UnitCalculatedValue(botAI, "interrupt pick") {}

protected:
    Unit* Calculate() override;
};

// The EnemyHealer row's unit: the tool's pick when it is not the bot's target
class EnemyHealerTargetValue : public UnitCalculatedValue, public Qualified
{
public:
    EnemyHealerTargetValue(PlayerbotAI* botAI) : UnitCalculatedValue(botAI, "enemy healer target") {}

protected:
    Unit* Calculate() override;
};

#endif
