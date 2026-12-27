/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ITEMDEMAND_H
#define _PLAYERBOT_ITEMDEMAND_H

#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

#include "GlyphRules.h"
#include "ItemDemandRules.h"

class Item;
class Player;
class PlayerbotAI;

// Item use WI9a, INTERFACE 2.4: demand for the live bot. The input is read from its bags on its map thread (or on the
// world thread while the map threads wait, as a command does) and given to ItemUse::Demand (ItemDemandRules.h).
// The answer is cached in the bot's BotItems and built again when it is older than DEMAND_REFRESH_MS or when the
// count of the item asked about differs from what the answer saw; every build has its PerfMonitor row "item demand".
// Persistent bots only (WI.9): for every other bot the answer is empty and every item "not mine".
namespace ItemUse
{
struct MarketWant;

constexpr std::uint32_t DEMAND_REFRESH_MS = 10000;  // [E] a sale of many items costs one build

struct DemandHeld
{
    std::uint32_t entry{0};
    std::uint32_t count{0};
};

struct DemandBuilt
{
    DemandAnswer answer;
    std::vector<DemandHeld> held;  // every consumable in the bags when it was built, by entry
    Role role{Role::Melee};
    std::uint32_t earnCopperPerMinute{0};
};

struct DemandCache
{
    DemandBuilt built;
    std::uint32_t builtMs{0};
    bool valid{false};
};

// When the bot's cached answer was built (getMSTime); 0: never
std::uint32_t DemandBuiltMs(PlayerbotAI* botAI);

// A fresh answer from the bot's bags (no cache); withBank: the bank's item slots join the list (the bank's use stock,
// item use WI9b)
DemandBuilt BuildDemand(PlayerbotAI* botAI, Player* bot, bool withBank = false);
// What the bot wants from a market (economy EC59b, ItemMarketRules.h MarketWants): any use item it can use that a
// vendor sells or a player can make, beside what it holds in its bags, bank and mail (the caller read the mail's
// units), less what it makes itself. houseCopper: an item's unit price in the house, 0 none; vendorCopper: the item's
// vendor price given, that price where a spawned vendor stocks it, else 0. Never cached, for a buy list alone: every
// pass has its PerfMonitor row "auction use wants". glyphs: what the bot's talent groups lack and it buys, not one it
// makes (economy EC62c, GlyphReader::WantsOf), read within the same row. The caller includes ItemMarketRules.h
std::vector<MarketWant> MarketWantsOf(PlayerbotAI* botAI, float share,
                                      std::function<std::uint32_t(std::uint32_t)> const& houseCopper,
                                      std::function<std::uint32_t(std::uint32_t, std::uint32_t)> const& vendorCopper,
                                      std::vector<GlyphRules::Want>& glyphs);
// The cached answer; entry: the item asked about (its count is checked against the answer's), 0: none
DemandAnswer const& DemandOf(PlayerbotAI* botAI, std::uint32_t entry = 0);
// Demand's verdict on one item; DemandVerdict::None: not demand's item (not a consumable, not persistent, no index)
DemandVerdict DemandVerdictOf(PlayerbotAI* botAI, std::uint32_t entry);
// One unit's worth to the bot (ItemWorth's useWorthEach), 0: not demand's item
std::uint32_t DemandWorthEach(PlayerbotAI* botAI, std::uint32_t entry);
// Whether a raid is set for the bot (PvE development WPE33): it serves a live purpose Raid, or its guild's next meeting
// is a raid its level is for (WPE32). Demand then wants raid amounts (RaidUsePerHour). Any thread that may read the
// bot's group
bool RaidSet(Player const* bot);
// Whether demand answers for this bot: a persistent bot and a built index
bool DemandAnswers(PlayerbotAI* botAI);
// The units of the item the bags carry that are kept stock (planner PN49, WorldTravel::KeptUnits): every
// hearthstone, food and water up to demand's keep, usable ammunition up to the stock rule's (Planner::StockFor); 0 for
// every other item. One bag count, the cached demand answer, and for ammunition one bag walk
std::uint32_t KeptUnitsOf(PlayerbotAI* botAI, std::uint32_t entry);

// The kept stock per stack, the one marking every destroy of single stacks reads (the loot's space destroy, the room
// before a hand-in): asked of each stack in the bags' order, true when the item's kept units not yet met reach into it
// (WorldTravel::TakeKeptStack), so it stays whole; KeptUnitsOf is read once per item
class KeptStacks
{
public:
    explicit KeptStacks(PlayerbotAI* botAI) : botAI(botAI) {}
    bool Take(Item const* item);

private:
    PlayerbotAI* botAI;
    std::unordered_map<std::uint32_t, std::uint32_t> keptLeft;
};
}  // namespace ItemUse

#endif
