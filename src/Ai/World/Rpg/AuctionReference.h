/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AUCTIONREFERENCE_H
#define _PLAYERBOT_AUCTIONREFERENCE_H

#include <cstdint>
#include <memory>

class ChatHandler;

namespace Recipes
{
class RecipeIndex;
}

namespace AuctionRules
{
struct Fees;
struct Table;
}  // namespace AuctionRules

// The reference value of every tradeable item (auction house plan WA2a, AuctionRules.h): the item templates and the
// vendors are read once at startup on the world thread, the table is built on the planner worker that built the
// recipe index, right after it, and published immutable. No reader yet besides the command (WA2b, WA7a read it).
namespace AuctionReference
{
// Startup, world thread, before Planner::StartRecipeIndex: the item templates and the vendors' stock; also the houses'
// fee rows and the auction rates (WA2b)
void Gather();

// The fee row of the house an auctioneer of houseId (2, 6, 7) uses and the config's auction rates, as read at startup
// (the neutral row for every house when the shared house is on); the core's defaults (5/5, rates 1) before. Any thread
AuctionRules::Fees HouseFees(std::uint8_t houseId);

// A planner worker, once, after the recipe index is republished with its drop rows (or without them where they fail;
// Planner::StartDropRows): builds and publishes the table from the gathered rows
void OnRecipeIndexReady(std::shared_ptr<Recipes::RecipeIndex const> index);

// The table, null until built; any thread
std::shared_ptr<AuctionRules::Table const> Current();

// playerbots auction ref <item id or link> | sample | dump [<file name>] (read only)
bool HandleRefCommand(ChatHandler* handler, char const* args);
}  // namespace AuctionReference

#endif
