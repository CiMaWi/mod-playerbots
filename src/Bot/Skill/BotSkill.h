/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BOTSKILL_H
#define _PLAYERBOT_BOTSKILL_H

#include <string_view>
#include <utility>
#include <vector>

#include "Attention.h"
#include "BotReactions.h"
#include "BotSkillProfile.h"
#include "Define.h"
#include "Overlook.h"
#include "Pace.h"
#include "SkillChoice.h"
#include "Timer.h"

class Action;
class Aura;
class Player;
class PlayerbotAI;
class Unit;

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
    // exempt master's bot, or a test bot under the constraint fullability. Asks the live fight
    // (PlayerbotAI::IsPvpFight).
    bool Full() const;
    // Whether the bot takes this choice on this occasion (SkillChoice.h): the same answer each time it asks. The
    // occasion is the caller's key, such as this cast, this fight or this opening.
    bool Uses(Choice const& choice, uint64 occasion) const;
    // A fight begins: the pace and what the bot overlooks start anew
    void BeginFight(uint32 nowMs);
    // What weighs on the bot now (plan §3.5): only for a draw, it walks the bot's attackers
    SkillReaction::Load ReadLoad() const;

    // When the bot notices what began at startMs with this unit (Attention.h): 0 at once, else the look at which it
    // will or did. Its own map thread only
    uint32 NoticedMs(Unit const* unit, uint32 startMs, uint32 nowMs);

    // What the bot overlooks in its spec table (Overlook.h). Its own map thread only.
    // Whether it overlooks this kind now: the cached answer, asked by every row in every check. Draws nothing. A bot
    // that comes to full ability within a stretch sees again; what a test forces holds for it too
    bool Overlooks(Overlook::Kind kind) const
    {
        return Overlook::Overlooks(overlook, kind, [] { return getMSTime(); }) && !(CanOverlook(kind) && Full());
    }
    // Asked by the row with its own occasion, in every check. up: the row would go now. When it newly does, the one
    // draw of the occasion is made (and logged: what came up, ref); then the answer for the kind
    bool Overlooks(Overlook::Kind kind, Overlook::Occasion& occasion, bool up, std::string_view what, uint32 ref);
    // The same for the reason to keep a ready big spell (CooldownRules.h), which no row stands for
    bool OverlooksKeep(bool keeps, std::string_view reason, uint32 spellId)
    {
        return Overlooks(Overlook::Kind::Keep, keepOccasion, keeps, reason, spellId);
    }
    bool CanOverlook(Overlook::Kind kind) const { return Overlook::CanOverlook(overlook, kind); }
    // The rows a pass of the combat engine finds due but overlooked. When the pass had nothing to press, the first of
    // them that could go is noticed, and the bot looks again at once (TakeNoticed)
    void BeginPass() { unseen.clear(); }
    void NoteUnseen(Overlook::Kind kind, Action* action) { unseen.emplace_back(kind, action); }
    bool HasUnseen() const { return !unseen.empty(); }
    void NoticeUnseen();
    bool TakeNoticed() { return std::exchange(noticed, false); }
    // The bot's role may have changed
    void ReadOverlooks();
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
    // The first press after a hold in an arena (HoldEnd.h): an aura left the bot, all its effects gone; the bot has
    // cast a spell, its effects done
    void NoteAuraEnd(Aura const* aura, bool expired);
    void NoteOwnCast();
    // Natural reaction (NaturalReaction.h): ln(median) and spread of the bot's reaction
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
    // traits (0-100, 50 neutral) drawn from the skill and the guid hash (abilities 0 and traits 50 at skill 0).
    // Hidden like the skill: GM commands, records only.
    BotAttributeValues const& GetAttributes() const { return profile.attributes; }
    uint8 GetAttribute(BotAttribute attribute) const { return profile.attributes.Get(attribute); }
    // Lab copies (G0j-b): the guid whose hashes draw the attributes and the tactic gate (0 = the bot's own). Set on the
    // world thread, then SetPvpSkill with the template's skill.
    uint32 GetAttributeTemplate() const { return attributeTemplate; }
    void SetAttributeTemplate(uint32 templateGuid) { attributeTemplate = templateGuid; }

private:
    // Whom the bot follows from its latest look on
    void ChooseFollowed(uint32 nowMs);

    PlayerbotAI* const botAI;
    Player* const bot;
    BotSkillProfile profile;
    BotReactions reactions;
    Pace::State pace;
    Pace::Hesitation hesitation;
    Attention::State attention;
    Overlook::State overlook;
    Overlook::Occasion keepOccasion;
    std::vector<std::pair<Overlook::Kind, Action*>> unseen;  // within one pass; the bot's context keeps its actions
    bool noticed = false;
    uint32 attributeTemplate = 0;
    uint8 skill = 0;
    uint8 firstRoll = 0;
};

#endif
