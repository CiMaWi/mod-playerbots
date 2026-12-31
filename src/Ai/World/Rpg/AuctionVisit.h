/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AUCTIONVISIT_H
#define _PLAYERBOT_AUCTIONVISIT_H

#include <optional>

#include "AuctionMemory.h"
#include "Define.h"
#include "Visit.h"

struct AuctionEntry;
class ChatHandler;
class Item;
struct ItemTemplate;
class Player;
class PlayerbotAI;

namespace AuctionIndex
{
struct AuctionFacts;
struct Snapshot;
}  // namespace AuctionIndex

namespace AuctionRules
{
struct Fees;
struct Table;
}  // namespace AuctionRules

// The auctioneer visit (auction house WA3b): a selling trip's stop at an auctioneer. Once in reach the bot lists its
// bag stock (the carried keeps of AuctionStock) one stack per step through the core's sell packet, at the price
// AuctionRules::Ask gives at this house (its fees, the cheapest competing buyout, the seller's expiry memory); a
// stack Ask holds gets a `hold` decision row and stays. A listing or a purchase the core took renews the visit's limit,
// and a visit that never came into reach ends `unreached`. The driver is Visit.h's; the row of the visit is
// AuctionVisitRow.
namespace BankMail
{
struct TownRun;

using AuctioneerSpot = VisitSpot;
// The nearest auctioneer serving the bot within yards of a place (an errand stop's own); distance is from the bot
std::optional<AuctioneerSpot> AuctioneerSpotNear(Player* bot, uint32 mapId, float x, float y, float z, float yards);
// World thread or the bot's map thread: starts the visit; false while a visit of any kind runs
bool BeginAuctionVisit(PlayerbotAI* botAI, AuctioneerSpot const& spot);
// GM console `playerbots auction visit <bot> [<item> ...]`: the visit at the nearest auctioneer serving the bot within
// the command's reach (VISIT_COMMAND_REACH_YARDS); answers `AUCTION visit <bot>: started ..` or `.. refused, <reason>`.
// Items (a test's filter, WA4b, WG7) make the buy step decide those lines alone and walk only those entries for gear
// (none of them weapon or armour: no gear step). `far` (a test's start, AH3) starts the
// visit at any distance the search finds, as an errand's visit starts wherever the stop's spot finds the bot
bool HandleAuctionVisitCommand(ChatHandler* handler, char const* args);
// The bot's map thread: the copper the market leaves in the purse, from the trip's needs list (ErrandNeeds, cached per
// trip state); without a needs list nothing is spendable
uint64 MarketKeptNow(PlayerbotAI* botAI);
// World thread, the fixture's `grow` verb (a test seam, AH3): a bot under a test constraint whose next listing of the
// item goes out finds its stack grown by the units right after the sell packet is queued
void ArmAuctionGrow(Player* bot, uint32 entry, uint32 units);
// The bot's map thread: what listing the units is worth as stock away from the auctioneer (AH.37, AH11d), the seller's
// own terms at its belief with the shelf unread, after extraSteps more unsold steps (NR.8's margin): a lot is stock
// exactly when the visit would list it on an empty shelf (AuctionRules::StockWorthWithin)
uint32 AwayWorth(PlayerbotAI* botAI, ItemTemplate const* proto, uint32 units, uint32 vendorPayout, uint32 extraSteps,
                 AuctionRules::Fees const& fees, AuctionRules::Table const* reference,
                 AuctionIndex::Snapshot const* index);
// The bot's map thread. Economy EC17: the units of an entry the trip's town run (BankMail::TownRun) claims, its casts
// times the units a cast uses, while the run stands (the next trip's plan replaces it), and the herb it mills until it
// is milled (ED5d); 0 for an entry the run does not use. The auction step bought them or the supply vendor sold them
// for the run (EC42's run: a planned 20-cast run listed its vials and thread above the vendor's payout and made 2 to 7
// casts). From its craft visit on only the casts it did not make (economy 3 EF2, CastsUnmade), so the rest of a whole
// lot is for sale; those stay claimed after the run too (WorldTravel::KeptRun). Economy ED5a: a run that made a
// part claims the units the path's next craft wants of it, also after the run while that craft stays the next
// (WorldTravel::KeptPart). The visit lists only the units beyond them (ListUnits), and a vendor buys none of the entry
// (ItemUsageValue: the kept path knows no made part until the next plan)
uint32 TownRunUnits(TownRun const& run, uint32 entry);
// Economy ED5c: the units the run buys of an entry for its casts, held ones included, until its craft: its own
// reagents and the herb it mills (ED5d), not the part it claims for a later craft (TownRunUnits)
uint32 RunBuyUnits(TownRun const& run, uint32 entry);
// Any thread. Whether a published lot is one the bot can buy now: not ended, not gone since the snapshot, not its own
// (`memory`, the bot's listings: the index knows no owner)
bool StillForSale(AuctionIndex::AuctionFacts const& lot, AuctionMemory::SellerMemory const& memory, int64 now);
}  // namespace BankMail

