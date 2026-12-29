/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_DUNGEONOFFER_H
#define _PLAYERBOT_DUNGEONOFFER_H

// The joiner's answer to a dungeon offer (dungeons WD5d, plan section 3.4): the offer worth of purpose kind Dungeon,
// DungeonWish::JoinerWorth over the catalogue's entry and the bot's snapshot. Kind Raid (PvE development WPE32) has the
// same reasons; assembly offers a raid only to bots it would take, so nothing else is checked. It runs on planner
// workers and reads only thread-safe data: the snapshot, the offer (tier and friend read on the map thread, OffersOf),
// the published catalogue and quest index, and the finished-dungeons store
namespace DungeonOffer
{
// World thread, at startup before any planner job: registers the providers (Planner::Goals::OfferWorths)
void Register();
}  // namespace DungeonOffer

#endif
