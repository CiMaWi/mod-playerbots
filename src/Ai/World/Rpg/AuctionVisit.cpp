/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AuctionVisit.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "AuctionBuyList.h"
#include "AuctionConfig.h"
#include "AuctionHouseMgr.h"
#include "AuctionIndex.h"
#include "AuctionPricing.h"
#include "AuctionReference.h"
#include "AuctionRules.h"
#include "AuctionSeller.h"
#include "Bag.h"
#include "BankMailService.h"
#include "BankMailState.h"
#include "BankRules.h"
#include "BankRulesInput.h"
#include "BankVisit.h"
#include "BotKind.h"
#include "CellImpl.h"
#include "Chat.h"
#include "CraftRules.h"
#include "CraftVisit.h"
#include "Creature.h"
#include "EnchantPieces.h"
#include "ErrandRules.h"
#include "EventLog.h"
#include "GameTime.h"
#include "GearLines.h"
#include "GlyphReader.h"
#include "GreenBuyRules.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "GuildBankStore.h"
#include "GuildGiftVisit.h"
#include "GuildOrderAsk.h"
#include "GuildOrderBoard.h"
#include "Item.h"
#include "ItemAnswerLive.h"
#include "ItemUsageValue.h"
#include "Log.h"
#include "MailVisit.h"
#include "Map.h"
#include "MarketRules.h"
#include "NewRpgErrandInternal.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "PerfMonitor.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerRecipes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ProfessionConfig.h"
#include "SaleInputRules.h"
#include "SkillPathLive.h"
#include "StrengthBuy.h"
#include "StrengthRead.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "Transport.h"
#include "UpkeepNeedRules.h"
#include "VisitLifecycle.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldPacket.h"
#include "WorldSession.h"

namespace AuctionMemory
{
namespace
{
// One memory per seller that listed while online, by the guid's counter. Written by the auction hooks on the world
// thread, read by the bots' map threads (their stock reads and asks)
std::shared_mutex sellersLock;
std::unordered_map<uint32, SellerMemory> sellers;
std::unordered_map<uint32, Taken> takenByBot;  // by the guid's counter, under sellersLock too

std::int64_t GameNow() { return static_cast<std::int64_t>(GameTime::GetGameTime().count()); }

Player* OnlineSeller(AuctionEntry const* auction) { return ObjectAccessor::FindConnectedPlayer(auction->owner); }

// An unsold lot (AH11d): the expiry hook runs on the world thread, maybe for an offline seller, while the reaction's
// draw reads the bot's purse, so the hook keeps the lot and the bot's map thread draws it (DrawUnsold)
struct UnsoldLot
{
    uint32 entry{0};
    uint32 auctionId{0};
    uint32 itemGuid{0};  // the lot the expiry mail brings back: the same item
};
constexpr std::size_t UNSOLD_LOTS_MAX = 16;  // [E] the lots a seller keeps per list; the oldest goes first
// By the guid's counter, under sellersLock: lots whose reaction is not drawn yet, and lots the bot chose to sell to
// a vendor until the item's next unsold step or sale
std::unordered_map<uint32, std::vector<UnsoldLot>> unsoldByBot;
std::unordered_map<uint32, std::vector<UnsoldLot>> toVendorByBot;
// By the guid's counter, under sellersLock (AH11f): lots a holder keeps in its bank, the unsold reaction's and the
// visit's holds, until the bank reads them or the item's next unsold step or sale; and the holder's judgement of each
// stack it read, one per stack, side and hold period (HolderKeeps), the newest last
std::unordered_map<uint32, std::vector<UnsoldLot>> toBankByBot;
struct HoldJudgement
{
    uint32 itemGuid{0};
    std::int64_t period{0};
    bool inBank{false};
    bool keeps{false};
};
constexpr std::size_t HOLD_JUDGEMENTS_MAX = 64;  // [E] the judgements a seller keeps; the oldest goes first
std::unordered_map<uint32, std::vector<HoldJudgement>> holdsByBot;

void Keep(std::vector<UnsoldLot>& lots, UnsoldLot const& lot)
{
    if (lots.size() >= UNSOLD_LOTS_MAX)
        lots.erase(lots.begin());
    lots.push_back(lot);
}

// Under sellersLock: the seller's lots that match leave the list
template <typename Match>
void ClearMarked(std::unordered_map<uint32, std::vector<UnsoldLot>>& marked, uint32 sellerLow, Match const& match)
{
    auto const found = marked.find(sellerLow);
    if (found == marked.end())
        return;
    std::erase_if(found->second, match);
    if (found->second.empty())
        marked.erase(found);
}

// Under sellersLock: the item's lots marked for a vendor or the bank are stock again
void ClearMarks(uint32 sellerLow, uint32 entry)
{
    auto const ofEntry = [entry](UnsoldLot const& lot) { return lot.entry == entry; };
    ClearMarked(toVendorByBot, sellerLow, ofEntry);
    ClearMarked(toBankByBot, sellerLow, ofEntry);
}

// Under sellersLock: before an unsold step of the item (AuctionRules::BeforeStep)
void Step(uint32 sellerLow, SellerMemory& memory, uint32 entry)
{
    AuctionRules::BeforeStep(memory, entry, GameNow(), sellerLow);
    ClearMarks(sellerLow, entry);
}

// A holder's view of an item (AH11f): the seller with its two memories of the index as LiveAskOf reads them (R11),
// whether it holds stock (Holder; the `holder` test constraint makes it certain) and its bank as the bot last read it
// (BankKnowledge: the stock's stacks, no room when no slot is free)
struct HolderView
{
    AuctionRules::Seller seller;
    bool holds{false};
    std::size_t banked{0};
    bool bankFull{true};
};

HolderView HolderOf(PlayerbotAI* botAI, AuctionRules::SellerFacts const& facts, uint32 entry, std::int64_t now)
{
    HolderView view;
    AuctionIndex::Evidence evidence;
    std::shared_ptr<AuctionIndex::Snapshot const> const index = AuctionIndex::Current();
    if (ItemTemplate const* proto = index ? sObjectMgr->GetItemTemplate(entry) : nullptr)
        evidence = index->EvidenceOf(
            entry, AuctionIndex::KindOf(proto->Class, proto->Quality, proto->RequiredLevel, proto->ItemLevel));
    view.seller = AuctionRules::SellerOf(facts, evidence, entry, now);
    view.holds = TestConstraints::HolderForced(botAI->testConstraints) || AuctionRules::Holder(view.seller);
    BankMail::BankKnowledge const& bank = botAI->bankMail.bank;
    view.banked = bank.stockLots;
    view.bankFull = !AuctionRules::BankHasRoom(bank.freeSlots);
    return view;
}

// The bot's map thread: the reactions to its unsold lots not drawn yet (AuctionRules::ChooseUnsold, one draw per
// listing as the market simulation's Unsold), each with its `auction` row `unsold`. A holder's bank choice marks the
// lot for its next bank stop (AH11f); with no room the bank's share goes to a step lower
void DrawUnsold(PlayerbotAI* botAI, uint32 botLow)
{
    {
        std::shared_lock<std::shared_mutex> const guard(sellersLock);
        if (unsoldByBot.find(botLow) == unsoldByBot.end())
            return;
    }
    std::vector<UnsoldLot> lots;
    {
        std::unique_lock<std::shared_mutex> const guard(sellersLock);
        auto const found = unsoldByBot.find(botLow);
        if (found == unsoldByBot.end())
            return;
        lots = std::move(found->second);
        unsoldByBot.erase(found);
    }
    AuctionRules::SellerFacts const facts = AuctionSeller::FactsOf(botAI);
    std::int64_t const now = GameNow();
    for (UnsoldLot const& lot : lots)
    {
        HolderView const view = HolderOf(botAI, facts, lot.entry, now);
        AuctionRules::Seller seller = view.seller;
        seller.listing = lot.auctionId;
        AuctionRules::UnsoldChoice const choice =
            AuctionRules::ChooseUnsold(seller, AuctionRules::UnsoldRoom(view.holds, view.banked, view.bankFull));
        AuctionWords::Reason reason = AuctionWords::Reason::Lower;
        {
            std::unique_lock<std::shared_mutex> const guard(sellersLock);
            if (choice == AuctionRules::UnsoldChoice::Same)
            {
                reason = AuctionWords::Reason::Same;
                auto const found = sellers.find(botLow);
                if (found != sellers.end())
                    found->second.ListedSame(lot.entry);
            }
            else if (choice == AuctionRules::UnsoldChoice::Vendor)
            {
                reason = AuctionWords::Reason::Vendor;
                Keep(toVendorByBot[botLow], lot);
            }
            else if (choice == AuctionRules::UnsoldChoice::Bank)
            {
                reason = AuctionWords::Reason::Bank;
                Keep(toBankByBot[botLow], lot);
            }
        }
        // The `auction` row `unsold`: value = the auction's id, ref = the item entry
        if (WorldLog::Active())
            WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Auction,
                               AuctionWords::ChoiceWord(AuctionWords::Choice::Unsold), AuctionWords::ReasonWord(reason),
                               static_cast<float>(lot.auctionId), WorldLogFormat::Alternatives{}, lot.entry);
    }
}
}  // namespace

ItemMemory Of(uint32 sellerLow, uint32 entry)
{
    std::shared_lock<std::shared_mutex> const guard(sellersLock);
    auto const found = sellers.find(sellerLow);
    return found != sellers.end() ? found->second.Of(entry) : ItemMemory{entry};
}

MadeLot MadeOf(uint32 sellerLow, uint32 entry)
{
    std::shared_lock<std::shared_mutex> const guard(sellersLock);
    auto const found = sellers.find(sellerLow);
    return found != sellers.end() ? found->second.MadeOf(entry) : MadeLot{entry};
}

SellerMemory MemoryOf(uint32 sellerLow)
{
    std::shared_lock<std::shared_mutex> const guard(sellersLock);
    auto const found = sellers.find(sellerLow);
    return found != sellers.end() ? found->second : SellerMemory{};
}

void Made(uint32 sellerLow, uint32 entry, uint64 copperEach, bool forSale)
{
    std::unique_lock<std::shared_mutex> const guard(sellersLock);
    sellers[sellerLow].Made(entry, copperEach, forSale);
}

Taken TakenOf(uint32 botLow)
{
    std::shared_lock<std::shared_mutex> const guard(sellersLock);
    auto const found = takenByBot.find(botLow);
    return found != takenByBot.end() ? found->second : Taken{};
}

// AuctionPost: src post, or relist after an expiry; amount = buyout. Only a bot's listings are remembered
void Listed(AuctionEntry const* auction)
{
    Player* seller = OnlineSeller(auction);
    if (!seller)
        return;
    uint32 steps = 0;
    if (GET_PLAYERBOT_AI(seller))
    {
        std::unique_lock<std::shared_mutex> const guard(sellersLock);
        SellerMemory& memory = sellers[auction->owner.GetCounter()];
        memory.Listed(auction->Id, auction->item_template, GameNow(), static_cast<std::int64_t>(auction->expire_time));
        steps = AuctionRules::StepsOf(memory.Of(auction->item_template), GameNow(), auction->owner.GetCounter()).all;
        Taken& taken = takenByBot[auction->owner.GetCounter()];
        ++taken.listings;
        taken.listed = auction->item_template;
        std::int64_t const ends = static_cast<std::int64_t>(auction->expire_time) - GameNow();
        taken.seconds = static_cast<uint32>(std::clamp<std::int64_t>(ends, 0, std::numeric_limits<uint32>::max()));
    }
    EventLog::Emit(seller, EventLog::EventType::AuctionPost, steps ? "relist" : "post", auction->item_template,
                   auction->buyout);
}

// AuctionSale: src buyout or bid; amount = what the sale's mail brings (the price and the deposit, less the cut)
void Sold(AuctionEntry const* auction)
{
    {
        std::unique_lock<std::shared_mutex> const guard(sellersLock);
        auto const found = sellers.find(auction->owner.GetCounter());
        if (found != sellers.end())
            found->second.Sold(auction->Id, auction->item_template, sPlayerbotAIConfig.Auction.RelistLimit);
        ClearMarks(auction->owner.GetCounter(), auction->item_template);
    }
    if (Player* seller = OnlineSeller(auction))
        EventLog::Emit(seller, EventLog::EventType::AuctionSale,
                       auction->buyout && auction->bid >= auction->buyout ? "buyout" : "bid", auction->item_template,
                       static_cast<int64>(auction->bid) + auction->deposit - auction->GetAuctionCut());
}

// AuctionExpire: src expired; amount = the deposit lost
void Expired(AuctionEntry const* auction)
{
    {
        std::unique_lock<std::shared_mutex> const guard(sellersLock);
        auto const found = sellers.find(auction->owner.GetCounter());
        if (found != sellers.end())
        {
            Step(auction->owner.GetCounter(), found->second, auction->item_template);
            found->second.Expired(auction->Id, auction->item_template);
            Keep(unsoldByBot[auction->owner.GetCounter()],
                 {auction->item_template, auction->Id, auction->item_guid.GetCounter()});
        }
    }
    if (Player* seller = OnlineSeller(auction))
        EventLog::Emit(seller, EventLog::EventType::AuctionExpire, "expired", auction->item_template, auction->deposit);
}

// AuctionBuy: src buyout, amount = the price; AuctionWon: src bid, amount = the winning bid. The core sets the bid to
// the buyout before a buyout's mail
void Won(AuctionEntry const* auction, Player* buyer)
{
    bool const buyout = auction->buyout && auction->bid >= auction->buyout;
    // Buyouts alone: only the bot's own packet buys out, while a bid won at its auction's end may follow in one tick
    if (buyout && GET_PLAYERBOT_AI(buyer))
    {
        std::unique_lock<std::shared_mutex> const guard(sellersLock);
        takenByBot[buyer->GetGUID().GetCounter()].boughtOut = auction->Id;
    }
    EventLog::Emit(buyer, buyout ? EventLog::EventType::AuctionBuy : EventLog::EventType::AuctionWon,
                   buyout ? "buyout" : "bid", auction->item_template, auction->bid);
}

namespace
{
// World thread: another bid of the bidder on the item, in any house
bool OtherBidStands(AuctionEntry const* lost, ObjectGuid bidder)
{
    for (AuctionHouseObject* house : AuctionIndex::Houses())
        for (auto const& [id, lot] : house->GetAuctions())
            if (id != lost->Id && lot->bidder == bidder && lot->item_template == lost->item_template)
                return true;
    return false;
}

// Economy ED10a: a lost bid ends the green's mark to disenchant, unless the bot holds a unit or another own bid stands
void DropMarkOfLostBid(AuctionEntry const* auction, Player* bidder)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bidder);
    uint32 const entry = auction->item_template;
    if (!botAI || !BankMail::BoughtToDisenchant(botAI->bankMail, entry))
        return;
    uint32 const held = bidder->GetItemCount(entry, true);
    uint32 const waiting = BankMail::UnitsOf(botAI->bankMail.mail.units, entry);
    // The houses are read only while the bot holds none
    bool const otherBid = !held && !waiting && OtherBidStands(auction, bidder->GetGUID());
    if (CraftRules::LostBidDropsMark(held, waiting, otherBid))
        std::erase(botAI->bankMail.disenchantBought, entry);
}
}  // namespace

