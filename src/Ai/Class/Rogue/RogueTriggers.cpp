/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RogueTriggers.h"

#include <algorithm>

#include "BotSkill.h"
#include "ComboFinishRules.h"
#include "EstimatedLifetimeValue.h"
#include "GenericTriggers.h"
#include "Playerbots.h"
#include "RogueOpeningRules.h"
#include "ServerFacade.h"
#include "SpecRowTrigger.h"
#include "SpellAuras.h"

namespace
{
constexpr uint32 SPELL_HUNGER_FOR_BLOOD = 51662;
constexpr uint32 SPELL_HUNGER_FOR_BLOOD_AURA = 63848;
// Hunger for Blood is renewed in its last 5 s (upstream's HFB_REFRESH_EARLY_MS)
constexpr int32 HUNGER_FOR_BLOOD_RENEW_MS = 5 * IN_MILLISECONDS;
}  // namespace

bool RuptureForHungerTrigger::IsActive()
{
    // Nobody bleeds a target for a buff that is overlooked (VS18a)
    if (!bot->HasSpell(SPELL_HUNGER_FOR_BLOOD) || botAI->GetBotSkill().Overlooks(Overlook::Kind::Upkeep))
        return false;

    Aura const* hunger = bot->GetAura(SPELL_HUNGER_FOR_BLOOD_AURA, bot->GetGUID());
    if (hunger && hunger->GetDuration() > HUNGER_FOR_BLOOD_RENEW_MS)
        return false;

    Unit* target = AI_VALUE(Unit*, "current target");
    if (!target || !target->IsAlive() || target->HasAuraState(AURA_STATE_BLEEDING))
        return false;

    return AI_VALUE2(uint8, "combo", "current target") > 0;
}

// bool AdrenalineRushTrigger::isPossible()
// {
//     return !botAI->HasAura("stealth", bot);
// }

bool UnstealthTrigger::IsActive()
{
    if (!botAI->HasAura("stealth", bot))
        return false;

    if (!AI_VALUE2(bool, "moving", "self target"))
        return false;

    if (!AI_VALUE(uint8, "attacker count"))
        return true;

    return botAI->GetMaster() &&
           ServerFacade::instance().IsDistanceGreaterThan(AI_VALUE2(float, "distance", "group leader"), 10.0f) &&
           AI_VALUE2(bool, "moving", "group leader");
}

bool SecondOpeningTrigger::IsActive()
{
    if (!rogue::OpensAgain(bot->GetHealthPct(), true))
        return false;
    return std::ranges::any_of(bot->getAttackers(), [](Unit const* attacker) { return attacker->IsPlayer(); });
}

bool FinishingStunTrigger::IsActive()
{
    Unit* const target = AI_VALUE(Unit*, "current target");
    return target && target->IsPlayer() && AI_VALUE2(uint8, "combo", "current target") >= rogue::STUN_POINTS &&
           !target->HasUnitState(UNIT_STATE_CONTROLLED) &&
           target->GetDiminishing(DIMINISHING_CONTROLLED_STUN) < DIMINISHING_LEVEL_3;
}

KnivesNotDueTrigger::KnivesNotDueTrigger(PlayerbotAI* botAI)
    : Trigger(botAI, "knives not due"),
      // the count of KnivesRow
      knives(KindRule::Area(botAI, "fan of knives", spec::Centre::Self, 3))
{
}

bool KnivesNotDueTrigger::IsActive() { return !botAI->HasStrategy("aoe", BOT_STATE_COMBAT) || !knives->IsActive(); }

bool SlicePointsTrigger::IsActive()
{
    Unit* const target = AI_VALUE(Unit*, "current target");
    // Stealthed before a player, the energy is the opener's
    if (target && target->IsPlayer() && bot->HasStealthAura())
        return false;
    ComboFinishRules::SliceFacts facts;
    facts.hasTarget = target != nullptr;
    if (target)
    {
        facts.player = target->IsPlayer();
        facts.comboPoints = AI_VALUE2(uint8, "combo", "current target");
        facts.finishPoints = rogue::FINISH_POINTS;
        facts.enemies = AI_VALUE(uint8, "attacker count");
        facts.level = bot->GetLevel();
        facts.lifeS = EstimatedLifeSeconds(botAI, target);
    }
    return ComboFinishRules::SliceWorth(facts);
}

bool RuptureLifeTrigger::IsActive()
{
    Unit* const target = AI_VALUE(Unit*, "current target");
    return target && ComboFinishRules::RuptureWorth(target->IsPlayer(), EstimatedLifeSeconds(botAI, target));
}
