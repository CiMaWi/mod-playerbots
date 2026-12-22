/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BotSkill.h"

#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"

BotSkill::BotSkill(PlayerbotAI* botAI, Player* bot) : botAI(botAI), bot(bot) {}

void BotSkill::SetSkill(uint8 skill, uint8 firstRoll)
{
    PlayerbotAIConfig const& config = sPlayerbotAIConfig;
    // Called before the bot's first update (login) or on the world thread (GM commands, the harness, lab pins and
    // reapply): MapMgr::Update waits for the map threads before the commands and world scripts run, so no map thread
    // reads these values while they change.
    // The hashes' guid: the bot's own, or a lab copy's template (G0j-b); they never see the percentile
    uint64 const guid = attributeTemplate ? attributeTemplate : (bot ? bot->GetGUID().GetCounter() : 0);
    profile = ComputeBotSkillProfile(config.Skill, config.SkillAttributes, config.SkillGate, config.Tactics.Settings,
                                     config.NaturalReaction, skill, firstRoll, guid);
}

bool BotSkill::Full() const
{
    if (botAI->GetPvpSkill() == 0)
        return true;

    if (PveFullAbility())
        return true;

    return botAI->IsSkillExempt();
}

bool BotSkill::PveFullAbility() const { return sPlayerbotAIConfig.Skill.FullAbilityInPvE && !botAI->IsPvpFight(); }

float BotSkill::GetEffectiveSkillReactFactor(bool stretchOff) const
{
    // Where the natural cadence and reaction both run, the reaction model carries the skill, unless
    // Natural.Cadence.SkillStretch keeps the stretch (G6d-a)
    if (profile.reactFactor == 1.0f || !sPlayerbotAIConfig.Skill.ReactActive ||
        !SkillStretchApplies(stretchOff, sPlayerbotAIConfig.NaturalCadence.SkillStretch))
        return 1.0f;
    if (PveFullAbility())
        return 1.0f;
    return profile.reactFactor;
}

uint32 BotSkill::GetCheckStaggerMs() const
{
    return CheckStaggerMs(bot->GetGUID().GetCounter(), botAI->checkStaggerMs);
}
