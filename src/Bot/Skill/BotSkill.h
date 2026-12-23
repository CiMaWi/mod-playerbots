/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BOTSKILL_H
#define _PLAYERBOT_BOTSKILL_H

#include "BotReactions.h"
#include "BotSkillProfile.h"
#include "Define.h"
#include "Overlook.h"
#include "Pace.h"
#include "SkillChoice.h"

class Player;
class PlayerbotAI;

// The bot's hidden skill and what is derived from it (skill-reaction S1): attributes, reaction, notice, the tactic
// gate. PlayerbotAI makes one in its constructor, beside BotTactics, and keeps it until logout.
// PlayerbotAI::SetPvpSkill is the only writer (login, or the world thread while the maps wait), so no lock. Reached
// through PlayerbotAI::GetBotSkill().
class BotSkill
{
public:
    BotSkill(PlayerbotAI* botAI, Player* bot);
    BotSkill(BotSkill const&) = delete;
    BotSkill& operator=(BotSkill const&) = delete;

    void SetSkill(uint8 skill, uint8 firstRoll);
    // Full ability, the one question: skill 0, or a creature fight with Playerbots.Skill.FullAbilityInPvE, or an
    // exempt master's bot. Asks the live fight (PlayerbotAI::IsPvpFight).
    bool Full() const;
    // Whether the bot takes this choice on this occasion (SkillChoice.h): the same answer each time it asks. The
    // occasion is the caller's key, such as this cast, this fight or this opening.
    bool Uses(Choice const& choice, uint64 occasion) const;
    // Whether the bot overlooks this consideration of its spec table now (Overlook.h): one array read, asked by every
    // row in every check. Its own map thread only
    bool Overlooks(Overlook::Kind kind) const { return overlooked[static_cast<std::size_t>(kind)]; }
    // Reads what a test forces the bot to overlook, after its settings changed (Tune.h)
    void ReadForcedOverlooks();
    // The part of Full that is true in a creature fight with the option on
    bool PveFullAbility() const;
    // The stagger the engine adds to the bot's next AI check (YieldThread's CheckStaggerMs)
    uint32 GetCheckStaggerMs() const;
    // Skill knob 2, noticing (Playerbots.Skill.NoticeMissPercent*, Reaction.h): the chance to overlook an event at
    // first; 0 when the knob is off
    uint32 GetSkillNoticeMissPercent() const { return profile.noticeMissPercent; }
    // What the bot has seen and when its answer is due (Reaction.h). Its own map thread only
    BotReactions& Reactions() { return reactions; }
    // The pace of its presses (Pace.h): what it pressed and wants, and by skill how it hesitates. Its own map thread
    // only
    Pace::State& GetPace() { return pace; }
    Pace::Hesitation const& GetHesitation() const { return hesitation; }
    // Natural reaction (Playerbots.Natural.Reaction.*, NaturalReaction.h): ln(median) and spread of the bot's reaction
    // time
    ReactionState const& GetReactionState() const { return profile.reactionState; }
    // G0h3's reaction types: the choice, load, ease, think, anticipation and queue prices from the bot's attributes
    // (all 0 at skill 0)
    ReactionTypeState const& GetReactionTypes() const { return profile.reactionTypes; }
    // The tactic gate (TacticGate.h): what the bot knows and how often it uses it
    TacticGateState const& GetTacticGate() const { return profile.tacticGate; }
    // Effort 0-100 (100 = tries everything) and style traits 0-100 (50 = neutral), hidden like the skill
    uint8 GetSkillEffort() const { return Full() ? SKILL_GATE_FULL : profile.tacticGate.Effort; }
    uint8 GetSkillStyle(SkillStyleTrait trait) const { return profile.tacticGate.Style[static_cast<uint32>(trait)]; }
    // Attributes (Playerbots.Skill.Attributes.*, BotAttributes.h): eight abilities on the skill's 1-99 scale and four
    // traits (0-100, 50 neutral) drawn from the skill and the guid hash (abilities 0 and traits 50 at skill 0). With
    // the defaults every ability is the skill. Hidden like the skill: GM commands, records only.
    BotAttributeValues const& GetAttributes() const { return profile.attributes; }
    uint8 GetAttribute(BotAttribute attribute) const { return profile.attributes.Get(attribute); }
    // Lab copies (G0j-b): the guid whose hashes draw the attributes and the tactic gate (0 = the bot's own). Set on the
    // world thread, then SetPvpSkill with the template's skill.
    uint32 GetAttributeTemplate() const { return attributeTemplate; }
    void SetAttributeTemplate(uint32 templateGuid) { attributeTemplate = templateGuid; }

private:
    PlayerbotAI* const botAI;
    Player* const bot;
    BotSkillProfile profile;
    BotReactions reactions;
    Pace::State pace;
    Pace::Hesitation hesitation;
    Overlook::Answers overlooked{};
    uint32 attributeTemplate = 0;
};

#endif