// AuctionOutbid: src outbid, amount = the new bid (the old one comes back by mail)
void Outbid(AuctionEntry const* auction, Player* bidder, uint32 newPrice)
{
    EventLog::Emit(bidder, EventLog::EventType::AuctionOutbid, "outbid", auction->item_template, newPrice);
    DropMarkOfLostBid(auction, bidder);
}

void Held(uint32 sellerLow, uint32 entry)
{
    std::unique_lock<std::shared_mutex> const guard(sellersLock);
    SellerMemory& memory = sellers[sellerLow];
    Step(sellerLow, memory, entry);
    memory.Held(entry);
}

std::optional<uint32> Backdate(uint32 sellerLow, uint32 entry, std::int64_t seconds)
{
    std::unique_lock<std::shared_mutex> const guard(sellersLock);
    auto const found = sellers.find(sellerLow);
    if (found == sellers.end() || !found->second.Of(entry).expiredSteps)
        return std::nullopt;
    ItemMemory& item = found->second.Item(entry);
    item.lastStepAt -= seconds;
    return AuctionRules::StepsOf(item, GameNow(), sellerLow).all;
}

bool UnsoldToVendor(PlayerbotAI* botAI, Item const* item)
{
    uint32 const botLow = botAI->GetBot()->GetGUID().GetCounter();
    DrawUnsold(botAI, botLow);
    std::shared_lock<std::shared_mutex> const guard(sellersLock);
    auto const found = toVendorByBot.find(botLow);
    uint32 const itemGuid = item->GetGUID().GetCounter();
    return found != toVendorByBot.end() &&
           std::any_of(found->second.begin(), found->second.end(),
                       [itemGuid](UnsoldLot const& lot) { return lot.itemGuid == itemGuid; });
}

bool HolderKeeps(PlayerbotAI* botAI, Item const* item, bool inBank)
{
    Player* bot = botAI->GetBot();
    uint32 const botLow = bot->GetGUID().GetCounter();
    uint32 const itemGuid = item->GetGUID().GetCounter();
    std::int64_t const now = GameNow();
    std::int64_t const period = AuctionRules::HoldPeriod(now);
    bool const bankFull = !AuctionRules::BankHasRoom(botAI->bankMail.bank.freeSlots);
    auto const ofStack = [itemGuid](UnsoldLot const& lot) { return lot.itemGuid == itemGuid; };
    {
        std::unique_lock<std::shared_mutex> const guard(sellersLock);
        if (inBank)
            ClearMarked(toBankByBot, botLow, ofStack);
        else if (auto const marked = toBankByBot.find(botLow);
                 marked != toBankByBot.end() && std::any_of(marked->second.begin(), marked->second.end(), ofStack))
            return !bankFull;
        // The newest judgement of the stack in this period: its own side's, and a carried stack the bank gave out to
        // list is not banked again
        if (auto const known = holdsByBot.find(botLow); known != holdsByBot.end())
            for (auto judged = known->second.rbegin(); judged != known->second.rend(); ++judged)
                if (judged->itemGuid == itemGuid && judged->period == period)
                {
                    if (judged->inBank == inBank)
                        return judged->keeps && (inBank || !bankFull);
                    if (!inBank && !judged->keeps)
                        return false;
                }
    }

    HolderView view = HolderOf(botAI, AuctionSeller::FactsOf(botAI), item->GetEntry(), now);
    view.seller.listing = AuctionRules::HoldKey(itemGuid, now);
    double const toMemory = AuctionRules::PriceToMemory(view.seller);
    bool const keeps = inBank ? AuctionRules::KeepsBanked(view.holds, view.seller, view.banked)
                              : !view.bankFull && AuctionRules::BanksCarried(view.holds, view.seller, view.banked);
    {
        std::unique_lock<std::shared_mutex> const guard(sellersLock);
        std::vector<HoldJudgement>& judged = holdsByBot[botLow];
        std::erase_if(judged, [period](HoldJudgement const& old) { return old.period != period; });
        if (judged.size() >= HOLD_JUDGEMENTS_MAX)
            judged.erase(judged.begin());
        judged.push_back({itemGuid, period, inBank, keeps});
    }
    // A holder's `auction` row `chance` `bank`, once per stack, side and period: value = the chance in permille, of
    // keeping a carried lot or of selling a banked one; the draw beside it (kept: under the chance in the bags, not
    // under it in the bank), the stock lots banked and the side (1 the bank); ref = the item entry
    if (view.holds && WorldLog::Active())
    {
        double const chance = inBank          ? AuctionRules::SellChance(view.seller, view.banked)
                              : view.bankFull ? 0.0
                                              : AuctionRules::KeepChance(toMemory, view.banked);
        double const draw = inBank ? AuctionRules::SellDraw(view.seller) : AuctionRules::KeepDraw(view.seller);
        auto const permille = [](double share) { return static_cast<float>(std::lround(share * 1000.0)); };
        WorldLog::Decision(
            bot, WorldLogFormat::DecisionKind::Auction, AuctionWords::ChoiceWord(AuctionWords::Choice::Chance),
            AuctionWords::ReasonWord(AuctionWords::Reason::Bank), permille(chance),
            WorldLogFormat::Alternatives{
                {"draw", permille(draw)}, {"banked", static_cast<float>(view.banked)}, {"side", inBank ? 1.0f : 0.0f}},
            item->GetEntry());
    }
    return keeps;
}

void MarkToBank(PlayerbotAI* botAI, Item const* item)
{
    uint32 const botLow = botAI->GetBot()->GetGUID().GetCounter();
    uint32 const itemGuid = item->GetGUID().GetCounter();
    std::unique_lock<std::shared_mutex> const guard(sellersLock);
    std::vector<UnsoldLot>& marked = toBankByBot[botLow];
    if (std::none_of(marked.begin(), marked.end(),
                     [itemGuid](UnsoldLot const& lot) { return lot.itemGuid == itemGuid; }))
        Keep(marked, {item->GetEntry(), 0, itemGuid});
}

void Removed(AuctionEntry const* auction)
{
    std::unique_lock<std::shared_mutex> const guard(sellersLock);
    auto const found = sellers.find(auction->owner.GetCounter());
    if (found == sellers.end())
        return;
    found->second.Drop(auction->Id);
    if (found->second.Empty())
        sellers.erase(found);
}
}  // namespace AuctionMemory

namespace BankMail
{
namespace
{
// The bot looks for the auctioneer once it is this close to the spawn
constexpr float AUCTIONEER_SEARCH_YARDS = 20.0f;
// The planner's auctioneers near a stop looked at for one serving the bot
constexpr std::size_t AUCTIONEER_CANDIDATES = 4;
// The visit's limit (AH.9): first the walk from the stop's spot and the first step, then one step's time from each
// listing or purchase the core took (each is answered in the next world tick)
constexpr uint32 AUCTION_VISIT_SECONDS = 120;
constexpr uint32 MINUTES_PER_HOUR = 60;
// The sell packet: the auctioneer, the item count, one item guid and its count, bid, buyout, minutes
constexpr size_t SELL_PACKET_BYTES = 8 + 4 + 8 + 4 + 4 + 4 + 4;
// The bid packet: the auctioneer, the auction id, the price (a buyout's price is the buyout)
constexpr size_t BID_PACKET_BYTES = 8 + 4 + 4;
// The AuctionVisit row's id: the purchases (buyouts and bids the core took), capped, above the three counts
constexpr uint32 BUY_COUNT_SHIFT = 30;
constexpr uint32 BUY_COUNT_MAX = 3;

uint32 LimitSeconds() { return AUCTION_VISIT_SECONDS; }

uint32 GameTick() { return static_cast<uint32>(GameTime::GetGameTimeMS().count()); }

// An auctioneer serves the bot as a banker does (Planner::Usable)
struct AuctioneerCheck
{
    Player* bot;
    bool operator()(Creature* creature) const
    {
        return creature->IsAlive() && creature->HasNpcFlag(UNIT_NPC_FLAG_AUCTIONEER) &&
               bot->IsWithinDistInMap(creature, AUCTIONEER_SEARCH_YARDS) &&
               Planner::Usable(bot, creature->GetFaction(), creature->GetZoneId());
    }
};

ObjectGuid FindAuctioneer(Player* bot, VisitState const& /*visit*/)
{
    std::vector<Creature*> found;
    AuctioneerCheck check{bot};
    Acore::CreatureListSearcher<AuctioneerCheck> searcher(bot, found, check);
    Cell::VisitObjects(bot, searcher, AUCTIONEER_SEARCH_YARDS);
    Creature const* nearest = nullptr;
    for (Creature const* creature : found)
        if (!nearest || bot->GetExactDist(creature) < bot->GetExactDist(nearest))
            nearest = creature;
    return nearest ? nearest->GetGUID() : ObjectGuid::Empty;
}

WorldObject const* ResolveAuctioneer(Player* bot, ObjectGuid auctioneer)
{
    Creature const* found = bot->GetMap()->GetCreature(auctioneer);
    if (!found || !found->IsAlive() || found->GetReactionTo(bot) <= REP_UNFRIENDLY)
        return nullptr;
    return found;
}

// The sell handler's own check (GetNPCIfCanInteractWith): out of reach it ignores the packet
bool AuctioneerInReach(Player* bot, WorldObject const& auctioneer, float& /*range*/)
{
    return bot->GetNPCIfCanInteractWith(auctioneer.GetGUID(), UNIT_NPC_FLAG_AUCTIONEER);
}

// The first bag item (backpack, then the bags) the test accepts
template <typename Test>
Item* FirstBagItem(Player* bot, Test const& test)
{
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot); item && test(item))
            return item;
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        if (Bag* bag = bot->GetBagByPos(bagSlot))
            for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                if (Item* item = bag->GetItemByPos(static_cast<uint8>(slot)); item && test(item))
                    return item;
    return nullptr;
}

bool Tried(std::vector<uint32> const& tried, Item const* item)
{
    return std::find(tried.begin(), tried.end(), item->GetGUID().GetCounter()) != tried.end();
}

// The next bag stack of the bot's auction stock not looked at on this visit: a stack whose own carried keep is auction
// stock (AuctionStock, read at the visit's first step; ListsStack). A stack another provider keeps is never
// listed, whatever its entry's other stacks are
Item* NextStock(PlayerbotAI* botAI, Player* bot, std::vector<uint32> const& tried)
{
    CarriedKeeps const& carried = botAI->bankMail.bank.carried;
    return FirstBagItem(bot, [&](Item const* item)
                        { return !Tried(tried, item) && ListsStack(carried, item->GetGUID().GetCounter()); });
}

// A held entry is held for every stack of it: its other stacks count as looked at (one row and one memory step per
// entry and visit)
void MarkEntryTried(Player* bot, uint32 entry, std::vector<uint32>& tried)
{
    auto const untried = [&](Item const* item) { return item->GetEntry() == entry && !Tried(tried, item); };
    while (Item* same = FirstBagItem(bot, untried))
        tried.push_back(same->GetGUID().GetCounter());
}
}  // namespace

namespace
{
// The units a cast of a recipe takes of an entry; 0 none
uint32 UnitsPerCast(uint32 spell, uint32 entry)
{
    std::shared_ptr<Recipes::RecipeIndex const> const index = spell ? Planner::CurrentRecipeIndex() : nullptr;
    if (Recipes::Recipe const* const recipe = index ? index->RecipeOf(spell) : nullptr)
        for (Recipes::ItemCount const& reagent : recipe->reagents)
            if (reagent.item == entry)
                return reagent.count;
    return 0;
}

// The units a cast of the town run's craft takes of an entry, of the herb it mills the pigments; 0 none
uint32 RunPerCast(TownRun const& run, uint32 entry)
{
    return run.herb.Takes && run.herb.Item == entry ? run.herb.PerCast : UnitsPerCast(run.recipe, entry);
}
}  // namespace

// The claim (AuctionVisit.h)
uint32 TownRunUnits(TownRun const& run, uint32 entry)
{
    uint32 const part = run.part.Item == entry ? run.part.Units : 0;
    uint32 const kept =
        run.kept.Casts ? WorldTravel::RunUnits(run.kept.Casts, UnitsPerCast(run.kept.Recipe, entry)) : 0;
    uint32 const casts = run.crafted ? run.left : std::max<uint32>(run.casts, 1);
    // A cut visit may have been the milling: its herbs stay for the next trip's plan
    return std::max(
        {part, kept, WorldTravel::RunKeeps(casts, entry, RunPerCast(run, entry), run.herb, run.milled && !run.cut)});
}

uint32 RunBuyUnits(TownRun const& run, uint32 entry)
{
    return run.crafted ? 0 : WorldTravel::RunBuys(run.casts, entry, RunPerCast(run, entry), run.herb, run.milled);
}

