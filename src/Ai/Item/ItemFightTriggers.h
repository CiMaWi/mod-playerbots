/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ITEMFIGHTTRIGGERS_H
#define _PLAYERBOT_ITEMFIGHTTRIGGERS_H

#include <array>
#include <string>

#include "ItemOfferRules.h"
#include "Trigger.h"

class PlayerbotAI;

// Item use plan WI15b: the "item fight" strategy's triggers, one per need an entry of the fight list can answer (WI16:
// the free ones and the consumed of the kinds it reads). Gate O(1): the fight list has an entry of the need's kind
// (FightKindsOf) and the bot fights; only then
// the shared fight offer (FightOffer: sampled, made at most once a second); active when the offer's need is this one.
// The thresholds are the offer's (WantedNeeds), none here. WI18: the gadgets' needs; resurrection and repair are
// answered out of combat only (the offer's own gate), behind a gate of their own: a dead member's body in the group, a
// repair gadget held.
namespace ItemUse
{
constexpr std::array<Need, 13> FIGHT_NEEDS = {
    Need::Heal,       Need::Mana,    Need::Protect, Need::Dispel, Need::Speed,     Need::Boost, Need::DamageOne,
    Need::DamageArea, Need::Control, Need::Helper,  Need::Decoy,  Need::Resurrect, Need::Repair};

// The needs answered only out of a fight
constexpr bool AfterFightNeed(Need need) { return need == Need::Resurrect || need == Need::Repair; }

inline std::string FightTriggerName(Need need) { return "item fight " + std::string(NeedWord(need)); }
}  // namespace ItemUse

class ItemFightTrigger : public Trigger
{
public:
    ItemFightTrigger(PlayerbotAI* botAI, ItemUse::Need need)
        : Trigger(botAI, ItemUse::FightTriggerName(need), 1), need(need)
    {
    }

    bool IsActive() override;

private:
    ItemUse::Need need;
};

// WI16: a flight under way (awareness's, AS12a, or the "flee flight" value) whose offer is a speed or a protection; the
// strategy puts it above the flee itself, which otherwise takes every tick of the flight (plan 3.8: speed and
// protection when the flight begins). Gate O(1): the fight list has a speed or protection entry, combat, the flight
class ItemFlightTrigger : public Trigger
{
public:
    ItemFlightTrigger(PlayerbotAI* botAI) : Trigger(botAI, "item flight", 1) {}

    bool IsActive() override;
};

// WI21c: a grouped member out of a fight with a group object (ItemUse::GroupObjectKindOf: a feast, a soulwell, a
// refreshment table, a ritual) within GROUP_OBJECT_WALK_YARDS. Gate O(1): the group, the fight and life first; then the
// cached "nearest game objects" (made at most once a second), every 2 s. The gain test is the action's
class GroupObjectTrigger : public Trigger
{
public:
    GroupObjectTrigger(PlayerbotAI* botAI) : Trigger(botAI, "item object", 2) {}

    bool IsActive() override;
};

// WI21d: a grouped member out of a fight at the group's rest hold or set-out wait (ItemUse::AtGroupHold, noted by the
// groups' code: O(1)) that can place the kind (a feast in its bags; the ritual's spell and reagent), every 2 s. The
// place rule is the action's
class GroupPlaceTrigger : public Trigger
{
public:
    GroupPlaceTrigger(PlayerbotAI* botAI, std::string const& name, ItemUse::GroupObjectKind kind)
        : Trigger(botAI, name, 2), kind(kind)
    {
    }

    bool IsActive() override;

private:
    ItemUse::GroupObjectKind kind;
};

// WI21e: a member out of a fight with a repair bot near (ItemUse::RepairBotNear: its own or a mate's, within
// GROUP_OBJECT_WALK_YARDS) whose gear wants a repair, every 2 s. Gate O(1) first (the fight, life), then the wear
// (O(19)); the grid visit for a repair bot only with worn gear. Grouped or not: a summoner alone repairs at its own
class RepairAtSummonedTrigger : public Trigger
{
public:
    RepairAtSummonedTrigger(PlayerbotAI* botAI) : Trigger(botAI, "repair at summoned", 2) {}

    bool IsActive() override;
};

#endif
