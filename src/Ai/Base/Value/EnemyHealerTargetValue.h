/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ENEMYHEALERTARGETVALUE_H
#define PLAYERBOTS_ENEMYHEALERTARGETVALUE_H

#include <string>

#include "NamedObjectContext.h"
#include "ObjectGuid.h"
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

// The EnemyHealer row's unit: the tool's pick when it is not the bot's target; where the Interrupt tactic is on, the
// tactic's own choice (CF.129)
class EnemyHealerTargetValue : public UnitCalculatedValue, public Qualified
{
public:
    EnemyHealerTargetValue(PlayerbotAI* botAI) : UnitCalculatedValue(botAI, "enemy healer target") {}

protected:
    Unit* Calculate() override;

private:
    // G5b: the best interrupt target of the fight's enemies (ArenaInterrupt::Score), kept Interrupt.HealerCacheMs
    Unit* BestInterruptTarget(std::string const& spell);

    ObjectGuid bestGuid;
    uint32 bestUntilMs = 0;
};

// G4e: the bot's focus target (BotTactics::GetFocusTarget, picked at its checks), resolved from its guid at every read;
// none while the FocusTarget tactic is off
class FocusTargetValue : public UnitCalculatedValue
{
public:
    FocusTargetValue(PlayerbotAI* botAI) : UnitCalculatedValue(botAI, "focus target") {}

protected:
    Unit* Calculate() override;
};

#endif
