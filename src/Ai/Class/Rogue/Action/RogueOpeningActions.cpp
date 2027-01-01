/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RogueOpeningActions.h"

#include "Awareness.h"
#include "Playerbots.h"
#include "RogueFinishingActions.h"
#include "RogueOpeningRules.h"
#include "RogueSapRules.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "World.h"

Unit* SapTargetValue::Calculate()
{
    Unit* target = AI_VALUE(Unit*, "current target");
    uint32 const spellId = AI_VALUE2(uint32, "spell id", "sap");
    SpellInfo const* spell = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    if (!target || !spell)
        return nullptr;

    // The neighbour the bot promised to hold first (awareness-5 AX7d3), before the nearest one that joins
    if (std::uint64_t const guid = Awareness::PromisedHold(botAI, spellId))
        if (Unit* const promised = botAI->GetUnit(ObjectGuid(guid)))
            return promised;

    float const assistRadius = sWorld->getFloatConfig(CONFIG_CREATURE_FAMILY_ASSISTANCE_RADIUS);
    Unit* pick = nullptr;
    float pickYards = 0.0f;
    for (ObjectGuid const& guid : AI_VALUE(GuidVector, "possible targets no los"))
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsCreature() || unit->IsControlledByPlayer())
            continue;

        rogue::SapRules::Near facts;
        facts.creature = true;
        facts.alive = unit->IsAlive();
        facts.enemy = bot->IsValidAttackTarget(unit);
        facts.fighting = unit->IsInCombat();
        facts.held = unit->HasBreakableByDamageCrowdControlAura();
        facts.sappable = spell->CheckTargetCreatureType(unit);
        facts.isTarget = unit == target;
        facts.toTarget = unit->GetDistance(target);
        if (!rogue::SapRules::Joins(facts, assistRadius))
            continue;

        float const yards = bot->GetDistance(unit);
        if (!pick || yards < pickYards)
        {
            pick = unit;
            pickYards = yards;
        }
    }
    return pick;
}

Value<Unit*>* CastSapAction::GetTargetValue() { return context->GetValue<Unit*>("sap target"); }

bool CastSapAction::isUseful()
{
    Unit* target = AI_VALUE(Unit*, "current target");
    return target && rogue::SapRules::Due(target->IsInCombatWith(bot)) && CastSpellAction::isUseful();
}

bool CastSliceAndDiceAction::isUseful()
{
    Unit* target = AI_VALUE(Unit*, "current target");
    return !rogue::EnergyIsOpeners(target && target->IsPlayer(), bot->HasStealthAura()) &&
           CastMeleeSpellAction::isUseful();
}

ReachSapTargetAction::ReachSapTargetAction(PlayerbotAI* botAI)
    : ReachTargetAction(botAI, "reach sap target", sPlayerbotAIConfig.MeleeDistance)
{
    permission = false;
    melee = true;
}
