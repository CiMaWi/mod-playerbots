/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BotReactions.h"

#include "BotSkillProfile.h"
#include "PlayerbotAIConfig.h"
#include "ReactionParams.h"

void BotReactions::SetSkill(BotSkillProfile const& profile, uint64 guid)
{
    ring = SkillReaction::Ring();
    bot.Guid = guid;
    bot.State = profile.reactionState;
    bot.Types = profile.reactionTypes;
    bot.MissPercent = profile.noticeMissPercent;
    bot.Speed = profile.attributes.Get(BotAttribute::Speed);
    bot.CurveExponent = sPlayerbotAIConfig.SkillGate.CurveExponent;
}

SkillReaction::Event& BotReactions::Open(SkillReaction::Key const& key, uint32 nowMs)
{
    return SkillReaction::Open(ring, bot, REACTION_PARAMS, key, nowMs);
}

void BotReactions::Add(SkillReaction::Event& event, SkillReaction::Additions const& additions, uint32 nowMs)
{
    SkillReaction::Add(ring, event, bot, REACTION_PARAMS, additions, nowMs);
}

uint32 BotReactions::DrawMs(SkillReaction::Key const& key) const
{
    return SkillReaction::DrawMs(bot, REACTION_PARAMS, key);
}

uint32 BotReactions::HandsMs(SkillReaction::Key const& key, HoldEnd::Kind kind) const
{
    return HoldEnd::WaitMs(bot, REACTION_PARAMS, key, kind);
}

void BotReactions::Ended(SkillReaction::Event& event, uint32 goneMs, uint32 barEndMs)
{
    SkillReaction::Ended(event, bot, REACTION_PARAMS, goneMs, barEndMs);
}
