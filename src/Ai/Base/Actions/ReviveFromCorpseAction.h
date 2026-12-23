/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_REVIVEFROMCORPSEACTION_H
#define PLAYERBOTS_REVIVEFROMCORPSEACTION_H

#include "MovementActions.h"

class PlayerbotAI;

struct GraveyardStruct;

class ReviveFromCorpseAction : public MovementAction
{
public:
    ReviveFromCorpseAction(PlayerbotAI* botAI) : MovementAction(botAI, "revive from corpse") {}

    bool Execute(Event event) override;
};

class FindCorpseAction : public MovementAction
{
public:
    FindCorpseAction(PlayerbotAI* botAI) : MovementAction(botAI, "find corpse")
    {
        pathCaller = Acore::CornerPath::Caller::Corpse;
    }

    bool Execute(Event event) override;
    bool isUseful() override;
};

class SpiritHealerAction : public MovementAction
{
public:
    SpiritHealerAction(PlayerbotAI* botAI, std::string const name = "spirit healer") : MovementAction(botAI, name)
    {
        pathCaller = Acore::CornerPath::Caller::Corpse;
    }

    GraveyardStruct const* GetGrave(bool startZone);
    bool Execute(Event event) override;
    bool isUseful() override;
};

// AW9, AS15: after a rise or a flight's end a bot recovers before it takes up its work again (awareness INTERFACE.md
// §3.6, §19.5): it rests where it is (stops, eats and drinks what it has, sits) and stands while the layer steps it
// away from a creature that comes near. Asked by the trigger `recovering`
class RecoverAction : public MovementAction
{
public:
    RecoverAction(PlayerbotAI* botAI) : MovementAction(botAI, "recover") {}

    bool Execute(Event event) override;
    bool isUseful() override;

private:
    // AU25 (casttrace): the branch the last traced tick ended in, so a word is written once per change; none outside a
    // recovery
    char const* _tracedWord{nullptr};

    void Trace(char const* word);
};

// AW37b: judges the way of the route the bot's trip was given (awareness INTERFACE.md §4.8): a trip of its own with no
// safe way is ended and its goal written to the record. Asked by the trigger `way danger`, once per route
class WayDangerAction : public Action
{
public:
    WayDangerAction(PlayerbotAI* botAI) : Action(botAI, "way danger") {}

    bool Execute(Event event) override;
};

// AW38b: a risen bot in ground it cannot survive, or at its deaths in a row, gives up its goal and leaves (awareness
// INTERFACE.md §3.6): judged once per rise, on its first tick alive, then one step of AwarenessRules::LeaveStep per
// tick until it lets go. Asked by the trigger `leaving`; named `leave danger` because the chat's `leave` is the group's
class LeaveDangerAction : public MovementAction
{
public:
    LeaveDangerAction(PlayerbotAI* botAI) : MovementAction(botAI, "leave danger") {}

    bool Execute(Event event) override;

private:
    bool Step();
    // World PvP WP68: a walk away from a player ended and the bot is not clear yet: the next one is searched
    void NextWalk();
};

#endif
