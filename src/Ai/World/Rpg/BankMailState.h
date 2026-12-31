/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BANKMAILSTATE_H
#define _PLAYERBOT_BANKMAILSTATE_H

#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "AuctionLineTypes.h"
#include "BankMailTypes.h"
#include "CraftLineTypes.h"
#include "CraftRules.h"
#include "Define.h"
#include "ObjectGuid.h"
#include "SaleOrderTypes.h"
#include "UnspentRules.h"
#include "VisitState.h"

class PlayerbotAI;

// What a bot knows about its mail and its bank, and the state of a mailbox or bank visit (bank-mail plan). Held per
// bot in PlayerbotAI::bankMail, outside the RPG status: a visit is stepped from any status and a status reset keeps it.
// A bot knows that mail waits and what it expects from it, not what is inside (WB.4).
namespace BankMail
{
struct MailKnowledge
{
    uint16 waiting{0};     // unread mails delivered to its box, counted from the mail list (CountWaitingMail)
    uint32 seenCopper{0};  // worth the bot saw in mail it read and left in the box; in memory only
    // Copper of delivered auction house mail not taken yet (a sale's proceeds, a bid back): the house's notice told
    // the bot of it (auction WA3b; RefreshMailKnowledge counts it from the mail list), the seen mails left out
    uint32 expectedCopper{0};
    uint32 refreshedMs{0};  // when waiting was last counted; 0 = never
    // Needs and errands NR.7, all in memory: the units waiting per item (ReadMailUnits), the mails whose leftovers
    // seenCopper holds and the mails left only for unique copies (skipped while the bot holds them)
    std::vector<WaitingUnits> units;
    std::vector<uint32> seenMails;
    std::vector<uint32> uniqueMails;
};

// An item the bot keeps in its bank for a later level
struct KeptItem
{
    uint32 entry{0};
    uint32 count{0};
    uint32 laterWorth{0};  // copper it is worth to the bot at dueLevel
    uint8 dueLevel{0};
};

// The items due now are read at the reader's level (DueAt), not stored: a level change makes them due
struct BankKnowledge
{
    std::vector<KeptItem> kept;  // the bank items the keep rule keeps now, by later worth (BankRulesInput.h)
    CarriedKeeps carried;        // the bag items it keeps for a later level, for the item usage (ReadCarriedKeeps)
    uint16 freeSlots{0};         // free bank slots: the 28 item slots and the plain bank bags' slots (WR17)
    uint16 slots{0};             // the bank's 28 item slots and its plain bags' slots
    uint32 stockGain{0};         // NR12b: the banked sale stock's listing worth above a vendor's payout, copper
    uint16 stockLots{0};         // AH11f: the bank's stacks of sale stock, a holder's banked lots
    bool built{false};           // set at login (BuildBankKnowledge)
};

// The mail's own data of a mailbox visit (MailVisit.h; the lifecycle is BotBankMail::visit). The plan is recomputed
// from the live list at every step; this keeps only what the list cannot tell: the steps already answered and the
// takes the server refused, so nothing is sent twice.
struct MailVisitData
{
    uint32 stepTick{0};  // the world tick (game time ms) the awaited step was queued in; answered in a later tick
    Step awaiting;
    uint32 moneyBefore{0};              // the bot's copper when the awaited step was queued
    MailOptions options;                // mails per visit and this visit's refused takes
    std::vector<Step> answered;         // never queued again on this visit
    std::vector<MailVerdict> verdicts;  // the first plan's mails, with what was really taken from each
    bool planned{false};
    std::optional<uint32> toldMs;  // since when the first plan waits for the orders of the bot's mails (guilds WGU6g)
    uint32 mailsOpened{0};
    uint32 moneyTaken{0};  // copper
    uint32 itemsTaken{0};
    // Guilds WGU4a: the mail to send once the takes are done, tried once; its end goes to BotBankMail::lastSend
    std::optional<MailSendOrder> send;
    std::vector<WaitingUnits> sendUnits;  // what each queued item was: a sent item is gone from the bot
    bool sendAwaited{false};              // the send is queued and not answered; moneyBefore and stepTick are its own
    // Guilds WGU4c: the mails of the bot's guild orders go last, each order once, a stack split for one first
    std::vector<uint32> ordersTried;
    uint32 splitGuid{0};    // the stack whose split is awaited; 0: none
    uint32 splitOrder{0};   // for this order
    uint32 splitBefore{0};  // the stack's units before
};

// The bank's own data of a banker visit (BankVisit.h; the lifecycle is BotBankMail::visit). Items move in place, so
// the plan is recomputed from the live bags and bank before every move; this keeps only what they cannot tell: the
// items already moved or refused, so none is tried twice, and the first plan's items with what was really done with
// each (the `bank` decision rows).
struct BankVisitData
{
    std::vector<uint32> moved;          // item low guids moved on this visit
    std::vector<uint32> refused;        // item low guids the core refused to move
    std::vector<BankVerdict> verdicts;  // the first plan's items, with what was really done with each
    bool planned{false};
    uint32 deposited{0};
    uint32 withdrawn{0};
    std::vector<SpaceAnswer>
        space;                // professions WR17: the bank-space steps taken, then the decision that stopped them
    bool spaceDone{false};    // the bank-space rule has nothing more to do on this visit
    bool auctionNext{false};  // NR12b: an auction errand of the trip follows (KeepBotIn::auctionNext)
};

// The craft's own data of a craft visit (CraftVisit.h, professions WR7; the lifecycle is BotBankMail::visit): one
// recipe or one processing spell, cast up to `wanted` times. The bags are read before and after each cast, so this
// keeps only the counts the next read is compared with.
struct CraftVisitData
{
    uint32 spell{0};
    uint32 source{0};  // a processing cast's item entry; 0 = a recipe
    uint32 wanted{0};  // casts asked for
    uint32 made{0};
    uint32 refused{0};        // casts the core did not start, or that made nothing
    uint32 castMs{0};         // when the awaited cast started
    uint32 castBoundMs{0};    // how long it may stay current: the step bound or its cast time, the larger
    bool cut{false};          // a fight cut the awaited cast (ED10b)
    uint32 productBefore{0};  // the product's count in the bags before the cast
    uint32 sourceBefore{0};   // the first reagent's or the processed item's count before the cast
    uint32 guildOrder{0};     // the guild order the casts are for (guilds WGU4c); 0 = the bot's own craft
    int32 lastResult{-1};     // the last refused cast's SpellCastResult, -1 = none
    uint8 runeSlot{0};        // a rune's cast (KD4b): the equipment slot of the weapon it goes on
    uint32 fire{0};           // the spell that lights the station where the bot stands first (WR15); 0: none or lit
    bool forSale{false};      // the casts are for sale, set as the visit begins (EC40b)
    uint64 copperEach{0};     // a product's materials' cost then, copper (AuctionMemory::Made)
};

// What the rows of an ask say beside its terms (auction house AH14c): whether its price was made up, the percent one
// unsold step lowers it by now and the lot's disenchant worth (copper)
struct AuctionAskNotes
{
    bool madeUp{false};
    uint32 stepPercent{0};
    uint32 disenchant{0};
};

// The auction's own data of an auctioneer visit (AuctionVisit.h, auction house WA3b; the lifecycle is
// BotBankMail::visit). The bag stock is read anew at every step; this keeps the stacks looked at, so none is listed or
// held twice, and the awaited listing, whose stack the next read no longer finds once the core took it. The buy step
// after it (WA4b) keeps the lines decided, so each is decided once, the auctions the core refused, so a refused line is
// decided again at the next offer (AH19), and the awaited bid or buyout.
struct AuctionVisitData
{
    uint32 stepTick{0};  // the world tick (game time ms) the awaited listing was queued in
    uint32 awaiting{0};  // the awaited listing's item low guid; 0 = none
    uint32 awaitingEntry{0};
    uint32 ask{0};  // its buyout, copper
    uint32 floor{0};
    uint32 chance{0};          // its sale chance at its duration, permille (the chance row, AH6)
    uint32 hours{0};           // its duration
    uint32 listingsBefore{0};  // the add hook's count of the bot's listings when it was queued (AuctionMemory::Taken)
    uint32 moneyBefore{0};     // the bot's copper when it was queued
    bool relist{false};        // listed again after an expiry
    AuctionAskNotes notes;     // its rows' notes
    // Its terms (AH11c, the terms row): the price's choice (AuctionWords::Reason), the start bid, the belief (copper,
    // the lot) and the state's nominal hours
    uint8 way{0};
    uint32 startBid{0};
    uint32 belief{0};
    uint32 stateHours{0};
    // The stack listed in lots of the bot's size (AuctionRules::LotUnits): its low guid and the lot's units
    uint32 lotStack{0};
    uint32 lotUnits{0};
    std::vector<uint32> tried;  // item low guids listed, held or refused on this visit; a stack listed in lots once
                                // its last lot is asked
    uint32 posted{0};
    uint32 held{0};
    uint32 heldInBags{0};  // of them the lots that stay in the bags (not the ones marked to the bank): PW12's record
    uint32 refused{0};     // listings the core did not take (a refused purchase writes a `refused` row, AH19)
    uint32 deposits{0};    // copper the listings cost
    // The buy step (WA4b)
    bool buying{false};
    std::vector<uint32> only;  // the GM command's entries (a test's filter of lines and gear); empty = every one
    uint64 kept{0};            // copper the market leaves in the purse (UpkeepNeeds::MarketKept), read once
    uint32 openBids{0};        // the index's open bids of the bot at the first buy step, plus those placed since
    bool bagTaken{false};      // one bag per visit
    // Gear (WG7): the gear lines, built once after the buy list's lines (GearWorth::LinesAt); one purchase per visit
    std::vector<AuctionRules::BuyLine> gearLines;
    bool gearBuilt{false};
    bool gearTaken{false};
    // Guilds WGU5b: the gear lines a guildmate may pay for; also those of a bot that has no gold for any
    std::vector<AuctionRules::BuyLine> giftGear;
    bool giftTaken{false};  // it bought what it gives a guildmate (Guilds::NextGiftBuyout); one purchase per visit
    // Economy EC55b (EC.22): the bag and the piece of gear a crafter could make that the bot asks for at this visit
    // (CraftedAsks.h), each chosen once; 0 = none. gearOffered: a bit per slot the visit found an offer for
    bool bagAskBuilt{false};
    uint32 bagAsk{0};
    uint32 bagAskWorth{0};
    uint32 gearAsk{0};
    // Profession coverage WPC48: the gem or scroll nobody lists that the bot asks for at this visit; 0 = none
    uint32 upgradeAsk{0};
    uint32 gearOffered{0};
    // Resale (AH22): a flipper's lines, built once after the gear lines (AuctionVisit.cpp BuildResaleLines); one
    // purchase per visit
    std::vector<AuctionRules::BuyLine> resaleLines;
    bool resaleBuilt{false};
    bool resaleTaken{false};
    bool saleBuilt{false};  // economy EC40b: the sale orders (BotBankMail::saleRun) built once, after the resale lines
    // Profession coverage WPC18: the green the visit's line names, to disenchant for its path (AuctionVisit.cpp
    // BuildGreenLine, built once with the gear lines); 0 = none
    uint32 greenItem{0};
    std::vector<uint64> decided;          // the lines decided on this visit (AuctionRules::DecidedKey)
    std::vector<uint32> refusedAuctions;  // auctions the core refused on this visit: no line chooses them again
    uint64 awaitKey{0};                   // the awaited line's DecidedKey: a refusal opens the line again
    uint32 awaitAuction{0};               // the awaited bid or buyout's auction id; 0 = none (awaitingEntry: its item)
    uint32 awaitPrice{0};                 // its price, copper
    uint32 awaitCeiling{0};               // the line's ceiling for the units the lot covers
    uint32 awaitCost{0};                  // the line cost (the price less the worth of units beyond the need)
    uint32 awaitSpendable{0};             // the gold the market could spend at the choice
    uint8 awaitKind{0};                   // AuctionRules::BuyKind
    uint8 awaitReason{0};                 // AuctionWords::Reason of a bid: why not the buyout
    uint32 awaitFactor{0};                // the line's need factor against the exchange, percent (the factor row, AH9)
    uint8 awaitOwner{0};                  // AuctionRules::LineOwner (the factor row, AH11e)
    uint32 awaitWorth{0};  // the drawn worth for the units the lot covers, copper at the neutral exchange
    uint32 awaitUnits{0};  // the lot's units
    uint8 awaitSlot{AuctionRules::NO_USE_SLOT};  // the line's use slot (the buy row)
    bool awaitBag{false};
    bool awaitGear{false};
    bool awaitResale{false};
    bool awaitGift{false};
    bool awaitGreen{false};  // the awaited purchase is the green line's: the green is marked to disenchant
    uint32 awaitAge{0};      // seconds since the index publication its offer came from (AH19)
    uint32 bidError{0};      // the core's AuctionError answer to it; 0 = none (PlayerbotAI::HandleBotOutgoingPacket)
    uint32 bought{0};        // buyouts the core took
    uint32 bids{0};          // bids the core took
    uint32 spent{0};         // copper they cost
};

// Strength SG7 (PLAN 3.4): the buy trip the planner ordered (ErrandPurpose::StrengthGear), from its errand's start
// until the strength goal ends (Planner::OnStatusEnd writes its end row and clears it); any other errand start clears
// it too. While it is on, the auction visit's gear lines buy for every slot behind, the worst first (AuctionVisit.cpp)
struct StrengthTrip
{
    bool on{false};
    bool reached{false};  // the visit's gear step ran
    uint32 purchases{0};  // gear buyouts and bids the core took, one per slot
    uint32 spent{0};      // copper they cost
};

// Economy EC15b (EC.12): the lagging line's town run the errand trip planned (NoteTownRun, at every trip's plan): its
// craft, the casts and the units held at the start, and the stop's post of what its crafts made (a second auction
// visit after them, PostsAfterCraft). The craft stop tries the run's craft first (BeginQueuedCraft)
struct TownRun
{
    uint32 recipe{0};     // the run's craft (a skill path recipe key); 0 = no run on this trip
    uint32 casts{0};      // falls at the auction visit to what the house gives (economy ED5c, RunCastsLeft)
    uint32 lag{0};        // the line's lag at the plan: the need that put the craft into the run
    bool post{false};     // the run's craft stop has an auctioneer: its crafts post after them
    bool crafted{false};  // the run's craft visit began
    uint32 left{0};       // economy 3 EF2: from then on the casts not made yet: their reagents stay claimed
    uint8 lastWord{0};    // the last town row's word and recipe: the row is written once per change
    uint32 lastRecipe{0};
    std::vector<std::pair<uint32, uint32>> held;  // per reagent: units in the bags, the bank and the mail at the plan
    // Per reagent: the units the plan buys at a supply vendor (EC21) and has not bought yet
    std::vector<std::pair<uint32, uint32>> vendor;
    // Economy EC61: the line this run was planned from, its craft's visit running, and a visit of the trip that was
    // interrupted since the plan
    WorldTravel::CraftTried planned;
    WorldTravel::CraftReagent herb;  // economy ED5d: what the run mills before its craft; Takes 0 = nothing
    bool milled{false};              // its milling visit began
    WorldTravel::CraftPart part;     // economy ED5a: the part the run makes; it outlives the run (KeptPart)
    WorldTravel::CraftKept kept;     // economy 3 EF2: an earlier run's casts not made; it outlives the run (KeptRun)
    bool open{false};
    bool cut{false};
    std::vector<uint32> orders;  // guilds WGU4c: the guild orders a craft visit of the trip began for, each once
};

struct GuildBankState;  // GuildBankVisit.h

// A guild order's mail that was queued without a clear answer of the core
struct UnansweredSend
{
    MailSendOrder send;
    uint32 moneyBefore{0};  // the bot's copper when it was queued
    uint32 tick{0};         // the world tick (game time ms) it was queued in
};

struct BotBankMail
{
    MailKnowledge mail;
    BankKnowledge bank;
    VisitState visit;  // the one visit the driver runs (Visit.h), of any kind
    MailVisitData mailData;
    MailSendResult lastSend;  // None again when a visit with a new order begins; it outlives a reset
    // Guilds WGU4c: until the bags or the purse show whether it went
    std::optional<UnansweredSend> unansweredOrder;
    // Guilds WGU5c: the gift of gold the bot mailed last. It has no item whose absence would stop a second mail while
    // the published orders still show it
    uint32 goldOrderSent{0};
    BankVisitData bankData;
    CraftVisitData craftData;
    AuctionVisitData auctionData;
    StrengthTrip strengthTrip;
    TownRun townRun;
    WorldTravel::CraftTried triedRun;  // economy EC61: the line of the last town run that made nothing
    SaleInputs::Run saleRun;           // economy EC40b: the products the trip buys inputs for, crafts and posts
    // Planner PN9: the crafts whose last visit made nothing for the station's or the core's own answer, each with the
    // state it ended at; the craft queue skips them until that state changes (CraftVisit.cpp, QueuedCraft)
    std::vector<CraftRules::FailedCraft> failedCrafts;
    // Planner PW12: the mail and auction visits that ended with their worth unspent, each with the state it ended at;
    // that worth counts toward no errand offer until the state changes (UnspentRules.h; NewRpgErrandStart.cpp)
    UnspentRecord unspent;
    // Profession coverage WPC18: the entries of greens the bot bought at auction to disenchant for its skill path,
    // oldest first; item use gives them to the disenchant outlet, never to a vendor, the auction or a slot. A mark ends
    // with the disenchant that takes the last held unit (CraftVisit.cpp WriteCraftEnd) or with a lost bid
    // (AuctionVisit.cpp Outbid). In memory only
    std::vector<uint32> disenchantBought;
    // Guilds WGU2b: what the bot knows of its guild's bank, the question it has on its way there and its visit; null
    // until it asks for the first time. It outlives a reset: a move queued before one still ends with its mark
    std::shared_ptr<GuildBankState> guildBank;
};

// WPC18: the greens bought to disenchant the bot remembers at most; the oldest is dropped
constexpr std::size_t DISENCHANT_BOUGHT_MAX = 8;

inline bool BoughtToDisenchant(BotBankMail const& state, uint32 entry)
{
    return std::find(state.disenchantBought.begin(), state.disenchantBought.end(), entry) !=
           state.disenchantBought.end();
}

inline void MarkBoughtToDisenchant(BotBankMail& state, uint32 entry)
{
    if (BoughtToDisenchant(state, entry))
        return;
    if (state.disenchantBought.size() >= DISENCHANT_BOUGHT_MAX)
        state.disenchantBought.erase(state.disenchantBought.begin());
    state.disenchantBought.push_back(entry);
}

// A visit of any kind runs: the one test the AI update makes while none does
inline bool VisitRuns(BotBankMail const& state) { return state.visit.phase != VisitPhase::None; }

// At login, on the world thread: the bank's kept items and free slots and the waiting mail, from what the character
// load brought (no query)
void BuildBankKnowledge(PlayerbotAI* botAI);

// The stock kinds (Planner::StockMask) the full bags still refuse, read from the live bags; a record a free slot or a
// lot that fits has ended is dropped (RefusedKinds). The bot's own map thread or the world thread
std::uint16_t RefusedNow(PlayerbotAI* botAI);

// The visits ended since the server start, by kind and end (any thread)
using VisitEndCounters = std::array<std::atomic<uint32>, VISIT_END_COUNT>;
std::string DescribeVisitCounters(VisitKind kind, uint32 started, VisitEndCounters const& ended);

// The bot's map thread, in every AI update while a visit runs, whatever engine runs (the stepping engine does not run
// in combat or dead): ends a visit at its deadline, at death or on another map, with its row
void WatchVisits(PlayerbotAI* botAI);
// The world thread or the bot's map thread, before its state is dropped (a far teleport, Reset(true), a logout) or
// at a near teleport: ends a running visit of any kind with its row
void EndVisits(PlayerbotAI* botAI, VisitEnd end);
}  // namespace BankMail

#endif
