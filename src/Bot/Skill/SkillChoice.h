/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SKILLCHOICE_H
#define PLAYERBOTS_SKILLCHOICE_H

#include "TacticGate.h"

// A choice that the bot's skill permits or refuses (skill-reaction S1). A rule declares one constexpr Choice row and
// asks BotSkill::Uses once per occasion. Free of game types, so a selftest compiles it.
struct Choice
{
    char const* name;    // unique: the bot's knowledge and its answers hash it
    uint8 scope;         // TACTIC_SCOPE_*: the fights in which the choice exists
    uint8 knownFrom;     // the skill from which bots know it, moved per bot (0 = every bot, 100 = no bot)
    uint8 usesAtSkill1;  // percent of the occasions on which a bot that knows it takes it, lerped over skill
    uint8 usesAtSkill99;
};

// What the answer reads of one bot
struct ChoiceBot
{
    uint8 skill = 0;  // 0 = full ability
    uint8 knowledge = 0;
    uint8 discipline = 0;
    uint64 drawGuid = 0;  // moves the knowledge threshold: a lab copy's template, else the bot
    uint64 botGuid = 0;   // hashes the answer
    uint32 knowledgeSpread = 0;
    float curveExponent = 1.0f;
};

// FNV-1a over the name
constexpr uint64 ChoiceKey(char const* name)
{
    uint64 hash = 0xCBF29CE484222325ULL;
    for (; *name; ++name)
        hash = (hash ^ static_cast<uint8>(*name)) * 0x100000001B3ULL;

    return hash;
}

// Scope, then full ability, then knowledge, then share
inline bool ChoiceAnswer(Choice const& choice, ChoiceBot const& bot, TacticContext context, bool fullAbility,
                         uint64 occasion)
{
    if (!ScopeAllows(choice.scope, context))
        return false;

    uint64 const key = ChoiceKey(choice.name);
    bool const known = bot.knowledge >= SkillKnownFrom(choice.knownFrom, bot.knowledgeSpread, bot.drawGuid, key);
    uint8 const chance = SkillUseChance(choice.usesAtSkill1, choice.usesAtSkill99, bot.skill == 0 ? 0 : bot.discipline,
                                        bot.curveExponent);
    // Mixed first: a caller's key can hold guids, and two bots that name each other must not share their answers
    return SkillAnswer(fullAbility || bot.skill == 0, known, chance, bot.botGuid, key, SplitMix64(occasion));
}

#endif
