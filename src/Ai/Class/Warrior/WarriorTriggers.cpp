/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WarriorTriggers.h"

#include "ChargeStanceRules.h"
#include "Playerbots.h"
#include "ReachRule.h"

namespace
{
constexpr uint32 SPELL_ENRAGED_REGENERATION = 55694;
constexpr uint32 SPELL_WARBRINGER = 57499;
constexpr uint32 SPELL_VIGILANCE = 50720;
constexpr uint32 SPELL_SHATTERING_THROW = 64382;
constexpr uint32 SPELL_DIVINE_SHIELD = 642;
constexpr uint32 SPELL_ICE_BLOCK = 45438;
constexpr uint32 SPELL_BLESSING_OF_PROTECTION = 41450;

constexpr float LONG_LIFE_SECONDS = 30.0f;

// charge: the bot's rank, 0 while it knows none
warrior::ChargeStanceRules::Facts ChargeFacts(Player* bot, uint32 charge)
{
    warrior::ChargeStanceRules::Facts facts;
    facts.knowsCharge = charge != 0;
    facts.warbringer = bot->HasTalent(SPELL_WARBRINGER, bot->GetActiveSpec());
    facts.cooling = charge && bot->HasSpellCooldown(charge);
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
    return bot->HasSpell(SPELL_ENRAGED_REGENERATION) && !bot->HasSpellCooldown(SPELL_ENRAGED_REGENERATION) &&
           !bot->HasAuraState(AURA_STATE_ENRAGE);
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
    if (!bot->HasSpell(SPELL_SHATTERING_THROW) || bot->HasSpellCooldown(SPELL_SHATTERING_THROW))
        return false;

    GuidVector enemies = AI_VALUE(GuidVector, "possible targets");

    for (ObjectGuid const& guid : enemies)
    {
        Unit* enemy = botAI->GetUnit(guid);
        if (!enemy || !enemy->IsAlive() || enemy->IsFriendlyTo(bot))
            continue;

        if (bot->IsWithinDistInMap(enemy, 25.0f) &&
            (enemy->HasAura(SPELL_DIVINE_SHIELD) || enemy->HasAura(SPELL_ICE_BLOCK) ||
             enemy->HasAura(SPELL_BLESSING_OF_PROTECTION)))
        {
            return true;
        }
    }

    return false;
}
