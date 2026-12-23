/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DISPELSTRATEGY_H
#define PLAYERBOTS_DISPELSTRATEGY_H

#include <string>
#include <vector>

#include "Action.h"
#include "Strategy.h"
#include "Trigger.h"
#include "Value.h"

class PlayerbotAI;
class Unit;

// The Dispel tactic (G5a, PLAN 3.15): "tactic dispel" goes into the combat engines of the cleansers (priest, paladin,
// shaman) while the Dispel tactic is enabled (AiFactory). Each part tests the tactic at run time.

// "dispel cc on party" -> "dispel cc on party" (ACTION_EMERGENCY: above the class cleanses and the heals)
class TacticDispelStrategy : public Strategy
{
public:
    TacticDispelStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
    std::string const getName() override { return "tactic dispel"; }
};

// The Dispel tactic is active and "party member cc to dispel" has a member: self first, then the partners (a loss
// of control before a root), a CC the bot's class removes, in range and sight (CcDispelPick, cached)
class DispelCcOnPartyTrigger : public Trigger
{
public:
    DispelCcOnPartyTrigger(PlayerbotAI* botAI) : Trigger(botAI, "dispel cc on party") {}

    bool IsActive() override;
};

// Casts the class's spell for the CC's dispel type on that member (a Dispel of the skill strategy's table); the
// harness counts cc.partnerDispel and tactics.partnerDispelMs for a partner
class DispelCcOnPartyAction : public Action
{
public:
    DispelCcOnPartyAction(PlayerbotAI* botAI) : Action(botAI, "dispel cc on party") {}

    bool Execute(Event event) override;
    bool isUseful() override;
    Unit* GetTarget() override;
};

// The member dispel cc on party frees (CcDispelPick's cached answer)
class PartyMemberCcToDispelValue : public UnitCalculatedValue
{
public:
    PartyMemberCcToDispelValue(PlayerbotAI* botAI) : UnitCalculatedValue(botAI, "party member cc to dispel") {}

    Unit* Calculate() override;
};

// The member whose CC the bot dispels now (nullptr outside the Dispel tactic; cached CC_DISPEL_REFRESH_MS)
Unit* CcDispelPick(PlayerbotAI* botAI);

#endif
