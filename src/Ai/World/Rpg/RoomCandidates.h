/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ROOMCANDIDATES_H
#define _PLAYERBOT_ROOMCANDIDATES_H

#include <vector>

#include "ItemWorthRules.h"

class Item;
class PlayerbotAI;

// What a bot with full bags may give up: the one list both destroys read, for better loot (LootAction.cpp) and for the
// reward of a quest it hands in (NewRpgQuestTurnIn.cpp)
namespace WorldTravel
{
struct RoomCandidates
{
    std::vector<Item*> items;            // every carried item, the keyring's too, in the bags' order
    std::vector<SpaceCandidate> stacks;  // the same index: what each is worth and whether it stays
};

// The bot's own map thread, only when the bags are full; the pointers hold until the bags change
RoomCandidates CarriedCandidates(PlayerbotAI* botAI);
// What the item is, for whether full bags may give it up at all
RoomFacts RoomFactsOf(Player* bot, ItemTemplate const& proto);
}  // namespace WorldTravel

#endif