namespace
{
// The units of an entry the run may use, counted as the buy list counts them (Planner::BuyListOf): bags, bank and mail,
// without what is held for the crafts of guild orders
uint32 RunHeldUnits(PlayerbotAI* botAI, Player* bot, uint32 entry)
{
    MailKnowledge& mail = botAI->bankMail.mail;
    ReadMailUnits(bot, mail);
    return GuildOrderRules::OwnOf(bot->GetItemCount(entry, true) + UnitsOf(mail.units, entry),
                                  Guilds::HeldForCrafts(bot->GetGUID().GetCounter(), entry));
}

// Economy ED5c: a line of the visit is done, bought or not: where the run still lacks units of the entry, its casts
// fall to what is held or planned at a vendor, and before the line (economy 3 EF2) to those and the units the house
// sells (`house`). True when they fell
bool CutRunCasts(PlayerbotAI* botAI, Player* bot, uint32 entry, uint32 house = 0)
{
    TownRun& run = botAI->bankMail.townRun;
    if (!RunBuyUnits(run, entry))
        return false;
    auto const vendor = std::find_if(run.vendor.begin(), run.vendor.end(),
                                     [entry](std::pair<uint32, uint32> const& unit) { return unit.first == entry; });
    uint64 const units =
        uint64(RunHeldUnits(botAI, bot, entry)) + house + (vendor != run.vendor.end() ? vendor->second : 0);
    bool const herb = run.herb.Takes && run.herb.Item == entry;
    uint32 const left = AuctionRules::RunCastsLeft(run.casts, RunPerCast(run, entry),
                                                   herb ? WorldTravel::MillGives(run.herb, units) : units, 0);
    if (left >= run.casts)
        return false;
    run.casts = left;
    return true;
}

// The units of a bag stack the visit lists: those beyond what the item answer keeps in the bags (KeptInBags), the
// stacks the visit already tried holding the kept ones first (ListableUnits). Only the plain containers' stacks count.
// The bank's units count for a material that waits for its skill (ServeFromBank). Read now, so a stack a craft used
// since the keeps' refresh never gives up a kept unit
uint32 ListUnits(PlayerbotAI* botAI, Item const* item, std::vector<uint32> const& tried)
{
    Player* const bot = botAI->GetBot();
    uint32 const entry = item->GetEntry();
    std::vector<ItemAnswer::ListedStack> bags;
    uint32 inBags = 0;
    FirstBagItem(
        bot,
        [&](Item* other)
        {
            Bag const* const held = other->GetContainer();
            if (other->GetEntry() != entry || other->GetItemRandomPropertyId() != item->GetItemRandomPropertyId() ||
                (held && held->GetTemplate()->SubClass != ITEM_SUBCLASS_CONTAINER))
                return false;
            bags.push_back({other->GetGUID().GetCounter(), other->GetCount(), other->GetBagSlot(), other->GetSlot()});
            inBags += other->GetCount();
            return false;
        });
    ItemAnswer::LiveReader reader(botAI, entry);
    ItemAnswer::Reading reading = reader.ReadClaims({entry, item->GetItemRandomPropertyId()});
    SkillPath::Path const* const path = Planner::KeptPath(botAI);
    SkillPath::Material const* const material = path ? SkillPath::MaterialOf(*path, entry) : nullptr;
    if (material && bot->GetSkillValue(material->skill) < material->dueSkill)
        ItemAnswer::ServeFromBank(reading.claims, reading.held, TownRunUnits(botAI->bankMail.townRun, entry));
    uint32 const kept = ItemAnswer::KeptInBags(ItemAnswer::Decide(reading.AsInput()), inBags);
    return ItemAnswer::ListableUnits(kept, std::move(bags), tried, item->GetGUID().GetCounter());
}

// A live listing's input and seller as the market simulation's AskOf and SellerOf build them (tests/
// AuctionMarketSim.h): the item's fees, reference and vendor payout, the index's evidence through the bot's memories
// and estimate, and the seller's unsold steps (AuctionImperfect.h StepsOf, the way back and the unsold reaction); the
// cheapest buyout and the shelf only at the auctioneer (R1). The input may point into `index`, which must outlive it
struct LiveAsk
{
    AuctionRules::AskInput in;
    AuctionRules::Seller seller;
    AuctionRules::UnsoldSteps steps;
    AuctionConfig config;
};

LiveAsk LiveAskOf(PlayerbotAI* botAI, ItemTemplate const* proto, uint32 units, uint32 vendorPayout,
                  AuctionRules::Fees const& fees, uint8 houseId, AuctionRules::Table const* reference,
                  AuctionIndex::Snapshot const* index, bool atAuctioneer)
{
    static AuctionIndex::CurrentOffers const noOffers;
    LiveAsk live;
    AuctionRules::AskInput& in = live.in;
    in.count = std::max<uint32>(units, 1);
    in.sellPrice = proto->SellPrice;
    in.vendorPayout = vendorPayout;
    in.fees = fees;
    in.houseId = houseId;
    live.config = AuctionRules::AtClock(sPlayerbotAIConfig.Auction, in.fees);
    if (reference)
        if (AuctionRules::ItemReference const* row = reference->Find(proto->ItemId))
            in.reference = row->copper;
    AuctionRules::SellerFacts const facts = AuctionSeller::FactsOf(botAI);
    std::int64_t const now = static_cast<std::int64_t>(GameTime::GetGameTime().count());
    uint32 const botLow = botAI->GetBot()->GetGUID().GetCounter();
    AuctionMemory::ItemMemory const memory = AuctionMemory::Of(botLow, proto->ItemId);
    live.steps = AuctionRules::StepsOf(memory, now, facts.drawId);
    in.expiredSteps = live.steps.priced;
    in.listedSteps = memory.listedSteps;
    // A product the bot made carries its materials' cost (AH11g): a made lot's as the market simulation's; a lot made
    // for sale first asks what the asks offered where they price it (EC47)
    AuctionMemory::MadeLot const made = AuctionMemory::MadeOf(botLow, proto->ItemId);
    AuctionRules::AsMade(in, made.copperEach, made.forSale, facts.drawId, proto->ItemId,
                         made.forSale && index ? Market::AsksPriceEach(index->Find(proto->ItemId)) : 0);
    AuctionRules::WithDisenchant(in, ItemUsageValue::DisenchantSaleWorthEach(proto));
    AuctionIndex::Evidence evidence;
    if (index)
    {
        evidence = index->EvidenceOf(
            proto->ItemId, AuctionIndex::KindOf(proto->Class, proto->Quality, proto->RequiredLevel, proto->ItemLevel));
        if (atAuctioneer)
        {
            AuctionIndex::ItemEntry const* entry = index->Find(proto->ItemId);
            in.shelf = entry ? &entry->offers : &noOffers;
        }
    }
    in.typical = AuctionRules::ExpectedOf(facts.drawId, evidence);
    in.itemRecord = evidence.item;
    in.beliefFactor = AuctionRules::SellerDraw(facts.drawId, facts.greed, now, proto->ItemId, in);
    live.seller = AuctionRules::SellerOf(facts, evidence, proto->ItemId, now);
    return live;
}

// The ask for the stack's listed units at this house (PLAN 3.4, 3.13): the seller's own (AuctionRules::SellerAsk,
// AH11c) at the shelf the bot stands at, under the relist limit over all its unsold steps as the market simulation's
// AskAt; `relist` whether the bot remembers an unsold step of the item, `notes` what its rows say beside the terms.
// Without a snapshot there is no shelf: the rule's
AuctionRules::AskResult AskFor(PlayerbotAI* botAI, Item const* item, uint32 units, uint8 houseId, bool& relist,
                               AuctionAskNotes& notes)
{
    std::shared_ptr<AuctionRules::Table const> const reference = AuctionReference::Current();
    std::shared_ptr<AuctionIndex::Snapshot const> const index = AuctionIndex::Current();
    LiveAsk const live =
        LiveAskOf(botAI, item->GetTemplate(), units, AuctionVendorPayout(item, std::max<uint32>(units, 1)),
                  AuctionReference::HouseFees(houseId), houseId, reference.get(), index.get(), true);
    relist = live.steps.all > 0;
    notes.madeUp = AuctionRules::MadeUpPrice(live.in);
    notes.stepPercent = static_cast<uint32>(std::lround(AuctionRules::UnsoldStep(live.in, live.config) * 100.0));
    notes.disenchant = static_cast<uint32>(std::min(live.in.disenchantWorth, AuctionRules::MAX_LOT_PRICE));
    // `index` holds the shelf while the rule reads it
    AuctionRules::AskResult const ask = AuctionRules::SellerAsk(live.in, live.seller, live.config);
    return AuctionRules::WithinRelistLimit(ask, live.in, live.steps.all, live.config);
}

// The `auction` decision row of a stack: value = its ask, the floor and the deposit beside it, and for a stack posted
// in part the units still to list (left), else the lot's disenchant worth where it has one (AH14c; an item that
// disenchants does not stack); ref = the item entry
void WriteRow(Player* bot, AuctionWords::Choice choice, AuctionWords::Reason reason, uint64 ask, uint64 floor,
              uint32 deposit, uint32 entry, uint32 left = 0, uint32 disenchant = 0)
{
    if (!WorldLog::Active())
        return;
    WorldLogFormat::Alternatives amounts{{"floor", static_cast<float>(floor)},
                                         {"deposit", static_cast<float>(deposit)}};
    if (left)
        amounts.Add({"left", static_cast<float>(left)});
    else if (disenchant)
        amounts.Add({"disenchant", static_cast<float>(disenchant)});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Auction, AuctionWords::ChoiceWord(choice),
                       AuctionWords::ReasonWord(reason), static_cast<float>(ask), amounts, entry);
}

// The second `auction` row of a post, relist or hold (AH6): value = the sale chance at the listing's duration in
// permille, the duration beside it (hours), whether the price was made up (madeup, 1 or 0) and the percent one unsold
// step lowers it by now (step, AH14c); ref = the item entry. A row holds three alternatives, which the first row's
// floor, deposit and left (or disenchant) take
void WriteChanceRow(Player* bot, AuctionWords::Reason reason, uint32 permille, uint32 hours,
                    AuctionAskNotes const& notes, uint32 entry)
{
    if (!WorldLog::Active())
        return;
    WorldLogFormat::Alternatives const amounts{{"hours", static_cast<float>(hours)},
                                               {"madeup", notes.madeUp ? 1.0f : 0.0f},
                                               {"step", static_cast<float>(notes.stepPercent)}};
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Auction,
                       AuctionWords::ChoiceWord(AuctionWords::Choice::Chance), AuctionWords::ReasonWord(reason),
                       static_cast<float>(permille), amounts, entry);
}

// The third `auction` row of a post or relist (AH11c): reason = the price's choice, value = the seconds the listing
// runs as the core set its end; the start bid, the belief (copper, the lot) and the state's nominal hours beside it
void WriteTermsRow(Player* bot, AuctionVisitData const& visit, uint32 seconds)
{
    if (!WorldLog::Active())
        return;
    WorldLogFormat::Alternatives const amounts{{"start", static_cast<float>(visit.startBid)},
                                               {"belief", static_cast<float>(visit.belief)},
                                               {"state", static_cast<float>(visit.stateHours)}};
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Auction,
                       AuctionWords::ChoiceWord(AuctionWords::Choice::Terms),
                       AuctionWords::ReasonWord(static_cast<AuctionWords::Reason>(visit.way)),
                       static_cast<float>(seconds), amounts, visit.awaitingEntry);
}

uint32 Permille(double p) { return static_cast<uint32>(std::lround(std::clamp(p, 0.0, 1.0) * 1000.0)); }

uint32 Clamped(uint64 copper)
{
    return static_cast<uint32>(std::min<uint64>(copper, std::numeric_limits<uint32>::max()));
}

// Test probes and seam (auction house AH3), bots under a test constraint only. The fixture verb `grow` arms a bot's
// next listing of an item: right after its sell packet is queued the stack grows, as a stack the bot loots into while
// the packet is out. The world thread arms, the bot's map thread reads: under the lock
struct GrowProbe
{
    uint32 entry{0};
    uint32 units{0};
};
std::mutex probeLock;
std::unordered_map<uint32, GrowProbe> probes;

uint32 TransportEntry(Player* bot) { return bot->GetTransport() ? bot->GetTransport()->GetEntry() : 0; }

void ProbeQueued(Player* bot, Item* item)
{
    std::lock_guard<std::mutex> const guard(probeLock);
    auto const found = probes.find(bot->GetGUID().GetCounter());
    if (found == probes.end() || found->second.entry != item->GetEntry())
        return;
    uint32 const grown = std::min(item->GetCount() + found->second.units, item->GetMaxStackCount());
    LOG_INFO("playerbots", "[Probe] {} auction grow item {} from {} to {} units while its sell packet is out",
             bot->GetName(), item->GetEntry(), item->GetCount(), grown);
    item->SetCount(grown);
    item->SetState(ITEM_CHANGED, bot);
    probes.erase(found);
}

// The phase the visit ended in, and the bot's distance to what it walked to: the auctioneer once found, else the
// spawn the visit started for; transport = the entry of the transport the bot rides, 0 none
void ProbeEnd(Player* bot, VisitState const& state, char const* how)
{
    Creature const* auctioneer = state.object.IsEmpty() ? nullptr : bot->GetMap()->GetCreature(state.object);
    char const* phase = "none";
    if (state.phase == VisitPhase::Walk)
        phase = state.object.IsEmpty() ? "walk_spot" : "reach";
    else if (state.phase == VisitPhase::Act)
        phase = "act";
    else if (state.phase == VisitPhase::Await)
        phase = "await";
    float const x = auctioneer ? auctioneer->GetPositionX() : state.x;
    float const y = auctioneer ? auctioneer->GetPositionY() : state.y;
    float const z = auctioneer ? auctioneer->GetPositionZ() : state.z;
    bool const inReach = auctioneer && bot->GetNPCIfCanInteractWith(state.object, UNIT_NPC_FLAG_AUCTIONEER);
    LOG_INFO("playerbots",
             "[Probe] {} auction visit end {} phase {} auctioneer {} yd {:.1f} dz {:.1f} in_reach {} transport {} at "
             "({:.1f}, {:.1f}, {:.1f}) after {} s",
             bot->GetName(), how, phase, auctioneer ? auctioneer->GetEntry() : state.entry, bot->GetExactDist(x, y, z),
             bot->GetPositionZ() - z, inReach ? 1 : 0, TransportEntry(bot), bot->GetPositionX(), bot->GetPositionY(),
             bot->GetPositionZ(), getMSTimeDiff(state.startedMs, getMSTime()) / IN_MILLISECONDS);
}

// The `line` of a buy row from an upgrade line (a gear owner's scroll or gem)
constexpr uint8 BUY_LINE_UPGRADE = static_cast<uint8>(AuctionRules::LineOwner::Upgrade);

// The `auction` decision row of a buy-list line (WA4b): value = the price (a skip: its nearest offer's, 0 with none);
// the ceiling for the units the lot covers, the line cost, the gold the market could spend and the line that bought
// beside it (the `factor` row's owner number, BUY_LINE_UPGRADE for a scroll or gem upgrade line), and a use or buff
// line's slot (ItemUse::DemandSlot's number, economy EC59b); `asked`: the visit's ask for a bag or a piece of gear a
// crafter could make (economy EC55b), noted in the index; ref = the item
void WriteBuyRow(Player* bot, AuctionWords::Choice choice, AuctionWords::Reason reason, uint64 price, uint64 ceiling,
                 uint64 cost, uint64 spendable, uint8 owner, uint8 useSlot, uint32 entry, bool asked = false)
{
    if (!WorldLog::Active())
        return;
    bool const upgrade = owner == static_cast<uint8>(AuctionRules::LineOwner::Gear) && EnchantPieces::IsUpgrade(entry);
    uint8 const line = upgrade ? BUY_LINE_UPGRADE : owner;
    WorldLogFormat::Alternatives alternatives{{"ceiling", static_cast<float>(ceiling)},
                                              {"cost", static_cast<float>(cost)},
                                              {"spendable", static_cast<float>(spendable)},
                                              {"line", static_cast<float>(line)}};
    if (useSlot != AuctionRules::NO_USE_SLOT)
        alternatives.Add({"slot", static_cast<float>(useSlot)});
    if (asked)
        alternatives.Add({"asked", 1.0f});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Auction, AuctionWords::ChoiceWord(choice),
                       AuctionWords::ReasonWord(reason), static_cast<float>(price), alternatives, entry);
}

