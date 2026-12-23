/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BotSkill.h"

#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Timer.h"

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
    // Its answers are the bot's own draws: copies of one template must not press in the same tick
    uint64 const own = bot ? bot->GetGUID().GetCounter() : 0;
    reactions.SetSkill(profile, own);
    uint8 const speed = skill == 0 ? 0 : profile.attributes.Get(BotAttribute::Speed);
    hesitation = Pace::ComputeHesitation(own, speed, config.SkillGate.CurveExponent);
    pace = Pace::State();
    Pace::BeginFight(pace, getMSTime());
}

bool BotSkill::Full() const
{
    if (botAI->GetPvpSkill() == 0)
        return true;

    if (PveFullAbility())
        return true;

    return botAI->IsSkillExempt();
}

bool BotSkill::Uses(Choice const& choice, uint64 occasion) const
{
    // The scope first: it costs less than Full, and full ability does not open it
    TacticContext const context = botAI->GetTacticContext();
    if (!ScopeAllows(choice.scope, context))
        return false;

    ChoiceBot asker;
    asker.skill = botAI->GetPvpSkill();
    asker.knowledge = profile.attributes.Get(BotAttribute::Knowledge);
    asker.discipline = profile.attributes.Get(BotAttribute::Discipline);
    asker.botGuid = bot->GetGUID().GetCounter();
    asker.drawGuid = attributeTemplate ? attributeTemplate : asker.botGuid;
    asker.knowledgeSpread = sPlayerbotAIConfig.SkillGate.KnowledgeSpread;
    asker.curveExponent = sPlayerbotAIConfig.SkillGate.CurveExponent;
    return ChoiceAnswer(choice, asker, context, Full(), occasion);
}

bool BotSkill::PveFullAbility() const { return sPlayerbotAIConfig.Skill.FullAbilityInPvE && !botAI->IsPvpFight(); }

float BotSkill::GetEffectiveSkillReactFactor(bool stretchOff) const
{
    // In the natural cadence's contexts the reaction carries the skill, unless Natural.Cadence.SkillStretch keeps the
    // stretch (G6d-a)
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
