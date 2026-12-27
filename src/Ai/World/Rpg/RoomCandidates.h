/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ROOMCANDIDATES_H
#define _PLAYERBOT_ROOMCANDIDATES_H

#include <optional>
#include <vector>

#include "ItemWorthRules.h"

class Item;
class PlayerbotAI;

namespace ItemAnswer
{
class LiveReader;
}

// What a bot with full bags may give up: the one list both destroys read, for better loot (LootAction.cpp) and for the
// reward of a quest it hands in (NewRpgQuestTurnIn.cpp)
namespace WorldTravel
{
struct RoomCandidates
{
    std::vector<Item*> items;            // every carried item, the keyring's too, in the bags' order
    std::vector<SpaceCandidate> stacks;  // the same index: what each is worth and whether it stays
};

// The bot's own map thread, only when the bags are full; the pointers hold until the bags change. The item answer
// weighs a persistent bot's stacks (CN20e1): reader is one built since its bags last changed, null to build one. Other
// bots keep the rule by item usage
RoomCandidates CarriedCandidates(PlayerbotAI* botAI, ItemAnswer::LiveReader* reader = nullptr);
// What count of the loot is worth to a persistent bot, in copper as its own stacks are weighed; none for loot that no
// full bag would destroy again (a tool, a piece to wear, a unit a quest wants)
std::optional<uint32> WorthOfLoot(ItemAnswer::LiveReader& reader, uint32 itemId, uint32 count);

// What so many units the bot does not have yet are worth to it by the item answer, a finite value also for what it
// would never destroy: kept units at what getting one again costs, the others at their best outlet. mailed: the units
// lie in its mail, so the answer's mail units are not counted with them a second time
uint32 WorthOfUnits(ItemAnswer::LiveReader& reader, uint32 itemId, int32 property, uint32 count, bool mailed);
// What the item is, for whether full bags may give it up at all
RoomFacts RoomFactsOf(Player* bot, ItemTemplate const& proto);
}  // namespace WorldTravel

#endif