// The sellers' expiry memories (AuctionMemory.h), one per character that listed since the server start
namespace AuctionMemory
{
// Any thread: what the seller remembers of the item
ItemMemory Of(uint32 sellerLow, uint32 entry);
// Any thread: the seller's last made lot of the item (AH11g); copperEach 0: none
MadeLot MadeOf(uint32 sellerLow, uint32 entry);
// The bot's map thread (a skill path's inputs, AH11g): a copy of the seller's whole memory, empty without one
SellerMemory MemoryOf(uint32 sellerLow);
// The bot's map thread or the world thread, a craft visit's end (AH11g): the materials' cost per unit of the product
// its casts made, and whether a craft for sale made it
void Made(uint32 sellerLow, uint32 entry, uint64 copperEach, bool forSale);
// What the core's hooks took of a bot's own packets, the visit's proof of an answer. Kept for the server's run, apart
// from the listings above, so a sale or a removal in between loses none of it
struct Taken
{
    uint32 listings{0};   // its listings the add hook saw
    uint32 listed{0};     // the item entry of the last of them
    uint32 boughtOut{0};  // the auction id of its last won buyout
    uint32 seconds{0};    // the running seconds of the last listing, as the core set its end (AH11c)
};
// Any thread
Taken TakenOf(uint32 botLow);
// World thread, from the core's auction hooks (AuctionIndex.cpp): a bot's listing, and the sale, expiry or removal
// of a listing a bot made; each with the seller's event row when it is online (AuctionPost, AuctionSale,
// AuctionExpire)
void Listed(AuctionEntry const* auction);
void Sold(AuctionEntry const* auction);
void Expired(AuctionEntry const* auction);
void Removed(AuctionEntry const* auction);
// World thread, from the won and outbid mails' hooks (WA4b), online players only: AuctionBuy (a buyout) or AuctionWon
// (the leading bid at the end) of the buyer, AuctionOutbid of the bidder a higher bid displaced
void Won(AuctionEntry const* auction, Player* buyer);
void Outbid(AuctionEntry const* auction, Player* bidder, uint32 newPrice);
// The bot's map thread: its auctioneer visit held a stack of the item (AuctionMemory.h, SellerMemory::Held)
void Held(uint32 sellerLow, uint32 entry);
// World thread, the fixture's `forget` verb (AH11d): the item's last unsold step taken that many seconds earlier; the
// steps the seller remembers now, none without a step
std::optional<uint32> Backdate(uint32 sellerLow, uint32 entry, std::int64_t seconds);
// The bot's map thread (a stack read for the auction): first draws the reactions to its unsold listings (AH11d), then
// whether this stack is a lot it chose to sell to a vendor, which is no auction stock
bool UnsoldToVendor(PlayerbotAI* botAI, Item const* item);
// The bot's map thread, a stack of sale stock read in the bags or the bank (AH11f): whether a holder keeps it in its
// bank. A carried stack the unsold reaction or the visit marked for the bank is kept while the bank has room; else one
// judgement per stack, side and hold period (AuctionRules::BanksCarried, KeepsBanked; AuctionRules::HOLD_PERIOD) with
// its `auction` row `chance` `bank`, and a carried stack the bank gave out to list in the period is not banked again.
// A read in the bank clears the stack's mark
bool HolderKeeps(PlayerbotAI* botAI, Item const* item, bool inBank);
// The bot's map thread: the auction visit held a carried stack for the bank, kept for the next bank stop
void MarkToBank(PlayerbotAI* botAI, Item const* item);
}  // namespace AuctionMemory

#endif
