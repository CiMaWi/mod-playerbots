/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BOTSKILLPROFILE_H
#define _PLAYERBOT_BOTSKILLPROFILE_H

#include <array>
#include <optional>

#include "BotAttributes.h"
#include "NaturalReaction.h"
#include "SkillConfig.h"
#include "TacticGate.h"

// What a bot's hidden skill derives (BotSkill keeps one). Free of game types, so a selftest compiles it.
struct BotSkillProfile
{
    BotAttributeValues attributes = ComputeBotAttributes(BotAttributeParams(), SkillDistributionParams(), 0, 0, 0);
    TacticGateState tacticGate = ComputeTacticGate(TacticGateParams(), {}, 0, 0);
    ReactionState reactionState;
    ReactionTypeState reactionTypes;
    uint32 noticeMissPercent = 0;
};

// guid: the hashes' guid, the bot's own or a lab copy's template; style: its personality, if it has one
inline BotSkillProfile ComputeBotSkillProfile(SkillConfig const& skillConfig, BotAttributeParams const& attributeParams,
                                              TacticGateParams const& gateParams,
                                              std::array<TacticSettings, TACTIC_COUNT> const& tactics,
                                              ReactionParams const& reactionParams, uint8 skill, uint8 firstRoll,
                                              uint64 guid, std::optional<BotStyle> const& style = std::nullopt)
{
    BotSkillProfile profile;
    // The attributes from the skill and the guid (BotAttributes.h; with the defaults every ability is the skill).
    // DT.14: the learnable ones read the (grown) skill, the fixed ones the first roll (G6b; the skill without growth)
    SkillDistributionParams const distribution{skillConfig.DistributionUniform, skillConfig.Mean, skillConfig.Sd,
                                               skillConfig.Min, skillConfig.Max};
    profile.attributes = ComputeBotAttributes(attributeParams, distribution, skill, firstRoll, guid);
    // The tactic gate from the knowledge, discipline, grit and style attributes (skill 0: full ability)
    bool const styled = style && skill != 0;
    if (styled)
        SetStyle(profile.attributes, *style);

    TacticGateInputs inputs = AttributeGateInputs(attributeParams, profile.attributes, skill);
    if (styled)
        inputs.StyleMask = (1u << SKILL_STYLE_TRAIT_COUNT) - 1u;

    profile.tacticGate = ComputeTacticGate(gateParams, tactics, inputs, guid);
    // Speed carries the reaction draw; Focus D4's miss share
    uint8 const speed = profile.attributes.Get(BotAttribute::Speed);
    profile.reactionState = ComputeReactionState(reactionParams, speed, gateParams.CurveExponent);
    if (skill == 0)
        return profile;

    // 0 at 1, 1 at 99, bent by Playerbots.Skill.CurveExponent (1.0: the straight line, as before)
    float const focusPosition = SkillPosition(profile.attributes.Get(BotAttribute::Focus));
    float const exponent = gateParams.CurveExponent;
    // G0h3's prices from Speed, Wisdom, Focus, Dexterity, Foresight and Patience, also with the parts off
    ReactionTypeInputs typeInputs;
    typeInputs.Speed = speed;
    typeInputs.Wisdom = profile.attributes.Get(BotAttribute::Wisdom);
    typeInputs.Focus = profile.attributes.Get(BotAttribute::Focus);
    typeInputs.Dexterity = profile.attributes.Get(BotAttribute::Dexterity);
    typeInputs.Foresight = profile.attributes.Get(BotAttribute::Foresight);
    typeInputs.Patience = profile.attributes.Get(BotAttribute::Patience);
    profile.reactionTypes = ComputeReactionTypeState(reactionParams, typeInputs, exponent);
    if (skillConfig.NoticeActive)
        profile.noticeMissPercent = SkillLerpRounded(skillConfig.NoticeMissPercentLow,
                                                     skillConfig.NoticeMissPercentHigh, focusPosition, exponent);

    return profile;
}

#endif