// Economy EC2: the skill line a path line buys for, the factor row's `skill`: the profession of the path's first step
// that uses the item (SkillPath::Material::skill), else (a green line's green, a use's craft) the chosen stretch's;
// 0 for another owner or without a path
uint16 PathLineSkill(PlayerbotAI* botAI, uint8 owner, uint32 entry)
{
    if (owner != static_cast<uint8>(AuctionRules::LineOwner::Path))
        return 0;
    SkillPath::Path const* const path = Planner::KeptPath(botAI);
    if (!path)
        return 0;
    if (SkillPath::Material const* material = SkillPath::MaterialOf(*path, entry))
        if (material->skill)
            return material->skill;
    return path->chosen >= 0 && path->chosen < static_cast<int>(path->weighed.size())
               ? path->weighed[static_cast<std::size_t>(path->chosen)].skill
               : 0;
}

// The `factor` row after a buy, bid or skip (AH9, PLAN 3.9): value = the line's need factor against the exchange in
// percent (100 at the bot's reserve, more short of it, less above it: 10 flush at neutral greed), the row's reason and
// item beside it. A line's ceiling factor is that share (AuctionBuyList.h: use, bag and path lines). Beside it (AH11e)
// the line's owner (AuctionRules::LineOwner), its drawn worth for the units the lot covers (copper at the neutral
// exchange) and the lot's units (0 without an offer); economy EC2: a path line's skill line (PathLineSkill)
void WriteFactorRow(PlayerbotAI* botAI, Player* bot, AuctionWords::Reason reason, uint32 percent, uint8 owner,
                    uint64 worth, uint32 units, uint32 entry)
{
    if (!WorldLog::Active())
        return;
    WorldLogFormat::Alternatives alternatives{{"owner", static_cast<float>(owner)},
                                              {"worth", static_cast<float>(worth)},
                                              {"units", static_cast<float>(units)}};
    if (uint16 const skill = PathLineSkill(botAI, owner, entry))
        alternatives.Add({"skill", static_cast<float>(skill)});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Auction,
                       AuctionWords::ChoiceWord(AuctionWords::Choice::Factor), AuctionWords::ReasonWord(reason),
                       static_cast<float>(percent), alternatives, entry);
}

// The `refused` row of a buyout or bid the core did not take (AH19): the reason is the core's answer, value = the
// price, beside it the age of the index publication the offer came from (s) and the kind (0 buyout, 1 bid)
void WriteRefusedRow(Player* bot, AuctionWords::Reason reason, uint64 price, uint32 age, uint8 kind, uint32 entry)
{
    if (WorldLog::Active())
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Auction,
                           AuctionWords::ChoiceWord(AuctionWords::Choice::Refused), AuctionWords::ReasonWord(reason),
                           static_cast<float>(price),
                           {{"age", static_cast<float>(age)}, {"kind", static_cast<float>(kind)}}, entry);
}

static_assert(ERR_AUCTION_HIGHER_BID == AuctionRules::ERROR_HIGHER_BID &&
              ERR_AUCTION_BID_INCREMENT == AuctionRules::ERROR_BID_INCREMENT);

// The core's reason for a purchase it did not take. It answers a gone auction, the bot's own, a restricted account and
// a price under the next bid with an error; an auctioneer out of reach and a short purse it refuses silently, and of
// those only the purse can be told apart without reading the auction
AuctionWords::Reason RefusalOf(uint32 error, bool purseShort)
{
    switch (error)
    {
        case ERR_AUCTION_ITEM_NOT_FOUND:
            return AuctionWords::Reason::Gone;
        case ERR_AUCTION_BID_OWN:
            return AuctionWords::Reason::Own;
        case ERR_AUCTION_RESTRICTED_ACCOUNT:
            return AuctionWords::Reason::Restricted;
        default:
            return AuctionRules::UnnamedRefusalOf(error, purseShort);
    }
}

uint32 FactorPercent(AuctionRules::BuyLine const& line)
{
    return static_cast<uint32>(std::lround(std::max(line.ceiling.factor, 0.0f) * 100.0f));
}

// A line's worth per unit as copper at the neutral exchange, as the market simulation's check reads it
uint64 WorthPerUnit(AuctionRules::BuyLine const& line)
{
    double const worth = std::max(line.ceiling.worthValue, 0.0);
    return worth >= static_cast<double>(AuctionRules::MAX_LOT_PRICE) ? AuctionRules::MAX_LOT_PRICE
                                                                     : static_cast<uint64>(std::llround(worth));
}

// A listing or a purchase the core took renews the visit's limit
void RenewLimit(PlayerbotAI* botAI)
{
    VisitState& visit = botAI->bankMail.visit;
    visit.limitMs = RenewedLimitMs(getMSTimeDiff(visit.startedMs, getMSTime()), LimitSeconds() * IN_MILLISECONDS);
}

// Economy EC40b: a sale input's buyout the core took: its units and copper into the order that wanted them; a lot that
// left units to buy opens the line again. Its row: the units, their item and price, the product
void NoteSaleInput(PlayerbotAI* botAI, Player* bot, uint32 paid)
{
    AuctionVisitData& visit = botAI->bankMail.auctionData;
    for (SaleInputs::Order& order : botAI->bankMail.saleRun.orders)
        for (SaleInputs::OrderInput& input : order.inputs)
        {
            if (input.item != visit.awaitingEntry)
                continue;
            input.bought += visit.awaitUnits;
            input.paid += paid;
            if (SaleInputs::UnitsLeft(input, order.casts))
                std::erase(visit.decided, visit.awaitKey);
            WorldLog::Decision(
                bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(Professions::Choice::SaleInputs),
                Professions::ReasonWord(Professions::Reason::Bought), static_cast<float>(visit.awaitUnits),
                {{"item", static_cast<float>(input.item)}, {"paid", static_cast<float>(paid)}}, order.product);
            return;
        }
}

// A buyout is taken when the won mail's hook saw it, a bid when exactly its price left the purse (a bot never bids over
// its own bid). A bid's row is the visit's; a buyout's AuctionBuy comes from that hook. A refusal writes its `refused`
// row from the core's error answer (PlayerbotAI::HandleBotOutgoingPacket), or the purse where the core gave none
VisitTurn AwaitPurchase(PlayerbotAI* botAI, Player* bot)
{
    AuctionVisitData& visit = botAI->bankMail.auctionData;
    uint32 const paid = visit.moneyBefore > bot->GetMoney() ? visit.moneyBefore - bot->GetMoney() : 0;
    bool const buyout = visit.awaitKind == static_cast<uint8>(AuctionRules::BuyKind::Buyout);
    bool const taken = buyout ? AuctionMemory::TakenOf(bot->GetGUID().GetCounter()).boughtOut == visit.awaitAuction
                              : paid == visit.awaitPrice;
    if (taken)
    {
        RenewLimit(botAI);
        visit.spent += paid;
        visit.bagTaken = visit.bagTaken || visit.awaitBag;
        visit.gearTaken = visit.gearTaken || visit.awaitGear;
        // Strength SG7: the buy trip's gear purchases, for the row at its end (Planner::OnStatusEnd)
        BankMail::StrengthTrip& trip = botAI->bankMail.strengthTrip;
        if (trip.on && visit.awaitGear)
        {
            ++trip.purchases;
            trip.spent += paid;
        }
        visit.resaleTaken = visit.resaleTaken || visit.awaitResale;
        if (visit.awaitGift)
        {
            visit.giftTaken = true;
            Guilds::NoteGiftPaid(bot, visit.awaitPrice);
        }
        // EC47: the purchase answers the bot's ask of the item, if it left one
        AuctionIndex::NoteServedAsk(visit.awaitingEntry, bot->GetGUID().GetCounter());
        // WPC18: the green line's purchase is marked to disenchant (BankMailState.h), a buyout and a bid alike
        if (visit.awaitGreen)
        {
            MarkBoughtToDisenchant(botAI->bankMail, visit.awaitingEntry);
            // Only a buyout waits in the mail now; a won bid comes later
            if (buyout)
                if (WorldTravel::ErrandTask* const task = botAI->rpgInfo.RunningErrandTask())
                    task->Greens = true;
        }
        if (buyout && visit.awaitOwner == static_cast<uint8>(AuctionRules::LineOwner::SaleInput))
            NoteSaleInput(botAI, bot, paid);
        // A quest's line, and one the town run still lacks units of, opens again (ReopensAfterBuyout): the units just
        // bought wait in the mail, which the buy list counts. It ends when the house has none within the limit
        uint32 const runUnits = RunBuyUnits(botAI->bankMail.townRun, visit.awaitingEntry);
        bool const runLacks = runUnits && runUnits > RunHeldUnits(botAI, bot, visit.awaitingEntry);
        if (buyout &&
            AuctionRules::ReopensAfterBuyout(static_cast<AuctionRules::LineOwner>(visit.awaitOwner), runLacks))
            std::erase(visit.decided, visit.awaitKey);
        if (buyout)
            ++visit.bought;
        else
        {
            ++visit.bids;
            ++visit.openBids;
            EventLog::Emit(bot, EventLog::EventType::AuctionBid, "bid", visit.awaitingEntry, visit.awaitPrice);
        }
        AuctionWords::Reason const reason =
            buyout ? AuctionWords::Reason::UnderCeiling : static_cast<AuctionWords::Reason>(visit.awaitReason);
        WriteBuyRow(bot, buyout ? AuctionWords::Choice::Buy : AuctionWords::Choice::Bid, reason, visit.awaitPrice,
                    visit.awaitCeiling, visit.awaitCost, visit.awaitSpendable, visit.awaitOwner, visit.awaitSlot,
                    visit.awaitingEntry);
        WriteFactorRow(botAI, bot, reason, visit.awaitFactor, visit.awaitOwner, visit.awaitWorth, visit.awaitUnits,
                       visit.awaitingEntry);
    }
    else
    {
        AuctionWords::Reason const reason = RefusalOf(visit.bidError, bot->GetMoney() < visit.awaitPrice);
        WriteRefusedRow(bot, reason, visit.awaitPrice, visit.awaitAge, visit.awaitKind, visit.awaitingEntry);
        // As a player clicks the next lot: the line is decided again without this auction; a gear line, which names
        // it, is built again so its slot takes its next-best piece (EC24), while no gear purchase was taken on the
        // visit: a piece taken comes by mail, so a rebuild would line its slot again (the strength trip buys several)
        visit.refusedAuctions.push_back(visit.awaitAuction);
        if (visit.awaitGear && !visit.gearTaken)
            visit.gearBuilt = false;
        std::erase(visit.decided, visit.awaitKey);
        LOG_DEBUG("playerbots",
                  "[Auction] {} {} of item {} at {} copper on auction {} not taken by the core: {} (index {} s old)",
                  bot->GetName(), buyout ? "buyout" : "bid", visit.awaitingEntry, visit.awaitPrice, visit.awaitAuction,
                  AuctionWords::ReasonWord(reason), visit.awaitAge);
    }
    visit.awaitAuction = 0;
    visit.bidError = 0;
    visit.awaitingEntry = 0;
    return VisitTurn{VisitNext::Continue};
}

// The core took the stack when its add hook saw a listing of the item since the packet went out (the AuctionPost row
// comes from that hook); a stack listed in part is a post, with the units still to list beside it. The handler runs in
// the world thread's drain after this tick's map update: the answer shows from the next world tick on
VisitTurn AwaitListing(PlayerbotAI* botAI, Player* bot)
{
    AuctionVisitData& visit = botAI->bankMail.auctionData;
    if (GameTick() == visit.stepTick || bot->IsBeingTeleported())
        return VisitTurn{VisitNext::Pending};
    if (visit.awaitAuction)
        return AwaitPurchase(botAI, bot);
    AuctionMemory::Taken const taken = AuctionMemory::TakenOf(bot->GetGUID().GetCounter());
    if (taken.listings != visit.listingsBefore && taken.listed == visit.awaitingEntry)
    {
        RenewLimit(botAI);
        ++visit.posted;
        uint32 const deposit = visit.moneyBefore > bot->GetMoney() ? visit.moneyBefore - bot->GetMoney() : 0;
        visit.deposits += deposit;
        Item const* const left = bot->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(visit.awaiting));
        AuctionWords::Reason const reason =
            visit.relist ? AuctionWords::Reason::Expired : AuctionWords::Reason::AboveVendor;
        WriteRow(bot, visit.relist ? AuctionWords::Choice::Relist : AuctionWords::Choice::Post, reason, visit.ask,
                 visit.floor, deposit, visit.awaitingEntry, left ? ListUnits(botAI, left, visit.tried) : 0,
                 visit.notes.disenchant);
        WriteChanceRow(bot, reason, visit.chance, visit.hours, visit.notes, visit.awaitingEntry);
        WriteTermsRow(bot, visit, taken.seconds);
    }
    else
    {
        // A refusal steps the expiry memory as a hold does, so a stack the core always refuses stops being stock
        // (RelistLimit) instead of drawing a trip at every plan
        ++visit.refused;
        MarkEntryTried(bot, visit.awaitingEntry, visit.tried);
        AuctionMemory::Held(bot->GetGUID().GetCounter(), visit.awaitingEntry);
        LOG_DEBUG("playerbots", "[Auction] {} listing of item {} at {} copper not taken by the core", bot->GetName(),
                  visit.awaitingEntry, visit.ask);
    }
    visit.awaiting = 0;
    return VisitTurn{VisitNext::Continue};
}

}  // namespace

namespace
{
// Null while the upkeep index is built
std::shared_ptr<UpkeepNeeds::VisitNeeds const> NeedsNow(PlayerbotAI* botAI)
{
    std::shared_ptr<Planner::UpkeepIndex const> const upkeep =
        Planner::UpkeepIndexReady() ? Planner::CurrentUpkeepIndex() : nullptr;
    return upkeep ? NewRpgInternal::ErrandNeeds(botAI, upkeep) : nullptr;
}
}  // namespace

uint64 MarketKeptNow(PlayerbotAI* botAI)
{
    std::shared_ptr<UpkeepNeeds::VisitNeeds const> const needs = NeedsNow(botAI);
    return needs ? UpkeepNeeds::MarketKept(needs->needs) : std::numeric_limits<uint64>::max();
}

