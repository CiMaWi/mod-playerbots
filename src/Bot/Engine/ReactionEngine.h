/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 *
 * Ported from cmangos/playerbots
 */

#ifndef _PLAYERBOT_REACTIONENGINE_H
#define _PLAYERBOT_REACTIONENGINE_H

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "CastBreakRules.h"
#include "Engine.h"

class Spell;
template <class T>
class Value;

struct Reaction
{
    bool IsValid() const { return action != nullptr; }
    bool IsActive() const { return IsValid() ? duration > 100U : false; }
    void Reset()
    {
        action = nullptr;
        duration = 0U;
        breakWhy = CastBreak::Reason::None;
        byPet = false;
        row = -1;
    }

    bool Update(uint32 elapsed);

    void SetAction(Action* inAction);
    Action* GetAction() const { return action; }

    // The spec table row whose push this is (ActionNode::row)
    void SetRow(int16 tableRow) { row = tableRow; }
    int16 Row() const { return row; }

    void SetEvent(Event const& inEvent) { event = Event(inEvent); }
    Event& GetEvent() { return event; }

    void SetDuration(uint32 inDuration) { duration = inDuration; }
    // A cast reaction's kind breaks the bot's own cast (CF.81), unless the pet casts its answer (CF.90); any other
    // reaction where its action asks to
    void SetBreak(CastBreak::Reason why, bool pet)
    {
        breakWhy = why;
        byPet = pet;
    }
    bool ShouldInterruptCast() const
    {
        return action && ((breakWhy != CastBreak::Reason::None && !byPet) || action->ShouldReactionInterruptCast());
    }
    CastBreak::Reason BreakReason() const
    {
        return breakWhy != CastBreak::Reason::None ? breakWhy : CastBreak::Reason::Other;
    }
    // A cast reaction (a Defensive or Interrupt row asked while the bot casts), not a cure or the combat-start wake
    bool IsCastReaction() const { return breakWhy != CastBreak::Reason::None; }
    bool ShouldInterruptMovement() const { return action ? action->ShouldReactionInterruptMovement() : false; }

private:
    Event event;
    Action* action = nullptr;
    uint32 duration = 0U;
    int16 row = -1;
    CastBreak::Reason breakWhy = CastBreak::Reason::None;
    bool byPet = false;  // the pet casts the answer: traced as a cast reaction, breaks nothing (CF.90)
};

class ReactionEngine : public Engine
{
public:
    ReactionEngine(PlayerbotAI* botAI, AiObjectContext* factory);
    ~ReactionEngine() override;

    void Init() override;
    void ResetReactions();
    // The next search no later than this from now
    void ReactBy(uint32 ms) { aiReactionUpdateDelay = std::min(aiReactionUpdateDelay, ms); }
    bool Update(uint32 elapsed, bool minimal, bool canControlSelf, bool& reactionFound);
    bool IsReacting() const { return ongoingReaction.IsValid(); }
    bool HasIncomingReaction() const { return incomingReaction.IsValid(); }
    void SetReactionDuration(Action const* action);
    Reaction const* GetReaction() const;
    // True while the engine checks a reaction that breaks the bot's own cast: CanCastSpell lets it past the channel
    // refusal and, while the cast prepares, past that cast's global cooldown, which the break ends (CF.81)
    bool AsksToBreak() const { return asksToBreak; }

private:
    // The bot's own cast at the ask: a generic spell preparing, else a channel
    struct OwnCastNow
    {
        Spell* spell = nullptr;
        bool channel = false;
        uint32 leftMs = 0;
    };
    // A Defensive or Interrupt row of the combat engine's tables: its action, its kind and its spell's id (a spell the
    // pet has is the pet's cast, CF.90)
    struct CastAsker
    {
        std::string action;
        CastBreak::Asker asker = CastBreak::Asker::Defensive;
        Value<uint32>* spellId = nullptr;
    };
    // An AoE row's spell and its kind's rule (the area rule, CF14a, owned here; or the row's Instead), for the base's
    // area rule
    struct AreaRow
    {
        Value<uint32>* spellId = nullptr;
        Trigger* holds = nullptr;
        std::unique_ptr<Trigger> owned;
    };

    bool FindReaction(bool minimal, bool canControlSelf, OwnCastNow const* own);
    float ApplyMainEngineMultipliers(Action* reaction, float relevance);
    bool StartReaction();
    void StopReaction();

    bool CanUpdateAIReaction() const;

    Action* InitializeAction(ActionNode* actionNode) override;

    OwnCastNow CastNow() const;
    void BuildCastReactions();
    void ClearCastReactions();
    CastAsker const* CastAskerOf(std::string const& action) const;
    bool InterruptBreaksNow(Action* reaction, uint32 ownLeftMs) const;
    bool AreaChannelEnds(Spell const* channel) const;

protected:
    Reaction incomingReaction;
    PacePass::Row incomingRow;  // for the pace, once it has started
    Reaction ongoingReaction;

private:
    uint32 aiReactionUpdateDelay;
    // CF11: the combat engine's reaction rows (its tables' InitReactionTriggers), asked only while the bot casts or
    // channels in a fight; rebuilt when the combat engine is
    std::vector<TriggerNode*> castTriggers;
    // Logic cost LG14: the walks of castTriggers (cleared with them)
    TriggerPass::Lists castLists;
    std::vector<CastAsker> castAskers;
    std::vector<AreaRow> areaRows;
    uint32 castBuild = 0;
    bool castBuilt = false;
    bool asksToBreak = false;
};

#endif
