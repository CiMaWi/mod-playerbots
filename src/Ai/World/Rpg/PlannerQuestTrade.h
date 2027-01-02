/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLANNERQUESTTRADE_H
#define _PLAYERBOT_PLANNERQUESTTRADE_H

#include <vector>

#include "QuestTradeRules.h"

class Player;
class PlayerbotAI;
class Quest;

namespace Planner
{
// The bot's map thread, or the world thread while the map threads wait: the traded items the quests of the bot's log
// still lack, each with what a unit is worth to it (BuyListOf's quest lines)
std::vector<QuestTrade::Want> QuestTradeWants(PlayerbotAI* botAI);
// The same threads: whether the bot takes the quest as far as its bought items go, a vendor's
// (QuestTrade::PaysVendors) and other players' (QuestTrade::Takes, which also asks whether the purse holds the fee of a
// quest that takes gold), and those a partner quest pays (the bot can do that one); a partner quest itself only while
// its item is lacking, a quest whose reward starts a class quest only while that one is wanted (Take::StarterWanted).
// True for a quest without any of these
bool ItemsInReach(Player* bot, QuestRecord const& record, Quest const& quest);
}  // namespace Planner

#endif
