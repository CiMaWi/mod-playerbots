/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ConserveManaStrategy.h"

#include "GenericSpellActions.h"
#include "PartyMemberToHeal.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"

float HealerAutoSaveManaMultiplier::GetValue(Action* action)
{
    uint8 mana = bot->GetPowerPct(Powers::POWER_MANA);
    if (mana > sPlayerbotAIConfig.SaveManaThreshold)
        return 1.0f;
    CastHealingSpellAction* healingAction = dynamic_cast<CastHealingSpellAction*>(action);

    if (!healingAction)
        return 1.0f;

    Unit* target = healingAction->GetTarget();
    if (!target)
        return 1.0f;
    bool isTank = target->ToPlayer() ? PlayerbotAI::IsTank(target->ToPlayer()) : false;
    // The health the heal rows read: the pick's urgency (a member in danger counts one tier worse, CF.270). In danger
    // no heal is refused for mana (KC.263)
    PartyMemberToHeal* const pick = dynamic_cast<PartyMemberToHeal*>(healingAction->GetTargetValue());
    float const health = pick ? pick->Facts().urgency : target->GetHealthPct();
    if (health < sPlayerbotAIConfig.LowHealth)
        return 1.0f;
    // a tank has more health, so the same heal fills less of it
    float const estimate = isTank ? healingAction->estAmount / 1.5f : healingAction->estAmount;
    HealingManaEfficiency const refused =
        health >= sPlayerbotAIConfig.MediumHealth ? HealingManaEfficiency::MEDIUM : HealingManaEfficiency::LOW;
    return 100.0f - target->GetHealthPct() < estimate || healingAction->manaEfficiency <= refused ? 0.0f : 1.0f;
}

void HealerAutoSaveManaStrategy::InitMultipliers(std::vector<Multiplier*>& multipliers)
{
    multipliers.push_back(new HealerAutoSaveManaMultiplier(botAI));
}
