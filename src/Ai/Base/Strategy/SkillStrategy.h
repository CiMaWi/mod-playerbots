/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SKILLSTRATEGY_H
#define PLAYERBOTS_SKILLSTRATEGY_H

#include <string>
#include <unordered_map>

#include "Duration.h"
#include "Multiplier.h"
#include "Reaction.h"
#include "ReactionAnswer.h"
#include "Strategy.h"
#include "Value.h"

class Action;
class PlayerbotAI;
class Unit;

char const* SkillNoticeCategoryName(SkillNoticeCategory category);

namespace SkillAnswers
{
// Whether the action waits for the bot's reaction and what it answers (AnswerRowRules.h). Read once per action, bot and
// build of its combat engine, since the table changes with the spec; the action keeps it. The bot's map thread
ActionAnswer Of(PlayerbotAI* botAI, Action* action);
}  // namespace SkillAnswers

// Returns 0 for an action of a notice category until the bot has reacted to what the action answers, in every fight:
// one event per key and one due time for it (Reaction.h, BotReactions.h), whichever action asks and however often. At
// full ability everything passes at once and no event is opened.
// While an interrupt waits for that reaction alone, it also returns 0 for a lower action that would spend what the
// interrupt costs (InterruptReserve.h).
class SkillMultiplier : public Multiplier
{
public:
    SkillMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, "skill") {}

    float GetValue(Action* action) override;

private:
    // What the action answers and its button, resolved once per action and bot
    struct ActionClass
    {
        SkillNoticeCategory Category = SkillNoticeCategory::None;
        ReactionAnswer Answer = ReactionAnswer::None;
        ReactionEase Ease = ReactionEase::Common;
        Value<uint32>* SpellId = nullptr;  // of a spell action
    };

    ActionClass const& GetClass(Action* action, ActionAnswer answer);
    // GetValue without the interrupt's reserve
    float Notice(ActionClass const& actionClass, Action* action);
    // The interrupt could go now but for the reaction: keep its cost from the lower actions of this engine pass. The
    // first such button of a pass counts: it is the one the bot will press
    void Reserve(ActionClass const& actionClass, Action* action);
    bool SpendsReserve(ActionClass const& actionClass);
    // For a bot that is not in combat itself. Its combat engine answers a fight about to begin; beside one, only what
    // helps a friend who fights does. What it does in peace answers nothing
    bool AnswersFight(ActionClass const& actionClass, Action* action);
    bool IsTargetSwitch(Action* action, Unit*& target);
    // Whether the action may go: its event is due. target: a target switch's new target, else asked from the action
    bool HasReacted(ActionClass const& actionClass, Action* action, Unit* target);
    // The event the action answers, begun if the bot did not know it; nullptr where there is nothing to react to
    SkillReaction::Event* OpenEvent(ActionClass const& actionClass, Unit* target, uint32 nowMs);
    // The price of the answer, from values the bot has already built
    SkillReaction::Additions PriceOf(ActionClass const& actionClass, SkillReaction::Event const& event, Unit* target,
                                     uint32 nowMs);
    // An interrupt and the bot's own cast (G0h3-b). MeetKickStop: the bot stopped its cast for this kick, so it is due
    // now. MeetOwnCast: the own cast left no time for it. ButtonTooLate: this button's cooldown or the GCD does
    bool MeetKickStop(SkillReaction::Event& event, Unit* target, uint32 nowMs);
    bool MeetOwnCast(SkillReaction::Event& event, Unit* target, uint32 ownMs, uint32 nowMs);
    // The spell of the action has to wait for the bot's global cooldown
    bool OnGlobalCooldown(ActionClass const& actionClass) const;
    bool ButtonTooLate(ActionClass const& actionClass, SkillReaction::Event const& event, Unit* target, uint32 nowMs);

    // Per bot: the actions of a bot's context live as long as the bot, so the pointer is a stable key
    std::unordered_map<Action*, ActionClass> categories;

    // The interrupt kept payable and the game time of its engine pass. The engine asks an interrupt before every lower
    // action and again in each pass while it is due, so an old stamp means that nothing waits
    uint32 reserveSpellId = 0;
    Milliseconds reservePass{};
};

class SkillStrategy : public Strategy
{
public:
    SkillStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    void InitMultipliers(std::vector<Multiplier*>& multipliers) override;
    std::string const getName() override { return "skill"; }
};

#endif