namespace
{

// A PerfMonitor row of the buy step (map-thread microseconds since `started`)
void RecordStep(std::string_view row, std::chrono::steady_clock::time_point started)
{
    auto const us =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
    if (PerformanceData* data = sPerfMonitor.acquire(PERF_MON_TOTAL, row))
        data->Record(static_cast<uint64>(std::max<long long>(us, 0)));
}

// What the buy step reads of the bot once per call (AH11e): its draw facts, the reference table and the visit's key,
// which a refusal's retry keeps and the next visit renews; the house's fees, the bot's kind of bidder and whether it is
// a flipper (AH22)
struct BuyerAtVisit
{
    AuctionRules::SellerFacts facts;
    std::shared_ptr<AuctionRules::Table const> reference;
    uint64 visitKey{0};
    AuctionRules::Fees fees;
    AuctionRules::BidderKind kind{AuctionRules::BidderKind::LeastRaise};
    bool flipper{false};
};

static_assert(static_cast<int>(AuctionRules::BidderKind::LeastRaise) == 0 &&
                  static_cast<int>(AuctionRules::BidderKind::Worth) == 1 &&
                  static_cast<int>(AuctionRules::BidderKind::AtEnd) == 2,
              "TestConstraints::BidderForced answers in BidderKind's order");

// The kind of bidder and the flipper are habits of the bot's traits (AuctionRules::BidderOf, IsFlipper) unless a
// case's row forces them
BuyerAtVisit BuyerAt(PlayerbotAI* botAI, uint8 houseId)
{
    BuyerAtVisit at{AuctionSeller::FactsOf(botAI), AuctionReference::Current(), botAI->bankMail.visit.startedMs};
    at.fees = AuctionReference::HouseFees(houseId);
    int const forced = TestConstraints::BidderForced(botAI->testConstraints);
    at.kind = forced != TestConstraints::BIDDER_NONE
                  ? static_cast<AuctionRules::BidderKind>(forced)
                  : AuctionRules::BidderOf(at.facts.drawId, at.facts.patience,
                                           AuctionRules::MoneySense(at.facts.thrift, at.facts.thoroughness));
    at.flipper = TestConstraints::FlipperForced(botAI->testConstraints) ||
                 AuctionRules::IsFlipper(at.facts.drawId, at.facts.greed);
    return at;
}

// A line as the bot estimates it at this visit: its draw, the line with it, and the most it pays a unit
struct LineDraw
{
    double factor{1.0};
    AuctionRules::BuyLine line;
    uint64 limit{0};
};

LineDraw DrawOf(BuyerAtVisit const& at, AuctionIndex::Snapshot const& index, AuctionRules::BuyLine const& line,
                int64 now)
{
    LineDraw draw;
    uint64 reference = 0;
    if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(line.item))
    {
        AuctionIndex::Evidence const evidence = index.EvidenceOf(
            line.item, AuctionIndex::KindOf(proto->Class, proto->Quality, proto->RequiredLevel, proto->ItemLevel));
        draw.factor = AuctionRules::BeliefDraw(at.facts.drawId, at.facts.greed, now, line.item, evidence.item,
                                               AuctionRules::DrawSide::Buyer);
        if (at.reference)
            if (AuctionRules::ItemReference const* row = at.reference->Find(line.item))
                reference = row->copper;
    }
    draw.line = AuctionRules::DrawnLine(line, draw.factor);
    draw.limit = AuctionRules::DemandLimit(draw.line, reference, draw.factor, at.facts.drawId, at.visitKey);
    return draw;
}

// Economy 3 EF2: before the visit's first purchase the run's casts fall to those every reagent allows: the units held,
// planned at a vendor and sold here at the bot's price now. The plan counted them on the way, and the lines are decided
// one after the other: a run bought 20 herbs for 12 casts and then found 6 of the other herb. True when they fell
bool CutRunToHouse(PlayerbotAI* botAI, Player* bot, AuctionIndex::Snapshot const& index, uint8 houseId,
                   BuyerAtVisit const& at, std::vector<AuctionRules::BuyLine> const& lines)
{
    TownRun const& run = botAI->bankMail.townRun;
    if (!run.recipe || run.crafted)
        return false;
    AuctionMemory::SellerMemory const memory = AuctionMemory::MemoryOf(bot->GetGUID().GetCounter());
    int64 const now = static_cast<int64>(GameTime::GetGameTime().count());
    bool fell = false;
    for (std::pair<uint32, uint32> const& reagent : run.held)
    {
        uint32 const item = reagent.first;
        auto const line = std::find_if(lines.begin(), lines.end(), [item](AuctionRules::BuyLine const& want)
                                       { return want.item == item && want.owner == AuctionRules::LineOwner::Path; });
        AuctionIndex::ItemEntry const* const entry = line != lines.end() ? index.Find(item) : nullptr;
        uint32 house = 0;
        if (entry)
        {
            LineDraw const draw = DrawOf(at, index, *line, now);
            uint64 const most = std::min<uint64>(AuctionRules::CeilingOf(draw.line), draw.limit);
            house = WorldTravel::HouseStockOf(entry->offers, houseId, most, RunBuyUnits(run, item),
                                              [&memory, now](AuctionIndex::OfferLine const& lot)
                                              { return StillForSale(lot, memory, now); })
                        .Units;
        }
        fell = CutRunCasts(botAI, bot, item, house) || fell;
    }
    return fell;
}

// What a purchase's rows say beside its line; copper but for the units
struct PurchaseNote
{
    uint64 ceiling{0};
    uint64 cost{0};
    uint64 spendable{0};
    uint64 worth{0};
    uint32 units{0};
};

// Sends the core's bid packet for the choice and awaits its answer (AwaitPurchase). `gift`: it is for a guildmate
// (guilds WGU5b)
void SendPurchase(Player* bot, AuctionVisitData& visit, Creature const* auctioneer, uint32 indexMs,
                  AuctionRules::BuyLine const& line, AuctionRules::BuyChoice const& choice, PurchaseNote const& note,
                  bool gift)
{
    // QueuePacket takes ownership; the world thread runs the handler when it drains the bot's session
    WorldPacket* packet = new WorldPacket(CMSG_AUCTION_PLACE_BID, BID_PACKET_BYTES);
    *packet << auctioneer->GetGUID() << choice.auctionId << Clamped(choice.price);
    visit.bidError = 0;
    bot->GetSession()->QueuePacket(packet);
    visit.awaitKey = AuctionRules::DecidedKey(line);
    visit.awaitAuction = choice.auctionId;
    visit.awaitingEntry = line.item;
    visit.awaitPrice = Clamped(choice.price);
    visit.awaitCeiling = Clamped(note.ceiling);
    visit.awaitCost = Clamped(note.cost);
    visit.awaitSpendable = Clamped(note.spendable);
    visit.awaitKind = static_cast<uint8>(choice.kind);
    visit.awaitReason = static_cast<uint8>(choice.reason);
    visit.awaitFactor = FactorPercent(line);
    visit.awaitOwner = static_cast<uint8>(line.owner);
    visit.awaitWorth = Clamped(note.worth);
    visit.awaitUnits = note.units;
    visit.awaitSlot = line.useSlot;
    visit.awaitBag = line.owner == AuctionRules::LineOwner::Bag;
    visit.awaitGear = line.owner == AuctionRules::LineOwner::Gear && !EnchantPieces::IsUpgrade(line.item);
    visit.awaitResale = line.owner == AuctionRules::LineOwner::Resale;
    visit.awaitGift = gift;
    visit.awaitGreen = line.owner == AuctionRules::LineOwner::Path && visit.greenItem && line.item == visit.greenItem;
    visit.awaitAge = getMSTimeDiff(indexMs, getMSTime()) / IN_MILLISECONDS;
    visit.moneyBefore = bot->GetMoney();
    visit.stepTick = GameTick();
}

// One line of the buy step, decided once per visit unless the core refuses its purchase (then again, without the
// refused auctions) or it opens again (ReopensAfterBuyout): the units of the lots the bot leads are on
// their way, the line's worth carries the bot's estimate and its price limit is drawn for the visit; the bot bids as
// its kind of bidder (AH.32, AH.34, AuctionRules::ChooseAtVisit, as the market simulation's buyer); a buyout or bid
// goes out as the core's bid packet and the step awaits its answer (true); a skip writes its rows (false). One bag, one
// gear and one resale purchase per visit, and the upgrade line's one (WPC36b, WI22d: a gear line of a scroll or gem,
// not capped by the gear purchase); the purse is read at every line, so the gold spent counts
bool DecideLine(PlayerbotAI* botAI, Player* bot, Creature const* auctioneer, uint8 houseId,
                AuctionIndex::Snapshot const& index, BuyerAtVisit const& at, AuctionRules::BuyLine line)
{
    AuctionVisitData& visit = botAI->bankMail.auctionData;
    uint64 const key = AuctionRules::DecidedKey(line);
    if (std::find(visit.decided.begin(), visit.decided.end(), key) != visit.decided.end())
        return false;
    visit.decided.push_back(key);
    bool const bag = line.owner == AuctionRules::LineOwner::Bag;
    bool const gear = line.owner == AuctionRules::LineOwner::Gear && !EnchantPieces::IsUpgrade(line.item);
    bool const resale = line.owner == AuctionRules::LineOwner::Resale;
    // The strength buy trip (SG7) buys gear for every slot behind
    if ((bag && visit.bagTaken) || (gear && Strength::GearCapped(visit.gearTaken, botAI->bankMail.strengthTrip.on)) ||
        (resale && visit.resaleTaken))
        return false;

    AuctionConfig const& config = sPlayerbotAIConfig.Auction;
    AuctionIndex::CurrentOffers const none;
    AuctionIndex::ItemEntry const* entry = index.Find(line.item);
    AuctionIndex::CurrentOffers const& offers = entry ? entry->offers : none;
    uint64 const ownGuid = bot->GetGUID().GetRawValue();
    // A line the bot's leading bids cover writes no row
    AuctionRules::BuyLine const led = AuctionRules::LineAfterBids(line, offers, ownGuid);
    if (!led.units)
        return false;

    uint64 const spendable = AuctionRules::Spendable(bot->GetMoney(), visit.kept, 0);
    AuctionRules::BuyInput buyer;
    buyer.spendable = spendable;
    buyer.openBids = visit.openBids;
    buyer.openBidsMax = config.OpenBidsMax;
    buyer.now = static_cast<std::int64_t>(GameTime::GetGameTime().count());
    buyer.ownGuid = ownGuid;
    buyer = AuctionRules::BidderBuyer(buyer, at.kind, line.owner, at.fees, config);
    buyer = AuctionRules::SpreadBuyer(buyer, at.facts.drawId, at.visitKey, line.item);
    LineDraw const draw = DrawOf(at, index, led, buyer.now);
    AuctionRules::BuyLine const& drawn = draw.line;
    uint64 const limit = draw.limit;
    // EC24: a lot of this house sold or removed since the snapshot is left out at once, as one the core refused on
    // this visit
    std::vector<uint32> excluded = visit.refusedAuctions;
    for (AuctionIndex::OfferLine const& candidate : offers.cheapest)
        if (candidate.houseId == houseId && AuctionIndex::Gone(candidate.id) &&
            std::find(excluded.begin(), excluded.end(), candidate.id) == excluded.end())
            excluded.push_back(candidate.id);
    AuctionRules::BuyChoice const choice = AuctionRules::ChooseAtVisit(offers, drawn, houseId, excluded, buyer, limit);

    // The chosen offer, or a skip's nearest, for the row's amounts
    AuctionRules::OfferInput offer;
    bool found = false;
    for (AuctionIndex::OfferLine const& candidate : offers.cheapest)
        if (choice.auctionId && candidate.id == choice.auctionId)
        {
            offer = {candidate, led.units, led.excessUnitWorth};
            found = true;
            break;
        }
    uint64 const price = choice.kind != AuctionRules::BuyKind::Skip ? choice.price
                         : found                                    ? AuctionRules::RankPrice(offer.line)
                                                                    : 0;
    uint64 const covered = found ? AuctionRules::Covered(offer) : led.units;
    uint64 const ceiling = AuctionRules::CeilingOf(drawn) * covered;
    uint64 const worth = WorthPerUnit(drawn) * covered;
    uint32 const units = found ? AuctionRules::LotUnits(offer.line) : 0;
    uint8 const owner = static_cast<uint8>(line.owner);
    uint64 const cost = found ? AuctionRules::LineCost(offer, price) : 0;
    if (choice.kind == AuctionRules::BuyKind::Skip)
    {
        // EC39: an ask left unbought goes to the index's inbox, which the world thread drains into its book; a line
        // that lost one of its offers to a refusal at this visit lost a race, it found an offer; so did one that would
        // have bought or bid on a lot gone since the snapshot (EC24: another buyer took it). A gone lot over the limit
        // or of another house is no lost race, the ask stays unmet
        bool lostRace = std::any_of(offers.cheapest.begin(), offers.cheapest.end(),
                                    [&visit](AuctionIndex::OfferLine const& candidate)
                                    {
                                        return std::find(visit.refusedAuctions.begin(), visit.refusedAuctions.end(),
                                                         candidate.id) != visit.refusedAuctions.end();
                                    });
        if (!lostRace && excluded.size() > visit.refusedAuctions.size())
            lostRace = AuctionRules::ChooseAtVisit(offers, drawn, houseId, visit.refusedAuctions, buyer, limit).kind !=
                       AuctionRules::BuyKind::Skip;
        // Economy EC55b: of the bags a crafter could make the bot asks for the visit's one alone, else every asked bag
        // the index knows would be asked for by each later bot too
        std::vector<CraftedUses::Piece> const& pieces = GearWorth::PiecesNow();
        bool const otherBag = bag && line.item != visit.bagAsk &&
                              std::any_of(pieces.begin(), pieces.end(), [&line](CraftedUses::Piece const& piece)
                                          { return piece.bag && piece.item == line.item; });
        bool const asks = AuctionRules::IsUnmetAsk(choice, line.owner, lostRace) && !otherBag;
        if (asks)
            AuctionIndex::NoteUnmetAsk({line.item, AuctionRules::UnmetLimitEach(AuctionRules::CeilingOf(drawn), limit),
                                        led.units, buyer.now, bot->GetGUID().GetCounter()});
        WriteBuyRow(bot, AuctionWords::Choice::Skip, choice.reason, price, ceiling, cost, spendable, owner,
                    line.useSlot, line.item,
                    asks && ((bag && line.item == visit.bagAsk) || (gear && line.item == visit.gearAsk) ||
                             line.item == visit.upgradeAsk));
        WriteFactorRow(botAI, bot, choice.reason, FactorPercent(line), owner, worth, units, line.item);
        return false;
    }

    SendPurchase(bot, visit, auctioneer, index.takenMs, line, choice, {ceiling, cost, spendable, worth, units}, false);
    return true;
}

