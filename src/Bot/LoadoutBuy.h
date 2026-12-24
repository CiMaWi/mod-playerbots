/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOADOUTBUY_H
#define _PLAYERBOT_LOADOUTBUY_H

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "LoadoutBuyPick.h"
#include "LoadoutStoreRules.h"
#include "ObjectGuid.h"

class Item;
class Player;

// Loadouts WLO6a: the PvP item a bot buys next (LoadoutRules::PickBuys over the PvP gear catalogue), read from the game
// once and kept per bot, so the needs (map threads) never score the catalogue. WLO6b: each pick names the vendor.
namespace Loadout
{
// An item of a PvP set
struct SetEntry
{
    uint32_t entry = 0;
    int32_t randomProperty = 0;
    Item const* item = nullptr;  // the piece itself, where it exists: its gems and enchants count
};
// World thread: what the bot buys next with this purse for this set, largest gain first. atVendors false (a test
// server's shop, Debug/PvpTestShop): the whole catalogue for honor and arena points alone, no vendor named. The refused
// entries are not offered
std::vector<LoadoutRules::BuyChoice> PicksFor(Player* bot, std::array<SetEntry, LoadoutStoreRules::SLOTS> const& set,
                                              LoadoutRules::BuyCost const& purse, bool atVendors,
                                              std::vector<uint32> const& refused = {});

// World thread: the bot's picks now (its PvP set, honor, arena points, gold, rating, reputation; the PvP weights of its
// PvP spec), kept for BuyPickOf. A slot the set leaves empty
// counts as what the bot wears there. A bot that wants no set (LoadoutRules::WantsSet: no piece, no arena team, no
// battlegrounds), or with nothing to pay with, has none. Below the level cap it chooses from PvpCatalogue::BelowCap.
// Scores only the offers the wallet, the level and the rating allow and a vendor sells: the nearest spawn that trades
// with the bot of an entry that sells the item at its catalogue price (its gold with that vendor's reputation discount;
// before the planner's index is built the pick names no vendor). Marks items (TokenCost) are not offered
void RefreshBuyPick(Player* bot);

// Any thread: the picks the last refresh kept (largest gain first), empty before one
std::vector<LoadoutRules::BuyChoice> BuyPickOf(uint32_t guid);

// Any thread: the PvP set of a bot that buys at the honor vendors, as the last refresh saw it; empty optional: honor
// buys this bot nothing (it wants no set, or the ladder grants it). Outdoor PvP weighs honor by it
struct SetPiece
{
    uint32_t invType;
    uint32_t itemLevel;
};
std::optional<std::vector<SetPiece>> HonorSetOf(uint32_t guid);

// World thread, every world tick: every online random bot's pick, and the glyphs its talent groups lack
// (GlyphReader::Refresh), refreshed once per 300 s, at most 4 bots a tick; returns at once between rounds
void UpdateBuyPicks(uint32_t diff);

// The bot's logout: its picks dropped
void ForgetBuyPick(uint32_t guid);

// Map thread (the errand visit, the bot beside a vendor that sells the pick): the pick bought there and put into the
// PvP set (store set 1) under its key, queued as one world-thread operation: the core's purchase (honor, arena points
// and gold as BuyItemFromVendorSlot charges them, at the vendor's row of the pick's price) and the store move are one
// step, so no mover touches the bought item in the bags. A set-1 item under that key goes to the bags first. The
// operation writes the rows: decision upkeep buy (reason pvp_gear, value the gold charged, alternatives honor, arena
// and the key; ref the item) and Loadout pvp stored id 0, else decision upkeep skip with a pvp_* reason
void QueuePurchase(Player* bot, ObjectGuid vendor, LoadoutRules::BuyChoice const& choice);

// Loadouts WLO7, test-only (a test server's ladder grant, fixture pvpset): what one grant did
struct PvpGrant
{
    uint32_t kept = 0;
    uint32_t added = 0;
    uint32_t replaced = 0;
    uint32_t discarded = 0;
    uint32_t held = 0;      // the items set 1 holds after it
    uint32_t enchants = 0;  // the pass over the set (none when nothing changed): its pieces with an enchant, the gems
    uint32_t gems = 0;      // set, and the gems whose condition does not hold (a meta gem)
    uint32_t inactive = 0;
    std::string slots;    // <key>:<entry>,.. of set 1 after it
    std::string refused;  // <key>:<why>,..
    bool Changed() const { return added || replaced || discarded || enchants || gems || !refused.empty(); }
};

// World thread, test-only: store set 1 made the wanted entries (per key, 0: none; LoadoutGrantRules::PlanOf): an equal
// entry kept, so a repeated grant creates nothing; every other stored item discarded (LoadoutStore::Discard, one
// batch), then each new item created into its key (LoadoutStore::Add, a second batch: a replace is two) with a Loadout
// `pvp stored` id 1 row. A changed set, and one stored bare, is enchanted and gemmed as a whole by the active spec's
// PvP weights (PlayerbotFactory::EnchantAndGem, arena ladder VL21), the kept items too: a meta gem's condition counts
// over the set. The store refuses every move while the bot wears its PvP set
PvpGrant GrantPvpSet(Player* bot, std::array<uint32_t, LoadoutStoreRules::SLOTS> const& wanted);
}  // namespace Loadout

#endif
