/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "HealthTriggers.h"

#include "Awareness.h"
#include "Engine.h"
#include "FoodActions.h"
#include "PartyMemberToHeal.h"
#include "Playerbots.h"
#include "UpkeepRules.h"

bool RestToFullTrigger::IsActive()
{
    Player* bot = botAI->GetBot();
    uint32 const maxMana = bot->GetMaxPower(POWER_MANA);
    float const mana = maxMana ? Upkeep::REST_FULL_PERCENT * static_cast<float>(bot->GetPower(POWER_MANA)) /
                                     static_cast<float>(maxMana)
                               : -1.0f;
    bool const wasResting = _resting || _healFirst;
    _healFirst = Upkeep::HealFirstGoesOn(_healFirst, bot->GetHealthPct(), RestToFullAction::HealFirstOver(botAI, bot));
    _resting = Upkeep::RestGoesOn(_resting, bot->GetHealthPct(), mana, !bot->IsAlive(), sPlayerbotAIConfig.LowHealth,
                                  sPlayerbotAIConfig.MediumMana);
    // AU.26: a rest to full is not walking time
    bool const rests = _resting || _healFirst;
    Awareness::NoteRestToFull(botAI, rests);
    // the rest's end ends its trace: the next rest writes its causes again
    if (wasResting && !rests)
        _trace = HoldTrace();
    // PW21 (planner-4), a trace: a rest short of mana whose action did not take the last tick names the one that did
    if (rests && maxMana && bot->GetPower(POWER_MANA) < maxMana)
        if (Engine const* const engine = botAI->GetCurrentEngine();
            engine && !engine->GetLastTried().empty() && engine->GetLastTried() != "rest to full")
            RestToFullAction::NoteHold(botAI, bot, "other:", engine->GetLastTried());
    // World PvP WP68: away from the player first
    return rests && !Awareness::WalksFromPlayer(botAI);
}

bool HealthInRangeTrigger::IsActive()
{
    return ValueInRangeTrigger::IsActive() && !AI_VALUE2(bool, "dead", GetTargetName());
}

float HealthInRangeTrigger::GetValue() { return AI_VALUE2(uint8, "health", GetTargetName()); }

// The patient's urgency from the pick's own facts (CF.270): its effective tier's triggers fire, a found patient is
// alive (the dead test's guard)
float PartyMemberLowHealthTrigger::GetValue()
{
    if (!_heal)
        _heal = dynamic_cast<PartyMemberToHeal*>(context->GetValue<Unit*>(GetTargetName()));
    if (!_heal)
        return 100.0f;
    _heal->Get();
    return _heal->Facts().urgency;
}

bool PartyMemberLowHealthTrigger::IsActive()
{
    float const urgency = GetValue();
    return _heal && _heal->Facts().found && urgency < maxValue && urgency >= minValue;
}

bool PartyMemberDeadTrigger::IsActive() { return GetTarget(); }

bool CombatPartyMemberDeadTrigger::IsActive() { return GetTarget(); }

bool DeadTrigger::IsActive() { return AI_VALUE2(bool, "dead", GetTargetName()); }

bool AoeHealTrigger::IsActive() { return AI_VALUE2(uint8, "aoe heal", type) >= count; }

bool HealerLowManaTrigger::IsActive()
{
    Unit* target = GetTarget();
    if (!target)
        return false;

    return target->GetPowerPct(POWER_MANA) < sPlayerbotAIConfig.LowMana;
}

bool AoeInGroupTrigger::IsActive()
{
    int32 member = botAI->GetNearGroupMemberCount();
    int threshold = member * 0.5;
    if (member <= 5)
        threshold = 3;
    else if (member <= 10)
        threshold = std::min(threshold, 5);
    else if (member <= 25)
        threshold = std::min(threshold, 10);
    else
        threshold = std::min(threshold, 15);

    if (AI_VALUE2(uint8, "aoe heal", type) < threshold)
        return false;
    // Below five members a dying one is healed first; larger parties keep their tables' order (KC.264)
    return member >= 5 || !PartyMemberToHeal::PatientCritical(botAI);
}