// The gear lines (gear WG7, PLAN 3.3, I4), once per visit after the buy list's lines, so the spendable gold and the
// worn gear are current. Without a line, one no_offer row per slot the bot would fill (empty or lagging; EC32): demand
// without supply, for the market's readers (item 0, the slot as the value). On the strength buy trip (SG7, PLAN 3.4)
// only the lines of slots behind stay, the one that lags most first. Off the strength trip then the upgrade line of a
// scroll or gem (profession coverage WPC36b, item use WI22d, EnchantPieces::ScrollLineAt), where none is listed an ask
// for the one most worth to the bot (WPC48, EnchantPieces::AskAt), and last the piece of gear a
// crafter could make that the bot asks for (economy EC55b, GearWorth::AskAt): a line that finds no offer within its
// limit and leaves the ask, after a gear purchase of the visit none
void BuildGearLines(PlayerbotAI* botAI, Player* bot, AuctionIndex::Snapshot const& index, uint8 houseId)
{
    AuctionVisitData& visit = botAI->bankMail.auctionData;
    visit.gearBuilt = true;
    auto const started = std::chrono::steady_clock::now();
    uint64 const spendable = AuctionRules::Spendable(bot->GetMoney(), visit.kept, 0);
    GearWorth::AuctionGear gear;
    if (!GearWorth::BuysNoGear(spendable))
    {
        gear = GearWorth::LinesAt(botAI, index, houseId, visit.only, visit.refusedAuctions, spendable);
        visit.giftGear = gear.lines;
    }
    else if (Guilds::MayAskForGift(bot))
        visit.giftGear = GearWorth::LinesAt(botAI, index, houseId, visit.only, visit.refusedAuctions,
                                            std::numeric_limits<uint64>::max())
                             .lines;
    BankMail::StrengthTrip& trip = botAI->bankMail.strengthTrip;
    if (trip.on)
    {
        trip.reached = true;
        Strength::GearReading const reading = Strength::ReadGear(bot);
        std::vector<float> lags;
        for (uint8 const slot : gear.slots)
            lags.push_back(slot < Strength::EQUIPMENT_SLOTS ? reading.lag.slots[slot].lag : 0.0f);
        std::vector<AuctionRules::BuyLine> behind;
        for (std::size_t const i : Strength::BehindFirst(lags))
            behind.push_back(gear.lines[i]);
        gear.lines = std::move(behind);
    }
    visit.gearLines = std::move(gear.lines);
    visit.gearOffered |= gear.offered;
    RecordStep("auction gear lines", started);
    if (visit.gearLines.empty() && spendable > 0 && WorldLog::Active())
        for (uint8 const slot : gear.noOfferSlots)
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Auction,
                               AuctionWords::ChoiceWord(AuctionWords::Choice::Skip),
                               AuctionWords::ReasonWord(AuctionWords::Reason::NoOffer), static_cast<float>(slot),
                               {{"spendable", static_cast<float>(spendable)}}, 0);
    if (trip.on)
        return;
    auto const scrollStarted = std::chrono::steady_clock::now();
    bool listed = false;
    if (std::optional<AuctionRules::BuyLine> const scroll =
            EnchantPieces::ScrollLineAt(botAI, index, houseId, visit.only, spendable))
    {
        visit.gearLines.push_back(*scroll);
        listed = true;
    }
    RecordStep("auction scroll line", scrollStarted);
    if (GearWorth::BuysNoGear(spendable))
        return;
    auto const askStarted = std::chrono::steady_clock::now();
    if (!listed)
        if (std::optional<CraftedAsks::Ask> const ask =
                EnchantPieces::AskAt(botAI, index, houseId, visit.only, spendable))
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(ask->item);
            AuctionRules::BuyLine line =
                GearWorth::GearLine(ask->item, ask->worth, ask->bound, Planner::CopperWeightOf(botAI));
            line.excessUnitWorth = proto ? proto->SellPrice : 0;
            visit.upgradeAsk = ask->item;
            visit.gearLines.push_back(line);
        }
    if (std::optional<CraftedAsks::Ask> const ask =
            GearWorth::AskAt(botAI, index, houseId, visit.only, visit.gearOffered, spendable))
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(ask->item);
        AuctionRules::BuyLine line = GearWorth::GearLine(ask->item, ask->worth, 0, Planner::CopperWeightOf(botAI));
        line.excessUnitWorth = proto ? proto->SellPrice : 0;
        visit.gearAsk = ask->item;
        visit.gearLines.push_back(line);
    }
    RecordStep("auction craftable asks", askStarted);
}

// The bag a crafter could make that the bot asks for at this visit (economy EC55b, CraftedAsks::BagAsk), chosen once
// before the buy list's lines are decided, off the strength trip: none where a bag line has an offer within its
// ceiling. The index may not know the bag, so it has no line of the buy list: then `lines` gets it (BuyNext)
void ChooseBagAsk(PlayerbotAI* botAI, Player* bot, AuctionIndex::Snapshot const& index, uint8 houseId,
                  std::vector<AuctionRules::BuyLine> const& lines)
{
    AuctionVisitData& visit = botAI->bankMail.auctionData;
    visit.bagAskBuilt = true;
    if (botAI->bankMail.strengthTrip.on || !botAI->KeepsPossessions())
        return;
    auto const started = std::chrono::steady_clock::now();
    uint64 const ownGuid = bot->GetGUID().GetRawValue();
    auto const looksAt = [&visit](uint32 item)
    { return visit.only.empty() || std::find(visit.only.begin(), visit.only.end(), item) != visit.only.end(); };
    bool const offered = std::any_of(lines.begin(), lines.end(),
                                     [&](AuctionRules::BuyLine const& line)
                                     {
                                         uint64 const price =
                                             line.owner == AuctionRules::LineOwner::Bag && looksAt(line.item)
                                                 ? GearWorth::CheapestLotHere(index, line.item, houseId, ownGuid)
                                                 : 0;
                                         return price && price <= AuctionRules::CeilingOf(line);
                                     });
    std::function<uint32(ItemTemplate const*)> const worthOf = Planner::BagWorthOf(botAI);
    auto const read = [&](CraftedUses::Piece const& piece)
    {
        CraftedAsks::Read out;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(piece.item);
        if (proto && looksAt(piece.item))
            out = {worthOf(proto), 0, GearWorth::CheapestLotHere(index, piece.item, houseId, ownGuid)};
        return out;
    };
    uint64 const spendable = AuctionRules::Spendable(bot->GetMoney(), visit.kept, 0);
    if (std::optional<CraftedAsks::Ask> const ask = CraftedAsks::BagAsk(
            GearWorth::PiecesNow(), {bot->GetLevel(), spendable, Planner::CopperWeightOf(botAI)}, offered, read))
    {
        visit.bagAsk = ask->item;
        visit.bagAskWorth = ask->worth;
    }
    RecordStep("auction craftable asks", started);
}

// Profession coverage WPC18 (PLAN 3.9, DECISIONS WPC.27): an enchanter's green line, once per visit after the gear
// lines, off the strength trip. What the stretch lacks is the buy list's path lines (units and ceilings, AH.19 and
// WPC.27's one ceiling), less the expected yields of the greens the bot already holds to disenchant (bags, bank and
// mail); each green of this house's lots whose group the bot's skill breaks down is worth those yields
// (GreenBuy::Worth), and the line names the one most worth above its price (GreenBuy::Choose), a path line with that
// worth as its ceiling for one unit. A green the bot would wear or keeps for a later level is not a candidate. Built
// here, at the current offers (R1): one pass over the snapshot's items, as the scroll line's
void BuildGreenLine(PlayerbotAI* botAI, Player* bot, AuctionIndex::Snapshot const& index, uint8 houseId,
                    std::vector<AuctionRules::BuyLine> const& lines)
{
    AuctionVisitData& visit = botAI->bankMail.auctionData;
    uint32 const skill = bot->GetSkillValue(SKILL_ENCHANTING);
    std::shared_ptr<Recipes::RecipeIndex const> const recipes = Planner::CurrentRecipeIndex();
    if (!botAI->KeepsPossessions() || !skill || !recipes ||
        !bot->HasSpell(Recipes::ProcessSpell(Recipes::ProcessKind::Disenchant)))
        return;
    auto const started = std::chrono::steady_clock::now();
    GreenBuy::Lacking lacking;
    for (AuctionRules::BuyLine const& line : lines)
        if (line.owner == AuctionRules::LineOwner::Path)
            lacking[line.item] = {static_cast<double>(line.units), AuctionRules::CeilingOf(line)};
    if (lacking.empty())
        return;
    for (uint32 const entry : botAI->bankMail.disenchantBought)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
        Recipes::Process const* process = proto ? recipes->DisenchantOf(proto->DisenchantID) : nullptr;
        if (process)
            GreenBuy::Expect(*process,
                             bot->GetItemCount(entry, true) + BankMail::UnitsOf(botAI->bankMail.mail.units, entry),
                             lacking);
    }

    uint64 const ownGuid = bot->GetGUID().GetRawValue();
    int64 const now = static_cast<int64>(GameTime::GetGameTime().count());
    AiObjectContext* context = botAI->GetAiObjectContext();
    std::vector<GreenBuy::Candidate> candidates;
    for (auto const& [item, entry] : index.items)
    {
        if (!visit.only.empty() && std::find(visit.only.begin(), visit.only.end(), item) == visit.only.end())
            continue;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
        if (!proto || proto->Quality != ITEM_QUALITY_UNCOMMON || !proto->DisenchantID ||
            (proto->Class != ITEM_CLASS_WEAPON && proto->Class != ITEM_CLASS_ARMOR) ||
            proto->Bonding == BIND_WHEN_PICKED_UP || skill < static_cast<uint32>(proto->RequiredDisenchantSkill))
            continue;
        Recipes::Process const* process = recipes->DisenchantOf(proto->DisenchantID);
        if (!process || skill < process->rank)
            continue;
        double const worth = GreenBuy::Worth(*process, lacking);
        if (!(worth > 0.0))
            continue;
        bool asked = false;  // the item rules are asked at the entry's first lot of this house
        for (AuctionIndex::OfferLine const& lot : entry.offers.cheapest)
        {
            if (lot.houseId != houseId || lot.endTime < now || lot.bidder == ownGuid)
                continue;
            if (!asked)
            {
                asked = true;
                ItemUsage const usage = context->GetValue<ItemUsage>("item usage", item)->Get();
                if (usage == ITEM_USAGE_EQUIP || usage == ITEM_USAGE_REPLACE || usage == ITEM_USAGE_BANK ||
                    usage == ITEM_USAGE_KEEP || usage == ITEM_USAGE_QUEST)
                    break;
            }
            candidates.push_back({item, AuctionRules::RankPrice(lot), worth});
        }
    }
    if (std::optional<std::size_t> const chosen = GreenBuy::Choose(candidates))
    {
        GreenBuy::Candidate const& green = candidates[*chosen];
        visit.greenItem = green.item;
        visit.gearLines.push_back(
            AuctionRules::LineOf(AuctionRules::LineOwner::Path, green.item, 1, green.worth, -1.0, 1.0f, 0));
    }
    RecordStep("auction green line", started);
}

// A flipper's resale lines (AH22, PLAN 3.12), once per visit after the gear lines: for each item in its view
// (AuctionRules::InResaleView), the cheapest lot of this house whose least price lies under the line's ceiling
// (AuctionRules::ResaleLine), in item order. Built here, at the current offers, never away (R1)
void BuildResaleLines(PlayerbotAI* botAI, AuctionIndex::Snapshot const& index, uint8 houseId, BuyerAtVisit const& at,
                      std::vector<AuctionRules::BuyLine> const& lines)
{
    AuctionVisitData& visit = botAI->bankMail.auctionData;
    visit.resaleBuilt = true;
    if (!at.flipper)
        return;
    auto const started = std::chrono::steady_clock::now();
    AuctionRules::ResaleKindSet const kinds = AuctionRules::ResaleKinds(at.facts.drawId);
    for (auto const& [item, entry] : index.items)
    {
        bool const ordered = std::find(visit.only.begin(), visit.only.end(), item) != visit.only.end();
        if ((!visit.only.empty() && !ordered) || !entry.typical.unitPrice)
            continue;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
        if (!proto)
            continue;
        auto const sameItem = [item](AuctionRules::BuyLine const& line) { return line.item == item; };
        bool const ownLine = std::any_of(lines.begin(), lines.end(), sameItem) ||
                             std::any_of(visit.gearLines.begin(), visit.gearLines.end(), sameItem);
        AuctionRules::ResaleItem const view{
            proto->Class,     proto->SubClass, proto->Quality,      proto->InventoryType,
            proto->SellPrice, proto->Bonding,  entry.typical.basis, at.reference && at.reference->Values(item)};
        if (!AuctionRules::InResaleView(kinds, view, ownLine, ordered))
            continue;
        for (AuctionIndex::OfferLine const& offer : entry.offers.cheapest)
        {
            if (offer.houseId != houseId)
                continue;
            AuctionRules::BuyLine lot;
            lot.item = item;
            lot.units = AuctionRules::LotUnits(offer);
            lot.auctionId = offer.id;
            AuctionRules::BuyLine const line =
                AuctionRules::ResaleLine(lot, entry.typical.unitPrice, proto->SellPrice, at.fees);
            if (AuctionRules::NextBid(offer) < AuctionRules::CeilingOf(line) * lot.units)
            {
                visit.resaleLines.push_back(line);
                break;
            }
        }
    }
    std::sort(visit.resaleLines.begin(), visit.resaleLines.end(),
              [](AuctionRules::BuyLine const& a, AuctionRules::BuyLine const& b) { return a.item < b.item; });
    RecordStep("auction resale lines", started);
}
}  // namespace

bool StillForSale(AuctionIndex::AuctionFacts const& lot, AuctionMemory::SellerMemory const& memory, int64 now)
{
    return lot.endTime >= now && !AuctionIndex::Gone(lot.id) &&
           std::none_of(memory.listings.begin(), memory.listings.end(),
                        [&lot](AuctionMemory::Listing const& listing) { return listing.auctionId == lot.id; });
}

