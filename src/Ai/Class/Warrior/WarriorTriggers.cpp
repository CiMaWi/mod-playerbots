/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WarriorTriggers.h"

#include "ChargeStanceRules.h"
#include "GroupClaimsBot.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "WarriorActions.h"

namespace
{
constexpr uint32 SPELL_ENRAGED_REGENERATION = 55694;
constexpr uint32 SPELL_WARBRINGER = 57499;
constexpr uint32 SPELL_VIGILANCE = 50720;
constexpr uint32 SPELL_SHATTERING_THROW = 64382;

constexpr float LONG_LIFE_SECONDS = 30.0f;

// charge: the bot's rank, 0 while it knows none
warrior::ChargeStanceRules::Facts ChargeFacts(Player* bot, uint32 charge)
{
    warrior::ChargeStanceRules::Facts facts;
    facts.knowsCharge = charge != 0;
    facts.warbringer = bot->HasTalent(SPELL_WARBRINGER, bot->GetActiveSpec());
    facts.cooling = charge && bot->GetSpellHistory()->HasCooldown(charge);
    facts.inCombat = bot->IsInCombat();
    return facts;
}
}  // namespace

bool BloodrageBuffTrigger::IsActive()
{
    return AI_VALUE2(uint8, "health", "self target") >= sPlayerbotAIConfig.MediumHealth &&
           AI_VALUE2(uint8, "rage", "self target") < 20;
}

bool EnrageWantedTrigger::IsActive()
{
    return bot->HasSpell(SPELL_ENRAGED_REGENERATION) &&
           !bot->GetSpellHistory()->HasCooldown(SPELL_ENRAGED_REGENERATION) && !bot->HasAuraState(AURA_STATE_ENRAGE);
}

bool ChargeStanceTrigger::IsActive()
{
    if (bot->IsInCombat() || bot->GetShapeshiftForm() == FORM_BATTLESTANCE)
        return false;
    return warrior::ChargeStanceRules::StanceDue(ChargeFacts(bot, AI_VALUE2(uint32, "spell id", "charge")), false,
                                                 AI_VALUE2(bool, "mounted", "self target"),
                                                 bot->GetPower(POWER_RAGE) / 10);
}

bool ChargeOverTrigger::IsActive()
{
    return warrior::ChargeStanceRules::ChargeOver(ChargeFacts(bot, AI_VALUE2(uint32, "spell id", "charge")));
}

bool VigilanceTrigger::IsActive()
{
    if (!bot->HasSpell(SPELL_VIGILANCE))
        return false;

    Group* group = bot->GetGroup();
    if (!group)
        return false;

    for (Player* member : ReachRule::MembersInReach(bot))
    {
        if (!member || member == bot || !member->IsAlive())
            continue;

        // The action casts Vigilance on dps, but the trigger fails if any party member has
        // Vigilance from the bot (so the player can have a bot cast Vigilance on any group member).
        if (member->HasAura(SPELL_VIGILANCE, bot->GetGUID()))
            return false;
    }

    return true;
}

bool LongTargetLifeTrigger::IsActive()
{
    return AI_VALUE2(float, "estimated lifetime", "current target") >= LONG_LIFE_SECONDS;
}

bool ShatteringThrowTrigger::IsActive()
{
    return bot->HasSpell(SPELL_SHATTERING_THROW) && !bot->GetSpellHistory()->HasCooldown(SPELL_SHATTERING_THROW) &&
           CastShatteringThrowAction::ImmuneEnemy(bot);
}

bool HeroicThrowFreeTrigger::IsActive()
{
    Unit* const target = AI_VALUE(Unit*, "current target");
    if (!target || !target->IsPlayer())
        return true;
    uint32 const heroicThrow = AI_VALUE2(uint32, "spell id", "heroic throw");
    return !GroupClaims::SilencesByTalent(sSpellMgr->GetSpellInfo(heroicThrow), bot);
}
