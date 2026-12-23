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

// WI21f, WI.20: the fight offer's resurrection (the cables on a group member's body, its resurrection not pending,
// no healer's ready: the offer's rule) used after a walk of up to CABLES_WALK_YARDS, out of a fight only, and given
// CABLES_WALK_MS (ItemUse::CablesStepOf); in reach it runs the use as "use item fight" does (its ItemUse row) and
// writes one item_group row rez per use: reason walk|near, value the yards at the walk's start, field pending (the
// body's request at the use: the night check cables_on_pending_rez). The "item fight resurrect" trigger gates it
class UseCablesAction : public MovementAction
{
public:
    UseCablesAction(PlayerbotAI* botAI) : MovementAction(botAI, "use cables") {}

    Steering::Raw WalkKind() const override { return Steering::Raw::Own; }
    bool Execute(Event event) override;

private:
    ObjectGuid walkBody;  // the body the walk goes to, since walkStartMs from walkYards away; walkSeenMs: its last tick
    std::uint32_t walkStartMs{0};
    std::uint32_t walkSeenMs{0};
    float walkYards{0.0f};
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

    Steering::Raw WalkKind() const override { return Steering::Raw::Own; }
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

class Item;

namespace ItemUse
{
// WI21d: a feast in the bags the member may use (its level and cooking), nullptr: none. Map thread
Item* FeastItemOf(Player* bot);
// WI21d: the highest rank the member knows of the kind's ritual (PLACE_RITUALS) with its reagent in the bags, 0: none
std::uint32_t RitualSpellOf(Player* bot, GroupObjectKind kind);
// WI21e: the nearest living repair bot not hostile to the bot (SUMMON_ROLES' repair role: the field repair bots,
// Jeeves, the Scrapbot; its own or another's) within GROUP_OBJECT_WALK_YARDS, from the cached "nearest npcs" (made at
// most once a second); nullptr: none. Map thread
Creature* RepairBotNear(PlayerbotAI* botAI, Player* bot);
}  // namespace ItemUse

// WI21e, WI.19: a member whose gear wants a repair walks to a repair bot near (its own or a mate's) and repairs there
// by the game's own handler (RepairAllAction, the vendor named). One decision row per bot and vendor: item_group
// repair (or skip:refused), reason own|mate (whose bot), value the copper paid. The "repair at summoned" trigger gates
// it
class RepairAtSummonedAction : public MovementAction
{
public:
    RepairAtSummonedAction(PlayerbotAI* botAI) : MovementAction(botAI, "repair at summoned") {}

    Steering::Raw WalkKind() const override { return Steering::Raw::Own; }
    bool Execute(Event event) override;
    bool isUseful() override;

private:
    // the repair bots this member repaired at (or was refused by), the newest last (a few: a bot stands minutes)
    std::vector<ObjectGuid> tried;
};

// WI21d, WI.19: a group object placed for the group at its rest hold or the dungeon set-out wait (ItemUse::PlaceFor):
// a feast from the bags (an item use, row object:used with the feast's entry) or a ritual cast (a mage's Ritual of
// Refreshment, a warlock's Ritual of Souls; the others' "use group object" completes it). One decision row
// item_group place|skip:present|skip:few, reason the kind, once per kind and hold. At the bot's feet: no walk
class PlaceGroupObjectAction : public Action
{
public:
    PlaceGroupObjectAction(PlayerbotAI* botAI, std::string const& name, ItemUse::GroupObjectKind kind)
        : Action(botAI, name), kind(kind)
    {
    }

    bool Execute(Event event) override;
    bool isUseful() override;

private:
    ItemUse::GroupObjectKind kind;
};

#endif