namespace
{
// The cheapest unit buyout of an item in this house for a buyer of `wanted` units (0: any), rounded up to the copper
// (SaleInputs::LotPriceEach): no lot of the bot's own, none gone since the snapshot; 0 none
uint32 CheapestUnitHere(AuctionIndex::ItemEntry const* entry, uint8 houseId, AuctionMemory::SellerMemory const& memory,
                        int64 now, uint32 wanted = 0)
{
    uint64 cheapest = 0;
    if (!entry)
        return 0;
    for (AuctionIndex::OfferLine const& lot : entry->offers.cheapest)
    {
        if (lot.houseId != houseId || !lot.buyout || !StillForSale(lot, memory, now))
            continue;
        uint64 const each = SaleInputs::LotPriceEach(lot.buyout, AuctionRules::LotUnits(lot), wanted);
        cheapest = cheapest ? std::min(cheapest, each) : each;
    }
    return Clamped(cheapest);
}

// The buy list at the auctioneer: item use's wants see what stands in this house now (WA.4), and the path's lines cover
// the town run's casts (economy ED5c). Only here: a needs list, the bridge or a guild's ask claims nothing for a run
std::vector<AuctionRules::BuyLine> BuyListHere(PlayerbotAI* botAI, Player* bot, AuctionIndex::Snapshot const& index,
                                               uint8 houseId)
{
    AuctionMemory::SellerMemory const memory = AuctionMemory::MemoryOf(bot->GetGUID().GetCounter());
    int64 const now = static_cast<int64>(GameTime::GetGameTime().count());
    TownRun const& run = botAI->bankMail.townRun;
    return Planner::BuyListOf(
        botAI, [&index, &memory, houseId, now](uint32 item)
        { return CheapestUnitHere(index.Find(item), houseId, memory, now); },
        [&run](uint32 item) { return RunBuyUnits(run, item); });
}

// Economy EC40b (EC.13): the products buyers asked for and did not get that the bot can make here, and the inputs it
// buys for them (SaleInputs::PlanOrder), after every other line, so they take of the gold those left. Built once before
// the visit lists its stock too (`forecast`, no rows), so it does not list the held inputs of what it then buys for.
// The stop then takes the mail, crafts and posts (NewRpgErrandVisit.cpp), so nothing is bought without a mailbox near,
// nor again on the trip once it did. A product the bot has a line of its own for or its path uses is none; one that
// shares an input with a product chosen before waits for another visit. A row per product asked for that it knows
void BuildSaleOrders(PlayerbotAI* botAI, Player* bot, AuctionIndex::Snapshot const& index, uint8 houseId,
                     std::vector<AuctionRules::BuyLine> const& lines, bool forecast)
{
    AuctionVisitData& visit = botAI->bankMail.auctionData;
    SaleInputs::Run& run = botAI->bankMail.saleRun;
    visit.saleBuilt = !forecast;
    if (!run.crafts.empty())
        return;
    run.orders.clear();
    run.ownCasts.clear();
    std::shared_ptr<Recipes::RecipeIndex const> const recipes = Planner::CurrentRecipeIndex();
    if (!recipes || !visit.only.empty() || !botAI->KeepsPossessions() || botAI->bankMail.strengthTrip.on)
        return;
    auto const started = std::chrono::steady_clock::now();
    constexpr float REACH = WorldTravel::STOP_JOIN_YARDS;
    SkillPath::Path const* const path = Planner::KeptPath(botAI);
    uint64 const spendable = AuctionRules::Spendable(bot->GetMoney(), forecast ? MarketKeptNow(botAI) : visit.kept, 0);
    int64 const now = static_cast<int64>(GameTime::GetGameTime().count());
    uint32 const botLow = bot->GetGUID().GetCounter();
    std::function<double(Recipes::Recipe const&, double)> proceeds;
    AuctionMemory::SellerMemory memory;
    bool mailbox = false;
    uint64 committed = 0;
    std::vector<uint32> taken;  // the inputs of the products chosen
    std::vector<uint64> waits;  // WPC42: the waits the path's queue and the products chosen cast in
    if (path)
        for (SkillPath::Craft const& craft : path->queue)
            if (Recipes::Recipe const* queued = craft.source ? nullptr : recipes->RecipeOf(craft.spell))
                if (uint64 const wait = Recipes::WaitKey(*queued))
                    waits.push_back(wait);
    for (Recipes::Recipe const& recipe : recipes->Recipes())
    {
        if (recipe.effect != Recipes::Effect::Make || !recipe.product || recipe.reagents.empty())
            continue;
        AuctionIndex::ItemEntry const* entry = index.Find(recipe.product);
        if (!entry || entry->unmet.Empty() || !bot->HasSpell(Recipes::CastSpell(recipe.spell)) ||
            (path && SkillPath::MaterialOf(*path, recipe.product)) ||
            std::any_of(lines.begin(), lines.end(),
                        [&recipe](AuctionRules::BuyLine const& line) { return line.item == recipe.product; }) ||
            std::any_of(recipe.reagents.begin(), recipe.reagents.end(), [&taken](Recipes::ItemCount const& reagent)
                        { return std::find(taken.begin(), taken.end(), reagent.item) != taken.end(); }))
            continue;
        // WPC42: a craft cast once per wait is bought for only where that cast is free, and for one cast
        uint64 const wait = Recipes::WaitKey(recipe);
        if (wait && (std::find(waits.begin(), waits.end(), wait) != waits.end() || Cooling(bot, recipe)))
            continue;
        if (!proceeds)
        {
            proceeds = Planner::SaleProceedsNow(bot);
            memory = AuctionMemory::MemoryOf(botLow);
            mailbox = MailboxSpotNear(bot, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                                      bot->GetPositionZ(), REACH)
                          .has_value();
        }

        std::vector<SaleInputs::Reagent> reagents;
        for (Recipes::ItemCount const& reagent : recipe.reagents)
        {
            // The bags' units beyond what the path, the town run and the path's other sale crafts take
            SkillPath::Material const* const material = path ? SkillPath::MaterialOf(*path, reagent.item) : nullptr;
            uint32 const claimed =
                std::max<uint32>(material ? material->used : 0, TownRunUnits(botAI->bankMail.townRun, reagent.item)) +
                Planner::SaleCraftUnits(path, reagent.item, recipe.spell) + SaleInputs::OwnCastUnits(run, reagent.item);
            uint32 const held = Guilds::OwnInBags(bot, reagent.item);
            reagents.push_back({reagent.item, reagent.count, held > claimed ? held - claimed : 0,
                                CheapestUnitHere(index.Find(reagent.item), houseId, memory, now),
                                Planner::MaterialCopperEach(path, reagent.item)});
        }

        SaleInputs::Own own;
        for (AuctionMemory::Listing const& listing : memory.listings)
        {
            if (listing.entry != recipe.product)
                continue;
            auto const lot = std::find_if(entry->offers.cheapest.begin(), entry->offers.cheapest.end(),
                                          [&listing](AuctionIndex::OfferLine const& offer)
                                          { return offer.id == listing.auctionId; });
            own.standing += lot != entry->offers.cheapest.end() ? AuctionRules::LotUnits(*lot) : 1;
        }
        uint32 const each = std::max<uint32>(recipe.productCount, 1);
        own.held =
            bot->GetItemCount(recipe.product, true) + BankMail::UnitsOf(botAI->bankMail.mail.units, recipe.product);
        // M8-16: the inputs of the casts its spare units make for the asks stay too, whatever becomes of an order
        std::vector<uint32> queued;
        for (SaleInputs::Reagent const& reagent : reagents)
            queued.push_back(Planner::SaleCraftUnits(path, reagent.item) -
                             Planner::SaleCraftUnits(path, reagent.item, recipe.spell));
        SaleInputs::HoldOwnCasts(run, reagents, queued,
                                 SaleInputs::OwnCastsWanted(SaleInputs::HeldCasts(reagents),
                                                            SaleInputs::OpenUnits(*entry, own), each, wait != 0));
        own.held += SaleInputs::HeldCasts(reagents) * each;
        if (wait && SaleInputs::HeldCasts(reagents))
            continue;  // the bags hold the inputs of its one cast

        SaleInputs::Input in;
        in.askedUnits = entry->unmet.units;
        in.openUnits = SaleInputs::OpenUnits(*entry, own);
        if (wait)
            in.openUnits = std::min(in.openUnits, each);
        // An input to buy is weighed by the lots as this order would pay them: one herb wanted of a lot of 19 costs the
        // lot
        uint32 const ownCasts = SaleInputs::HeldCasts(reagents);
        uint32 const casts = SaleInputs::WantedCasts(reagents, in.openUnits, each);
        for (SaleInputs::Reagent& reagent : reagents)
            if (uint32 const wanted = SaleInputs::UnitsToBuy(reagent, ownCasts, casts); wanted && reagent.price)
                reagent.price = CheapestUnitHere(index.Find(reagent.item), houseId, memory, now, wanted);
        in.productsPerCast = each;
        in.spendable = spendable;
        in.committed = committed;
        in.lists = AuctionRules::StepsOf(memory.Of(recipe.product), now, AuctionSeller::DrawIdOf(bot)).all <=
                   sPlayerbotAIConfig.Auction.RelistLimit;
        SaleInputs::Plan plan = SaleInputs::PlanOrder(
            reagents, in, [&proceeds, &recipe](double inputs) { return proceeds(recipe, inputs); });
        bool const here = !plan.choice.casts || (mailbox && CanCraftHere(botAI, recipe, REACH));
        if (!forecast)
            WorldLog::Decision(
                bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(Professions::Choice::SaleInputs),
                here ? std::string_view(SaleInputs::REASON_WORDS[static_cast<std::size_t>(plan.choice.reason)])
                     : Professions::ReasonWord(Professions::Reason::NoStation),
                static_cast<float>(plan.choice.casts),
                {{"asked", static_cast<float>(in.openUnits)},
                 {"inputs", static_cast<float>(plan.inputsPerCast)},
                 {"proceeds", static_cast<float>(plan.proceedsPerCast)},
                 {"spendable", static_cast<float>(spendable)}},
                recipe.product);
        if (!here || !plan.choice.casts)
            continue;
        committed += plan.choice.spendCap;
        if (wait)
            waits.push_back(wait);
        plan.order.spell = recipe.spell;
        plan.order.product = recipe.product;
        for (SaleInputs::OrderInput const& input : plan.order.inputs)
            taken.push_back(input.item);
        run.orders.push_back(std::move(plan.order));
    }
    RecordStep("auction sale inputs", started);
}

// Guilds WGU5b: at the end of the buy step, the bag or piece of gear the bot wants most and cannot pay goes to the
// guild book. Of a kind it bought on this visit it asks for nothing more
void AskForGift(Player const* bot, AuctionVisitData const& visit, AuctionIndex::Snapshot const& index, uint8 houseId,
                std::vector<AuctionRules::BuyLine> const& lines)
{
    std::vector<AuctionRules::BuyLine> wanted;
    if (!visit.gearTaken)
        wanted = visit.giftGear;
    if (!visit.bagTaken)
        std::copy_if(lines.begin(), lines.end(), std::back_inserter(wanted),
                     [&visit](AuctionRules::BuyLine const& line)
                     {
                         return line.owner == AuctionRules::LineOwner::Bag &&
                                (visit.only.empty() ||
                                 std::find(visit.only.begin(), visit.only.end(), line.item) != visit.only.end());
                     });
    Guilds::AskForGift(bot, index, houseId, wanted, AuctionRules::Spendable(bot->GetMoney(), visit.kept, 0));
}

// Guilds WGU5b: what the bot buys for a guildmate, a buyout under the owner of the guild orders' lines. A refused lot
// is left out and the step asks again (true: it awaits the core's answer)
bool BuyGift(Player* bot, AuctionVisitData& visit, Creature const* auctioneer, uint8 houseId,
             AuctionIndex::Snapshot const& index)
{
    if (visit.giftTaken)
        return false;
    std::optional<Guilds::GiftBuyout> const gift = Guilds::NextGiftBuyout(bot, visit, index, houseId);
    if (!gift)
        return false;

    AuctionRules::BuyLine line = AuctionRules::LineOf(AuctionRules::LineOwner::Order, gift->item, 1,
                                                      static_cast<double>(gift->most), -1.0, 1.0f, 0);
    line.auctionId = gift->auction;
    AuctionRules::BuyChoice choice;
    choice.kind = AuctionRules::BuyKind::Buyout;
    choice.auctionId = gift->auction;
    choice.price = gift->price;
    SendPurchase(
        bot, visit, auctioneer, index.takenMs, line, choice,
        {gift->most, gift->price, AuctionRules::Spendable(bot->GetMoney(), visit.kept, 0), gift->most, line.units},
        true);
    return true;
}

// The buy step after the stock (WA4b, PLAN 3.6): each line of the buy list once per visit, then the gear lines, a
// flipper's resale lines, the glyphs, the buffs and the inputs of products to make for sale (BuildSaleOrders), at the
// house's current offers (WA.4: read only here, at the auctioneer), each by DecideLine. One auction per line, but for
// the lines that open again (ReopensAfterBuyout). A run's line the house does not cover lowers the run's casts, and the
// list is read again, so the reagents after it are bought for those casts alone (economy ED5c); before the first
// purchase the casts fall to what the house sells of every reagent (economy 3 EF2). The bot's own auctions
// are not left out by id (the index has no owner): the core refuses a bid on them (`own`), and the line goes on to the
// next offer as after any refusal; each refusal leaves one more auction out, so the retries end
VisitTurn BuyNext(PlayerbotAI* botAI, Player* bot, Creature const* auctioneer, uint8 houseId)
{
    AuctionVisitData& visit = botAI->bankMail.auctionData;
    std::shared_ptr<AuctionIndex::Snapshot const> const index = AuctionIndex::Current();
    if (!index)
        return VisitTurn{VisitNext::End, VisitEnd::Done};
    bool const first = !visit.buying;
    if (first)
    {
        visit.buying = true;
        visit.openBids = AuctionRules::OpenBids(*index, bot->GetGUID().GetRawValue());
        visit.kept = MarketKeptNow(botAI);
    }

    auto const started = std::chrono::steady_clock::now();
    BuyerAtVisit const at = BuyerAt(botAI, houseId);
    std::vector<AuctionRules::BuyLine> lines = BuyListHere(botAI, bot, *index, houseId);
    if (first && CutRunToHouse(botAI, bot, *index, houseId, at, lines))
        lines = BuyListHere(botAI, bot, *index, houseId);
    RecordStep("auction buy list", started);
    if (!visit.bagAskBuilt)
        ChooseBagAsk(botAI, bot, *index, houseId, lines);
    if (visit.bagAsk && std::none_of(lines.begin(), lines.end(),
                                     [&visit](AuctionRules::BuyLine const& line) { return line.item == visit.bagAsk; }))
        lines.push_back(AuctionRules::BagLine(visit.bagAsk, visit.bagAskWorth, 0, Planner::CopperWeightOf(botAI)));
    bool runFell = false;
    auto const buysOf = [&](int pass)
    {
        for (AuctionRules::BuyLine const& line : lines)
        {
            if (AuctionRules::VisitPass(line.owner) != pass ||
                (!visit.only.empty() && std::find(visit.only.begin(), visit.only.end(), line.item) == visit.only.end()))
                continue;
            if (DecideLine(botAI, bot, auctioneer, houseId, *index, at, line))
                return true;
            if (line.owner == AuctionRules::LineOwner::Path && CutRunCasts(botAI, bot, line.item))
            {
                runFell = true;
                return false;
            }
        }
        return false;
    };
    if (buysOf(0))
        return VisitTurn{VisitNext::Await};
    if (runFell)
        return BuyNext(botAI, bot, auctioneer, houseId);

    if (!visit.gearBuilt)
    {
        BuildGearLines(botAI, bot, *index, houseId);
        if (!botAI->bankMail.strengthTrip.on)
            BuildGreenLine(botAI, bot, *index, houseId, lines);
    }
    for (AuctionRules::BuyLine const& line : visit.gearLines)
        if (DecideLine(botAI, bot, auctioneer, houseId, *index, at, line))
            return VisitTurn{VisitNext::Await};

    if (!visit.resaleBuilt)
        BuildResaleLines(botAI, *index, houseId, at, lines);
    for (AuctionRules::BuyLine const& line : visit.resaleLines)
        if (DecideLine(botAI, bot, auctioneer, houseId, *index, at, line))
            return VisitTurn{VisitNext::Await};

    // With the gold the lines before left: the glyphs (economy EC62c), then the buffs and coatings (EC59b, EC.26)
    if (buysOf(1) || buysOf(2))
        return VisitTurn{VisitNext::Await};

    if (!visit.saleBuilt)
        BuildSaleOrders(botAI, bot, *index, houseId, lines, false);
    for (SaleInputs::Order& order : botAI->bankMail.saleRun.orders)
        for (SaleInputs::OrderInput const& input : order.inputs)
        {
            // An input that falls short bounds the casts, so the ones after it are bought for those alone
            if (uint32 const units = SaleInputs::UnitsLeft(input, order.casts))
                if (DecideLine(botAI, bot, auctioneer, houseId, *index, at,
                               AuctionRules::LineOf(AuctionRules::LineOwner::SaleInput, input.item, units,
                                                    input.limitEach, -1.0, 1.0f, 0)))
                    return VisitTurn{VisitNext::Await};
            order.casts = SaleInputs::CastsOf(order, input);
        }
    // Last, so the bot's own wants come first
    if (BuyGift(bot, visit, auctioneer, houseId, *index))
        return VisitTurn{VisitNext::Await};
    // One gift is open at a time, and the mount comes first
    if (std::shared_ptr<UpkeepNeeds::VisitNeeds const> const needs = NeedsNow(botAI))
        Guilds::TellMountGold(bot, needs->needs);
    AskForGift(bot, visit, *index, houseId, lines);
    Guilds::LookForPersonGifts(bot, *index, houseId, AuctionRules::Spendable(bot->GetMoney(), visit.kept, 0));
    return VisitTurn{VisitNext::End, VisitEnd::Done};
}

// Bag reads: the bot's own map thread inside its AI update. Each stock stack is asked for once: a hold writes its
// row and the next stack is asked; a listing queues the core's sell packet and waits for its answer
VisitTurn ListNext(PlayerbotAI* botAI, Player* bot)
{
    AuctionVisitData& visit = botAI->bankMail.auctionData;
    Creature const* auctioneer = bot->GetMap()->GetCreature(botAI->bankMail.visit.object);
    AuctionHouseEntry const* house =
        auctioneer ? AuctionHouseMgr::GetAuctionHouseEntryFromFactionTemplate(auctioneer->GetFaction()) : nullptr;
    if (!house)
        return VisitTurn{VisitNext::End, VisitEnd::NoSpot};
    // The bags may have changed since the trip was planned (or no trip planned it: the GM command); once per visit
    if (visit.tried.empty() && !visit.buying)
    {
        ReadCarriedKeeps(botAI);
        if (std::shared_ptr<AuctionIndex::Snapshot const> const index = AuctionIndex::Current())
            BuildSaleOrders(botAI, bot, *index, static_cast<uint8>(house->houseId),
                            BuyListHere(botAI, bot, *index, static_cast<uint8>(house->houseId)), true);
    }

    while (Item* item = NextStock(botAI, bot, visit.tried))
    {
        // A carried stack a holder keeps in its bank (AH11f): a hold of this stack alone with no unsold step (the
        // market simulation's Bank), marked for the next bank stop; a stack partly listed goes on in lots
        if (visit.lotStack != item->GetGUID().GetCounter() && AuctionMemory::HolderKeeps(botAI, item, false))
        {
            visit.tried.push_back(item->GetGUID().GetCounter());
            ++visit.held;
            AuctionMemory::MarkToBank(botAI, item);
            WriteRow(bot, AuctionWords::Choice::Hold, AuctionWords::Reason::Bank, 0, 0, 0, item->GetEntry());
            continue;
        }
        // A stack goes in lots of the bot's size for the item (AH.32 idea 9), one a turn, the last the rest; it stays
        // untried until its last lot is asked
        uint32 const listable = ListUnits(botAI, item, visit.tried);
        uint32 const stack = item->GetGUID().GetCounter();
        if (visit.lotStack != stack)
        {
            visit.lotStack = stack;
            visit.lotUnits = AuctionRules::LotUnits(AuctionSeller::DrawIdOf(bot), item->GetEntry(), listable);
        }
        // A glyph goes one a lot, whatever the bot's lot size (economy EC62c)
        uint32 const lot = item->GetTemplate()->Class == ITEM_CLASS_GLYPH ? GlyphRules::LOT_UNITS : visit.lotUnits;
        uint32 const units = std::min(lot, listable);
        if (units >= listable)
            visit.tried.push_back(stack);
        bool relist = false;
        AuctionAskNotes notes;
        AuctionRules::AskResult const ask =
            AskFor(botAI, item, units, static_cast<uint8>(house->houseId), relist, notes);
        bool const lists = units && ask.kind == AuctionRules::AskResult::Kind::List;
        uint32 const minutes = ask.hours * MINUTES_PER_HOUR;
        uint32 const deposit = lists ? AuctionHouseMgr::GetAuctionDeposit(house, minutes * MINUTE, item, units) : 0;
        if (!lists || !bot->HasEnoughMoney(deposit))
        {
            ++visit.held;
            ++visit.heldInBags;
            // A reserved stack was never offered (consolidation 4 CN20g): no unsold step, and its sister stacks are
            // still looked at (it is tried already)
            if (listable)
            {
                MarkEntryTried(bot, item->GetEntry(), visit.tried);
                AuctionMemory::Held(bot->GetGUID().GetCounter(), item->GetEntry());
            }
            AuctionWords::Reason const reason = lists ? AuctionWords::Reason::Budget : ask.reason;
            WriteRow(bot, AuctionWords::Choice::Hold, reason, ask.ask, ask.floor, deposit, item->GetEntry(), 0,
                     notes.disenchant);
            WriteChanceRow(bot, reason, Permille(ask.p), ask.hours, notes, item->GetEntry());
            continue;
        }

        // QueuePacket takes ownership; the world thread runs the handler when it drains the bot's session
        WorldPacket* packet = new WorldPacket(CMSG_AUCTION_SELL_ITEM, SELL_PACKET_BYTES);
        // Clamped as the buy side: an ask above the core's money cap is refused, never sold at a truncated price. The
        // count lists those units: the core lists a clone of them and keeps the rest of the stack (WA7b)
        *packet << auctioneer->GetGUID() << uint32(1) << item->GetGUID() << units << Clamped(ask.startBid)
                << Clamped(ask.ask) << minutes;
        visit.listingsBefore = AuctionMemory::TakenOf(bot->GetGUID().GetCounter()).listings;
        bot->GetSession()->QueuePacket(packet);
        if (botAI->testConstraints)
            ProbeQueued(bot, item);
        visit.awaiting = item->GetGUID().GetCounter();
        visit.awaitingEntry = item->GetEntry();
        visit.ask = Clamped(ask.ask);
        visit.floor = Clamped(ask.floor);
        visit.chance = Permille(ask.p);
        visit.hours = ask.hours;
        visit.relist = relist;
        visit.notes = notes;
        visit.way = static_cast<uint8>(ask.way);
        visit.startBid = Clamped(ask.startBid);
        visit.belief = Clamped(ask.belief);
        visit.stateHours = AuctionRules::StateHours(ask.state);
        visit.moneyBefore = bot->GetMoney();
        visit.stepTick = GameTick();
        return VisitTurn{VisitNext::Await};
    }
    return BuyNext(botAI, bot, auctioneer, static_cast<uint8>(house->houseId));
}

// AuctionVisit: src the end word; id = posted | held << 10 | refused << 20 | min(purchases, 3) << 30 (buyouts and
// bids the core took, WA4b); amount = the deposits paid
bool WriteAuctionEnd(PlayerbotAI* botAI, Player* bot, VisitState const& state, VisitEnd end)
{
    AuctionVisitData& visit = botAI->bankMail.auctionData;
    char const* how = VisitEndWord(VisitKind::Auction, end);
    uint32 const purchases = std::min(visit.bought + visit.bids, BUY_COUNT_MAX);
    EventLog::Emit(
        bot, EventLog::EventType::AuctionVisit, how,
        WorldLogFormat::PackVisitCounts(visit.posted, visit.held, visit.refused) | purchases << BUY_COUNT_SHIFT,
        visit.deposits);
    LOG_DEBUG("playerbots",
              "[Auction] {} auctioneer visit {}: {} listed, {} held, {} refused, {} copper deposits, {} bought, {} "
              "bids, {} copper spent, {} s",
              bot->GetName(), how, visit.posted, visit.held, visit.refused, visit.deposits, visit.bought, visit.bids,
              visit.spent, getMSTimeDiff(state.startedMs, getMSTime()) / IN_MILLISECONDS);
    if (botAI->testConstraints)
        ProbeEnd(bot, state, how);
    // Before its buy step the visit does not know what the bot's needs keep
    if (visit.buying)
        Guilds::TellSpareGold(bot, AuctionRules::Spendable(bot->GetMoney(), visit.kept, 0));
    // PW12: a visit that ran to its end leaves the stock it did not spend out of the auction offer until the bags, the
    // purse, the buy list or the level change. A test's filtered visit looked at some lines only
    if (end == VisitEnd::Done)
        botAI->bankMail.unspent.auction =
            AuctionLeft(bot->GetLevel(), visit.heldInBags > 0, !visit.posted && !purchases && visit.only.empty());
    SaleInputs::EndVisit(botAI->bankMail.saleRun);
    visit = AuctionVisitData{};
    return false;
}

constexpr VisitKindRow AUCTION_VISIT{.startWord = "auction",
                                     .searchYards = AUCTIONEER_SEARCH_YARDS,
                                     .missing = VisitEnd::NoSpot,
                                     .limitSeconds = &LimitSeconds,
                                     .find = &FindAuctioneer,
                                     .resolve = &ResolveAuctioneer,
                                     .reach = &AuctioneerInReach,
                                     .approach = nullptr,
                                     .awaited = &AwaitListing,
                                     .act = &ListNext,
                                     .end = &WriteAuctionEnd};
}  // namespace

