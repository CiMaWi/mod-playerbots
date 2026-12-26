/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ItemFightTriggers.h"

#include "AiObjectContext.h"
#include "Awareness.h"
#include "CellImpl.h"
#include "FleeRules.h"
#include "GameObject.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "ItemBotFacts.h"
#include "ItemFightActions.h"
#include "ItemUsable.h"
#include "ItemUseKinds.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "ReachRule.h"

namespace
{
// WI18: a group member's body on the bot's map (the sampler adds those near); a walk over the group, no world scan
bool BodyInGroup(Player* bot)
{
    Group* group = bot->GetGroup();
    if (!group)
        return false;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (member && member != bot && ReachRule::InReach(bot, member) && member->getDeathState() == DeathState::Corpse)
            return true;
    }
    return false;
}

// WI21e: a repair bot as ItemUse::RepairBotNear takes it: its kind, alive, not hostile, within the walk, in sight
struct SummonedRepairCheck
{
    Player* bot;
    bool operator()(Creature* creature) const
    {
        return ItemUse::KindDetail::SummonSub(static_cast<std::int32_t>(creature->GetEntry())) ==
                   ItemUse::Sub::Repair &&
               creature->IsAlive() && !bot->IsHostileTo(creature) &&
               bot->GetExactDist(creature) <= ItemUse::GROUP_OBJECT_WALK_YARDS && bot->IsWithinLOSInMap(creature);
    }
};

// Whether there is one: a grid visit of the walk's radius that stops at the first. "nearest npcs" is computed at every
// read, at sight range and with a sight ray per creature
bool SummonedRepairNear(Player* bot)
{
    Creature* found = nullptr;
    SummonedRepairCheck check{bot};
    Acore::CreatureSearcher<SummonedRepairCheck> searcher(bot, found, check);
    Cell::VisitObjects(bot, searcher, ItemUse::GROUP_OBJECT_WALK_YARDS);
    return found != nullptr;
}
}  // namespace

bool ItemFightTrigger::IsActive()
{
    // combat first: the strategy is in the non-combat engine too (a fleeing bot), where most ticks are out of combat;
    // resurrection and repair the other way round (WI18), each behind its own cheap gate before the offer
    bool const afterFight = ItemUse::AfterFightNeed(need);
    if (bot->IsInCombat() == afterFight || !ItemUse::HasEntryFor(ItemUse::FightKindsOf(botAI), need))
        return false;
    if (need == ItemUse::Need::Resurrect && !BodyInGroup(bot))
        return false;
    if (need == ItemUse::Need::Repair && !ItemUse::FightHoldsRepair(botAI))
        return false;
    ItemUse::Offer const& offer = ItemUse::FightOffer(botAI);
    return offer.any && offer.need == need;
}

bool ItemFlightTrigger::IsActive()
{
    if (!bot->IsInCombat())
        return false;
    ItemUse::KindMask const kinds = ItemUse::FightKindsOf(botAI);
    if ((!ItemUse::HasEntryFor(kinds, ItemUse::Need::Speed) && !ItemUse::HasEntryFor(kinds, ItemUse::Need::Protect)) ||
        (!Awareness::Fleeing(botAI) && !context->GetValue<FleeRules::Flight&>("flee flight")->Get().active))
        return false;
    ItemUse::Offer const& offer = ItemUse::FightOffer(botAI);
    return offer.any && (offer.need == ItemUse::Need::Speed || offer.need == ItemUse::Need::Protect);
}

bool GroupObjectTrigger::IsActive()
{
    if (!bot->GetGroup() || bot->IsInCombat() || !bot->IsAlive() || bot->IsInFlight())
        return false;
    GuidVector const objects = *context->GetValue<GuidVector>("nearest game objects");
    for (ObjectGuid const guid : objects)
        if (GameObject* object = botAI->GetGameObject(guid))
            if (ItemUse::GroupObjectKindOf(object->GetEntry()) != ItemUse::GroupObjectKind::Count &&
                bot->GetExactDist(object) <= ItemUse::GROUP_OBJECT_WALK_YARDS)
                return true;
    return false;
}

bool RepairAtSummonedTrigger::IsActive()
{
    if (bot->IsInCombat() || !bot->IsAlive() || bot->IsInFlight())
        return false;
    return ItemUse::GearWantsRepair(bot) && SummonedRepairNear(bot);
}

bool GroupPlaceTrigger::IsActive()
{
    if (!bot->GetGroup() || bot->IsInCombat() || !bot->IsAlive() || bot->IsInFlight() ||
        !ItemUse::AtGroupHold(botAI, static_cast<std::uint8_t>(kind)))
        return false;
    return kind == ItemUse::GroupObjectKind::Feast ? ItemUse::FeastItemOf(bot) != nullptr
                                                   : ItemUse::RitualSpellOf(bot, kind) != 0;
}
