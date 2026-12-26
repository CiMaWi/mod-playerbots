/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CombatStrategy.h"

#include "CastVetoRules.h"
#include "EstimatedLifetimeValue.h"
#include "GenericSpellActions.h"
#include "Playerbots.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Strategy.h"

void CombatStrategy::InitMultipliers(std::vector<Multiplier*>& multipliers)
{
    for (Multiplier* multiplier : multipliers)
        if (multiplier->getName() == "cast veto")
            return;
    multipliers.push_back(new CastVetoMultiplier(botAI));
}

float CastVetoMultiplier::GetValue(Action* action)
{
    CastSpellAction* cast = dynamic_cast<CastSpellAction*>(action);
    if (!cast)
        return 1.0f;

    Unit* target = action->GetTarget();
    if (!target || !target->IsAlive() || target != AI_VALUE(Unit*, "current target") || !bot->IsHostileTo(target))
        return 1.0f;

    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(AI_VALUE2(uint32, "spell id", cast->getSpell()));
    if (!spellInfo)
        return 1.0f;

    bool const channel = spellInfo->IsChanneled();
    bool const areaAtPlace = (spellInfo->Targets & (TARGET_FLAG_DEST_LOCATION | TARGET_FLAG_SOURCE_LOCATION)) != 0;
    uint32 const castMs = channel || areaAtPlace ? 0 : spellInfo->CalcCastTime(bot);
    if (!castMs)
        return 1.0f;

    float const lifeS = EstimatedLifeSeconds(botAI, target, true);
    return CastVeto::Value(CastVeto::Vetoes(castMs, channel, areaAtPlace, lifeS));
}

void CombatStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(
        new TriggerNode(
            "enemy out of spell",
            {
                NextAction("reach spell", ACTION_HIGH)
            }
        )
    );
    // drop target relevance 99 (lower than Worldpacket triggers)
    triggers.push_back(
        new TriggerNode(
            "invalid target",
            {
                NextAction("drop target", 99)
            }
        )
    );
    triggers.push_back(
        new TriggerNode(
            "mounted",
            {
                NextAction("check mount state", 54)
            }
        )
    );
    triggers.push_back(
        new TriggerNode(
            "not facing target",
            {
                NextAction("set facing", ACTION_MOVE + 7)
            }
        )
    );
    // PvP targets VG24: an enemy's totem, while the bot can do nothing to its own target
    triggers.push_back(new TriggerNode("totem to strike", {NextAction("strike totem", ACTION_HIGH + 9)}));
    // AX.4: a chosen fight that did not begin. Above the rotation and the reach of the role, below heals and flight
    triggers.push_back(new TriggerNode(
        "chosen not begun", {NextAction("reach melee", ACTION_HIGH + 3), NextAction("melee", ACTION_HIGH + 2)}));
    // CF.306: the pet follows the bot's attack, never against a stay, a passive stance or a follow on its way
    // (PetRules::Orders); CF.307 (3): its autocasts follow the rule's inputs. Above the rotation, or it never runs.
    // Not "pet attack": the chat command's trigger and action of that name replace these in the shared tables
    triggers.push_back(new TriggerNode("pet should attack", {NextAction("pet attack target", ACTION_HIGH + 5)}));
    triggers.push_back(new TriggerNode("pet autocast", {NextAction("toggle pet spell", ACTION_HIGH + 5)}));
}

TankFaceStrategy::TankFaceStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

std::vector<NextAction> TankFaceStrategy::getDefaultActions()
{
    return {
        NextAction("tank face", ACTION_MOVE)
    };
}

void TankFaceStrategy::InitTriggers(std::vector<TriggerNode*>& /*triggers*/)
{
}

std::vector<NextAction> CombatFormationStrategy::getDefaultActions()
{
    return {
        NextAction("combat formation move", ACTION_NORMAL)
    };
}
