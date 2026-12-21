/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ITEMFIGHTACTIONS_H
#define _PLAYERBOT_ITEMFIGHTACTIONS_H

#include <utility>
#include <vector>

#include "Action.h"
#include "ItemOfferRules.h"
#include "MovementActions.h"
#include "ObjectGuid.h"

class PlayerbotAI;

// Item use plan WI15b: the "item fight" strategy's one action. It runs the fight offer's request (the free entry and
// the target MakeOffer chose: the bot, a friend, an enemy or a spot) through the item use path, Check first: a
// refusal then writes no row and the offer is made again a second later; Use writes the row (fight:used,
// fight:refused:<cause>). Replaces the old trinket action (WI15b).
class UseItemFightAction : public Action
{
public:
    UseItemFightAction(PlayerbotAI* botAI) : Action(botAI, "use item fight") {}

    bool Execute(Event event) override;
    // The offer it runs answers the boost need (the encounters' DPS cooldown test, EncounterHelpers)
    bool Boosts();
};

class GameObject;

// WI21c, WI.19: a click on a group object another member placed (a feast, a soulwell, a refreshment table, a ritual)
// by each member who gains (ItemUse::ObjectChoiceOf), through ItemUse::UseObject: one click per object and member;
// a no-gain reason is one item_group row per object (skip:fed|holds|full|owner). It walks to an object within
// GROUP_OBJECT_WALK_YARDS, none beyond. Not the fight offer: an object is no item. The "item object" trigger gates it
class UseGroupObjectAction : public MovementAction
{
public:
    UseGroupObjectAction(PlayerbotAI* botAI) : MovementAction(botAI, "use group object") {}

    bool Execute(Event event) override;
    // The gain test over the objects near; writes the no-gain rows
    bool isUseful() override;

private:
    // The nearest object the member gains from; note: write the rows of the objects it does not gain from
    GameObject* Pick(bool note);
    void Remember(ObjectGuid guid, ItemUse::ObjectChoice choice);

    // The objects this member clicked or wrote a row for, the newest last (a few: objects stand minutes)
    std::vector<std::pair<ObjectGuid, ItemUse::ObjectChoice>> seen;
};

#endif