std::optional<AuctioneerSpot> AuctioneerSpotNear(Player* bot, uint32 mapId, float x, float y, float z, float yards)
{
    std::shared_ptr<Planner::PlannerIndexes const> const indexes =
        Planner::IndexesReady() ? Planner::Indexes() : nullptr;
    if (!bot || !indexes)
        return std::nullopt;

    for (Planner::Nearby const& candidate :
         indexes->Nearest(Planner::ServiceKind::Auctioneer, mapId, x, y, z, AUCTIONEER_CANDIDATES, yards))
    {
        Planner::Service const& service = indexes->services[candidate.index];
        if (Planner::Usable(bot, service.factionTemplate, service.zoneId))
            return AuctioneerSpot{service.mapId, service.x,     service.y,
                                  service.z,     service.entry, bot->GetExactDist(service.x, service.y, service.z)};
    }
    return std::nullopt;
}

VisitKindRow const& AuctionVisitRow() { return AUCTION_VISIT; }

bool BeginAuctionVisit(PlayerbotAI* botAI, AuctioneerSpot const& spot)
{
    if (!BeginVisit(botAI, VisitKind::Auction, &spot))
        return false;
    botAI->bankMail.auctionData = AuctionVisitData{};
    return true;
}

void ArmAuctionGrow(Player* bot, uint32 entry, uint32 units)
{
    std::lock_guard<std::mutex> const guard(probeLock);
    probes[bot->GetGUID().GetCounter()] = GrowProbe{entry, units};
}

bool HandleAuctionVisitCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::string name;
    in >> name;
    std::vector<uint32> only;
    bool anyDistance = false;
    for (std::string word; in >> word;)
    {
        if (word == "far")
            anyDistance = true;
        else if (uint32 const entry = static_cast<uint32>(std::strtoul(word.c_str(), nullptr, 10)))
            only.push_back(entry);
    }
    if (name.empty())
    {
        handler->SendErrorMessage("Usage: playerbots auction visit <bot name> [<item> ...] [far]");
        return false;
    }
    std::string const asked = name;
    Player* bot = normalizePlayerName(name) ? ObjectAccessor::FindPlayerByName(name) : nullptr;
    PlayerbotAI* botAI = bot && bot->IsInWorld() ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!botAI)
    {
        handler->SendErrorMessage("AUCTION visit: no bot {} online", asked);
        return false;
    }

    // As the mail and bank visit commands: persistent bots only, one visit at a time
    char const* refusal = nullptr;
    if (!BotKind::KeepsPossessions(bot))
        refusal = "the bot does not keep its possessions (not a persistent bot)";
    else if (!bot->IsAlive())
        refusal = "the bot is dead";
    else if (!botAI->HasStrategy("new rpg", BOT_STATE_NON_COMBAT))
        refusal = "the bot has no new rpg strategy";
    else
        refusal = VisitStartRefusal(botAI->bankMail, VisitKind::Auction);
    // World thread, between the map updates. A test command (WB.12): the bot stands near an auctioneer; the search
    // looks twice the reach out, so a near miss is named too_far
    std::optional<AuctioneerSpot> const spot =
        refusal ? std::nullopt
                : AuctioneerSpotNear(bot, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                                     bot->GetPositionZ(), 2.0f * VISIT_COMMAND_REACH_YARDS);
    if (!refusal && !spot)
        refusal = "no auctioneer serving the bot near it";
    if (spot && !anyDistance && !WithinVisitReach(spot->distance))
    {
        handler->SendErrorMessage(
            "AUCTION visit {}: refused, {} (the nearest auctioneer is {:.0f} yd away, reach {:.0f} yd)", bot->GetName(),
            VISIT_TOO_FAR, spot->distance, VISIT_COMMAND_REACH_YARDS);
        return false;
    }
    if (!spot || !BeginAuctionVisit(botAI, *spot))
    {
        handler->SendErrorMessage("AUCTION visit {}: refused, {}", bot->GetName(), refusal ? refusal : "no visit");
        return false;
    }
    botAI->bankMail.auctionData.only = std::move(only);

    handler->PSendSysMessage("AUCTION visit {}: started at ({:.0f}, {:.0f}) on map {}, {:.0f} yd away", bot->GetName(),
                             spot->x, spot->y, spot->mapId, spot->distance);
    return true;
}
uint32 AwayWorth(PlayerbotAI* botAI, ItemTemplate const* proto, uint32 units, uint32 vendorPayout, uint32 extraSteps,
                 AuctionRules::Fees const& fees, AuctionRules::Table const* reference,
                 AuctionIndex::Snapshot const* index)
{
    LiveAsk live = LiveAskOf(botAI, proto, units, vendorPayout, fees, 0, reference, index, false);
    live.in.expiredSteps = live.steps.priced + extraSteps;
    return AuctionRules::StockWorthWithin(live.in, live.seller, live.steps.all + extraSteps, live.config);
}
}  // namespace BankMail
