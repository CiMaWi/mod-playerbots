/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GEARLINES_H
#define _PLAYERBOT_GEARLINES_H

#include <cstdint>
#include <optional>
#include <vector>

#include "AuctionBuyList.h"
#include "AuctionIndexRules.h"
#include "CraftedAsks.h"
#include "Define.h"
#include "GearWorthRules.h"

class PlayerbotAI;

namespace GearWorth
{
// What the house offers the bot for its gear (gear WG7, PLAN 3.3)
struct AuctionGear
{
    std::vector<AuctionRules::BuyLine> lines;  // one per slot, the largest surplus first, each naming its auction
    std::vector<std::uint8_t> noOfferSlots;    // without a line: the slots the visit's no_offer rows name
    std::vector<std::uint8_t> slots;           // per line, the equipment slot it replaces (strength SG7's order)
    std::uint32_t offered{0};  // a bit per slot with a line within its ceiling or a gear lot the bot leads a bid on
};

// The bot's thread, once per auction visit and again after a refused gear purchase (R7), at the visit's buy step (I4:
// not in Planner::BuyListOf, which is read away from the auctioneer). Walks the house's listed weapons and armour once
// (O(listed lots)), `only` limiting it to those entries (a test's filter; empty = all; naming no gear: nothing): per
// lot the worth with its suffix (one InputReader), the price and the ceiling; PickPerSlot keeps per slot the offer the
// upgrade rule would wear (R1, R4). A lot in `excluded` (the auctions the core refused on the visit) or gone since the
// snapshot (AuctionIndex::Gone) is no candidate, so after a refusal the slot's next-best piece is its line (EC24). Each
// pick is a gear line naming its auction, with the vendor payout as its excess worth. A slot the bot leads a bid for
// counts as filled. Nothing for a bot that keeps no possessions, may not auto-equip or wears a PvP set
AuctionGear LinesAt(PlayerbotAI* botAI, AuctionIndex::Snapshot const& snapshot, uint8 houseId,
                    std::vector<uint32> const& only, std::vector<uint32> const& excluded, uint64 spendable);

// The bags and gear a player can make (CraftedUses::Pieces), read once per recipe index, reference table and map
// thread; empty until both are built
std::vector<CraftedUses::Piece> const& PiecesNow();

// The bot's thread, once per auction visit after the gear lines: the piece of gear a crafter could make that the bot
// asks for (economy EC55b, CraftedAsks::GearAsk), for the slot that lags most of those not in `offered`. Reads the
// asked slots' pieces with one InputReader; `only` as in LinesAt. None where LinesAt builds nothing for the bot
std::optional<CraftedAsks::Ask> AskAt(PlayerbotAI* botAI, AuctionIndex::Snapshot const& snapshot, uint8 houseId,
                                      std::vector<uint32> const& only, std::uint32_t offered, uint64 spendable);

// The cheapest standing lot of an item in a house, copper (AuctionRules::RankPrice); one the bot leads a bid on counts
// as 1, an offer in reach whatever its price; 0 none
uint64 CheapestLotHere(AuctionIndex::Snapshot const& snapshot, uint32 item, uint8 houseId, uint64 ownGuid);
}  // namespace GearWorth

#endif
