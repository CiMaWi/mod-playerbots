/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ENGINEPACE_H
#define PLAYERBOTS_ENGINEPACE_H

#include <unordered_map>

#include "Event.h"
#include "PacePass.h"

class Action;
class ActionNode;
class PlayerbotAI;
class UseItemAction;
template <class T>
class Value;

// A row that stepped back and may still go in its pass
struct HeldRow
{
    ActionNode* Node = nullptr;
    Event What;
    float Rank = 0.0f;
    bool SkipPrerequisites = false;
    uint8 Marks = 0;
};

using EnginePass = PacePass::Pass<HeldRow>;

// An engine's side of the pace (Pace.h, PacePass.h): what each action is to it. The combat and the reaction engine use
// it; the pace itself is the bot's (BotSkill)
class EnginePace
{
public:
    explicit EnginePace(PlayerbotAI* botAI) : botAI(botAI) {}

    // For the start of a pass. reaction: the reaction engine's, else the combat engine's
    EnginePass Begin(bool reaction, bool minimal);
    // The action as a row of that relevance. After the multipliers: the last ask of the skill multiplier dates it
    PacePass::Row RowOf(Action* action, float rank, uint8 marks);
    bool Goes(EnginePass& pass, PacePass::Row const& row, Action* action);
    // A reaction starts an update after its pass: for the time its action runs, and once it ran
    Pace::GoingOut GoesOut(PacePass::Row const& row) const;
    void Went(PacePass::Row const& row);

private:
    struct Button
    {
        bool Press = false;
        bool Offer = false;                // the fight offer's item, another one each time
        Value<uint32>* SpellId = nullptr;  // of a cast
        UseItemAction* Item = nullptr;
        uint32 Id = 0;  // of an item: the action stands for its kind (any rank of a healing potion)
    };

    Button const& ButtonOf(Action* action);
    bool CooldownOver(Button const& button, uint32 id) const;
    // Whether the button's cast is on the bot's global cooldown
    bool OnGlobal(Button const& button, uint32 id) const;

    PlayerbotAI* const botAI;
    // The actions of a bot's context live as long as the bot, so the pointer is a stable key
    std::unordered_map<Action*, Button> buttons;
};

#endif
