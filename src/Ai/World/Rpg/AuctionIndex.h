/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AUCTIONINDEX_H
#define _PLAYERBOT_AUCTIONINDEX_H

#include <cstdint>
#include <memory>
#include <vector>

#include "AuctionIndexRules.h"

class AuctionHouseObject;
class ChatHandler;

// The auction house price index (PLAN 3.3): fed on the world thread by the core's auction hooks and one walk at
// startup, published every Playerbots.Auction.Market.PublishSeconds as an immutable snapshot. Nothing but the world
// thread touches the core's auction maps; every other reader takes Current().
namespace AuctionIndex
{
// The latest snapshot, set from startup on; any thread
std::shared_ptr<Snapshot const> Current();

// World thread: the distinct house objects; with AllowTwoSide.Interaction.Auction every id gives the neutral one, so a
// walk over the three ids would see each auction three times (WAL1)
std::vector<AuctionHouseObject*> Houses();

// World thread, from the module's world update: a timer add; every PublishSeconds a refresh and a publication
void Update(std::uint32_t diff);

// World thread: a publication now, the same work as Update's (the auction fixture's check reads the index right after
// an act, WA1c)
void PublishNow();

// An item entry's kind from its template (AH.4); none for an entry without one. Any thread (the templates are read
// only)
KindKey KindOfEntry(std::uint32_t item);

// World thread, the auction fixture's `listed` seam (AH6, test only): credits hours of listing to the item's record and
// its kind's, then publishes; false for an item without a kind or no hours
bool CreditListing(std::uint32_t item, double hours);

// World thread, the auction fixture's `stood` seam (AH8, test only): the item's offers taken that many seconds earlier,
// then publishes, so their standing price is known without waiting; the offers moved
std::size_t Backdate(std::uint32_t item, std::int64_t seconds);

// World thread, the auction fixture's `aged` seam (AH11f, test only): the item's sales taken that many seconds earlier,
// then publishes, so its long memory holds them and its short one not; the sales moved
std::size_t AgeSales(std::uint32_t item, std::int64_t seconds);

// World thread, the auction fixture's `standin bid .. unseen` seam (economy-2 EDL1, test only): publications keep the
// bid and bidder they knew of this auction, so a visit finds a bid the index does not show
void HoldBid(std::uint32_t auctionId);

// Any thread, the auction visit's on the bot's map thread (EC39): an ask left unbought goes into a small inbox under a
// lock, which the world thread drains into the book at its next publication; no visit writes the book. A full inbox
// drops the ask (counted, logged at the publication)
void NoteUnmetAsk(UnmetAsk const& ask);

// Any thread, the auction visit's on the bot's map thread (EC47): a purchase the core took answers the buyer's ask of
// the item; the note goes through the same inbox, in order behind the buyer's earlier asks, and the book ends the ask
void NoteServedAsk(std::uint32_t item, std::uint64_t buyer);

// Any thread, the buyer's on its map thread (EC24): whether the auction left the house since the snapshot, sold,
// cancelled or expired, so a buyer leaves it out at once instead of at the next publication. The world thread's removal
// hook marks it in a small lock-free table, one relaxed load here; a later removal may take its mark (then the core's
// refusal answers, as before). Never true of a standing auction: the core does not reuse an auction id while it runs
bool Gone(std::uint32_t auctionId);

// World thread, the auction fixture's `asked` seam (EC39, test only: asks without a buyer's visit, for EC19's and
// EC40b's cases): that many asks left unbought of the item, each of units at limitEach per unit, then publishes; the
// item's asks published now
UnmetAsks CreditAsks(std::uint32_t item, std::uint32_t limitEach, std::uint32_t units, std::uint32_t count);

// playerbots auction index <item id or link>: prints an item's entry from the snapshot (read only) and its records with
// the sale chance at 12, 24 and 48 h
bool HandleIndexCommand(ChatHandler* handler, char const* args);
}  // namespace AuctionIndex

void AddSC_auction_index();

#endif
