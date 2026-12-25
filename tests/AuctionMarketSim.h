/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AUCTIONMARKETSIM_H
#define _PLAYERBOT_AUCTIONMARKETSIM_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <queue>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AuctionBuyList.h"
#include "AuctionConfig.h"
#include "AuctionImperfect.h"
#include "AuctionIndexRules.h"
#include "AuctionMemory.h"
#include "AuctionPricing.h"
#include "AuctionSeller.h"
#include "GearWorthRules.h"
#include "GoalModel.h"
#include "ItemWorthRules.h"
#include "PlannerSnapshot.h"
#include "SaleInputRules.h"

// The auction market simulation (auction house round 2 AH2, PLAN 3.2, AH.3): model bots trade through the real pure
// headers in rounds of the house's publish interval. Every ask, floor, chance, ceiling and choice is a call into
// src/Ai/World/Rpg (R4); this file adds bots, a clock, the server glue the headers do not hold (each part cites the
// server lines it mirrors), the core's bid handler and settlement, the invariants and the tallies. Its inputs (the
// market) come from a preset: the goods, the bag ladder, per band the visits, the lots that come by and the income,
// and the bots with their purse, reserve, bags and lines. tests/auction-market-selftest.cpp holds the presets, the
// seeded search, the negative controls and the print. What it cannot show: anything the game engine decides (the
// visit, walks, mail, equipping a bag) and how often bots reach an auctioneer; the scenarios show the first, the
// nights the second.
namespace MarketSim
{
constexpr std::int64_t HOUR_SECONDS = 3600;
constexpr std::uint32_t UNKNOWN_CLASS = 255;
constexpr std::size_t OWNER_COUNT = AuctionRules::LINE_OWNER_WORDS.size();
constexpr std::size_t LISTING_STATE_COUNT = 4;  // AuctionRules::ListingState
constexpr std::array<std::string_view, LISTING_STATE_COUNT> LISTING_STATE_WORDS = {"none", "scarce", "plenty", "slow"};

// An item the market knows: its template's class, quality and sell price and its reference value
struct Goods
{
    std::uint32_t item{0};
    std::uint32_t classId{UNKNOWN_CLASS};
    std::uint32_t quality{0};
    std::uint32_t sellPrice{0};  // per unit
    std::uint64_t reference{0};  // per unit, ItemReference::copper; 0 none
    std::uint32_t requiredLevel{0};
    std::uint32_t itemLevel{0};
    std::uint32_t inventoryType{0};
};

// A bag of the ladder (PlannerUpkeep.cpp BagCandidates): its slots, the template's buy price and whether a spawned
// vendor stocks it (AuctionRules::ItemInput::vendorStocked)
struct BagRung
{
    std::uint32_t item{0};
    std::uint32_t slots{0};
    std::uint32_t buyCopper{0};
    bool stocked{false};
};

// One way a lot comes by: the item, the units of the lot and its share of the band's lots
struct Arrival
{
    std::uint32_t item{0};
    std::uint32_t units{1};
    double weight{1.0};
};

// Who a bot is to the tallies. The assumed buyers (AH.27) are tags on ordinary bots with lines of an existing owner,
// not owners of their own
enum class BuyerType : std::uint8_t
{
    Plain,       // its band's lots and lines
    Sponsor,     // a high band's bot with lines for a low band's goods
    Profession,  // a flush bot with a bought profession's path lines
    Resale,      // buys under the expected price less the cut, the deposit and a margin and lists the lot again
    Scripted     // a scripted player: buys a shelf empty at a set time and lists it again
};
constexpr std::size_t BUYER_TYPE_COUNT = 5;
constexpr std::array<std::string_view, BUYER_TYPE_COUNT> BUYER_TYPE_WORDS = {"plain", "sponsor", "bought-profession",
                                                                             "resale", "scripted"};

// The inputs of a level band
struct Band
{
    WorldTravel::SlotBand slots;  // the slot band the bag worth reads
    double visitsPerHour{0.0};    // auctioneer visits per bot hour
    double lotsPerHour{0.0};      // lots a bot comes by per hour
    std::vector<Arrival> mix;
    double incomePerHour{0.0};  // copper in from outside the market per bot hour
    double spendPerHour{0.0};   // copper out per bot hour, at most the purse
};

// A lot a bot carries: the item and its units
struct Lot
{
    std::uint32_t item{0};
    std::uint32_t units{0};
    std::uint32_t listed{0};      // times its holder listed it; each listing after the first pays a deposit again
    std::uint64_t costToMake{0};  // per unit: what its maker's materials cost (AH.17; AH.32: no cast term); 0 none
    bool forSkill{false};         // made for a skill point, not for sale: its cost is a belief alone (AsMade)
};

// Demand that renews (an input): the bot keeps the line's units on hand and uses unitsPerHour of model time of what it
// bought; its line wants what it lacks of them
struct Renewal
{
    AuctionRules::BuyLine line;
    double unitsPerHour{0.0};
};

// What a bot wants of use items at a visit (economy EC59a): its lines by the published snapshot and what it holds, and
// what it uses up of them. A line paid late (buffs and coatings) is funded after bags, path materials and gear and
// before the inputs a crafter buys to make for sale (EC.26); the others first, as any use line
struct UseWant
{
    AuctionRules::BuyLine line;
    bool late{false};
};

struct UseRate
{
    std::vector<std::uint32_t> items;  // the items of one slot: a use takes one of them
    double unitsPerHour{0.0};
};

class UseSource
{
public:
    virtual ~UseSource() = default;
    virtual std::vector<UseWant> Wants(std::uint32_t kind, AuctionIndex::Snapshot const& snapshot,
                                       std::function<std::uint32_t(std::uint32_t)> const& held,
                                       AuctionRules::CopperWeight weight, float earn) const = 0;  // earn: EarnOf
    virtual std::vector<UseRate> const& Rates(std::uint32_t kind) const = 0;
    virtual bool Late(std::uint32_t kind, std::uint32_t item) const = 0;
};

// Economy 2 ED2a: a worn piece of a wearer of enchantments: its slot, the model hour it was put on (under 0: before the
// run) and the enchant it carries
struct WornPiece
{
    std::uint8_t slot{0};
    double since{0.0};
    std::uint32_t enchant{0};
    float score{0.0f};
};

// What a wearer's scroll read needs of the bot at a visit
struct Wearer
{
    std::vector<WornPiece> const& worn;
    double hours{0.0};           // the model hour
    std::uint64_t spendable{0};  // copper
    AuctionRules::CopperWeight weight;
    std::uint64_t guid{0};
    std::uint8_t houseId{0};
    std::int64_t now{0};
    bool forgetsPresent{false};  // Fault::PresentIgnored
    std::uint32_t level{0};
    float earn{0.0f};  // copper a minute (EarnOf)
};

// A visit's scroll line and what decides its price, for the tallies: the time worth and the share written apart from
// the rule
struct ScrollWant
{
    AuctionRules::BuyLine line;
    std::uint32_t timeWorth{0};
    double share{0.0};    // copper: the share of the spendable gold for this gain
    bool byShare{false};  // the share decides the line's price
    std::uint32_t worth{0};
};

struct PutOn
{
    std::size_t piece{0};
    std::uint32_t enchant{0};
    float score{0.0f};
};

// The wearers' rules (tests/AuctionMarketEnchant.h): outgrown pieces are replaced by bare ones, a visit's scroll line,
// and the piece a scroll received goes on (none: it is stock)
class WearSource
{
public:
    virtual ~WearSource() = default;
    virtual void Renew(std::vector<WornPiece>& worn, double hours, std::uint32_t level) const = 0;
    virtual std::optional<ScrollWant> Want(AuctionIndex::Snapshot const& snapshot, Wearer const& wearer) const = 0;
    virtual std::optional<PutOn> PieceFor(AuctionIndex::Snapshot const& snapshot, std::uint32_t scroll,
                                          Wearer const& wearer) const = 0;
};

// Economy 2 ED2b: a slot of gear: the item that fits it, the item level of what is worn and the model hour it was put
// on (under 0: before the run)
struct GearSlot
{
    std::uint32_t item{0};
    std::uint32_t itemLevel{0};
    double since{0.0};
};

struct PieceBuyer
{
    std::vector<GearSlot> const& gear;
    double hours{0.0};  // the model hour
    std::uint32_t level{0};
    float earn{0.0f};            // copper a minute (EarnOf)
    std::uint64_t spendable{0};  // copper
    AuctionRules::CopperWeight weight;
    std::uint32_t freeSlots{0};
    std::uint32_t smallestBag{0};
};

// The buyers of gear and bags (tests/AuctionMarketJoint.h): a visit's lines for listed gear and its asks for a bag or a
// piece nobody lists, and the slot a piece received goes on
class PieceSource
{
public:
    virtual ~PieceSource() = default;
    virtual std::vector<AuctionRules::BuyLine> Lines(AuctionIndex::Snapshot const& snapshot,
                                                     PieceBuyer const& buyer) const = 0;
    virtual std::optional<std::size_t> SlotFor(std::uint32_t item, PieceBuyer const& buyer) const = 0;
    virtual std::uint32_t LevelOf(std::uint32_t item) const = 0;  // its item level
};

class CraftSource;

struct BotSetup
{
    BuyerType type{BuyerType::Plain};
    std::uint8_t band{0};
    std::uint64_t money{0};
    std::uint64_t reserve{0};  // what the market leaves in the purse (AuctionVisit.cpp MarketKeptNow)
    std::uint32_t freeSlots{0};
    std::uint32_t smallestBag{0};              // slots of the smallest equipped bag; 0 an empty bag slot
    std::vector<AuctionRules::BuyLine> lines;  // lines of any owner (use, path, gear); bag lines come at each visit
    std::vector<Lot> stock;                    // lots carried at the start
    std::vector<AuctionRules::BuyLine> laterLines;  // lines the bot takes up at its first visit from laterFromHours on
    double laterFromHours{0.0};
    std::uint32_t pathSlot{0};                        // the band's path the bot follows (PathSource)
    std::vector<Renewal> renewals;                    // taken up at each visit
    std::map<std::uint32_t, std::uint32_t> reagents;  // held for sale crafts (`crafts`), by item
    double greed{0.0};  // the trait in [-1, 1] the belief draw weighs (AuctionRules::EstimateDraw)
    // The traits in [-1, 1] the imperfect actors read beside greed (AH.32); thoroughness and thrift the money sense
    double patience{0.0};
    double thrift{0.0};
    double thoroughness{0.0};
    bool buysInputs{false};  // economy EC40a: buys its sale crafts' inputs at its visits (CraftSource::Inputs)
    std::optional<std::uint32_t> useKind{};  // economy EC59a: whose use items it wants (Market::uses); none: no wants
    std::shared_ptr<CraftSource> crafts{};   // what it crafts for sale and the inputs it buys; empty: nothing
    // Economy 2 ED2a: a town run takes lot after lot of a path material (AuctionRules::ReopensAfterBuyout) and a sale
    // order's input lot after lot (AuctionVisit.cpp, SaleInputs::UnitsLeft); without it one lot a line and visit
    bool townRun{false};
    std::vector<WornPiece> worn{};  // economy 2 ED2a: the pieces it buys scrolls for (Market::wears); empty: no wearer
    std::uint32_t group{0};         // the bots whose gold Result::groupGold sums
    double lootShare{1.0};          // of its band's lots an hour, those this bot comes by
    // Economy 2 ED2b
    double salesStandFor{1.0};  // what a sale adds to the income record, for sales of goods that are not modelled
    std::shared_ptr<Band const> living{};  // its own visits, lots and gold; empty: its band's
    std::uint32_t level{0};                // a wearer's
    bool wearsPieces{false};               // it buys gear and bags by Market::pieces; a bag lasts the band's horizon
    std::vector<GearSlot> gear{};
    double bagSince{0.0};  // the model hour its smallest bag was put on
};

// A timed change of the market (an input, not a rule). A flood puts lotsPerBot lots of the item into the bags of every
// plain bot of the band, as lots that come by. A shelf buy has the scripted bot buy out every standing auction of the
// item that is not its own (at the first round from atHours on with such an auction) and list each lot again at
// relistFactor times the price it paid, never under its floor
struct Shock
{
    enum class Kind : std::uint8_t
    {
        Flood,
        ShelfBuy
    };
    Kind kind{Kind::Flood};
    double atHours{0.0};
    std::uint32_t item{0};
    std::uint8_t band{0};
    std::uint32_t units{1};
    std::uint32_t lotsPerBot{1};
    std::uint32_t bot{0};
    double relistFactor{1.0};
    double forHours{0.0};  // a shelf buy: bought empty again at every round over this span; 0 once
};

// The bots' skill paths (PlannerUpkeep.cpp:1051-1065): Weigh is called with the published snapshot at the start and
// at every model hour (the server keeps a computed path and reweighs it later); Lines are the path's buy lines at a
// visit, AuctionRules::PathLines over the materials with the units the bot holds now
class PathSource
{
public:
    virtual ~PathSource() = default;
    virtual void Weigh(AuctionIndex::Snapshot const& snapshot) = 0;
    virtual std::vector<AuctionRules::BuyLine> Lines(std::uint8_t band, std::uint32_t slot,
                                                     std::function<std::uint32_t(std::uint32_t)> const& held) const = 0;
};

// A crafter's sale crafts (AH21: profession coverage's SkillPath::Weigher::SaleCrafts): at each visit of a bot that
// holds reagents, the source answers from the published snapshot what they make and takes the reagents it uses from
// the bot's spare units
struct Made
{
    std::uint32_t item{0};
    std::uint32_t units{0};
    std::uint64_t costToMake{0};  // per unit, the craft's materials (SkillPath::Craft::copperEach); 0 none
    std::uint32_t lot{0};         // the units of a listed lot, the item's stack (economy EC19); 0: the whole
    bool forSkill{false};         // a cast of the skill path; item 0: an enchant on the crafter's own gear, no lot
};

// Economy EC40a: what a crafter that buys its sale crafts' inputs has of each item, by item: its lots in the house, the
// units it carries unlisted and its held reagents
struct CrafterOwn
{
    std::map<std::uint32_t, std::uint32_t> standing;
    std::map<std::uint32_t, std::uint32_t> stock;
    std::map<std::uint32_t, std::uint32_t> const* reagents{nullptr};
    // EC47: the crafter's unsold steps on an item, all of them (AuctionRules::StepsOf); none: no memory
    std::function<std::uint32_t(std::uint32_t)> stepsOf;
};

// An input line (its owner SaleInput, as the server's: it keeps its ceiling, waits for no bid and leaves no ask when it
// skips) and the product it is bought for
struct InputLine
{
    AuctionRules::BuyLine line;
    std::uint32_t product{0};
};

struct InputPlan
{
    std::vector<InputLine> lines;
    std::vector<std::pair<std::uint32_t, SaleInputs::Reason>> decisions;  // one per product weighed
    std::vector<std::uint32_t> unoffered;  // the inputs a NoOffer decision read on offer nowhere, one per decision
    std::uint64_t committed{0};            // copper of the share the lines may take
};

// Economy 2 ED2a: a crafter on its skill path at the start of a visit: what it has, its purse and copper weight
struct PathTurn
{
    CrafterOwn own;
    std::uint64_t money{0};
    std::uint64_t reserve{0};
    AuctionRules::CopperWeight weight;
};

// What it did before the auctioneer: the copper paid outside the market (trainers, vendors) and what vendors sold it
struct PathErrand
{
    std::uint64_t paid{0};
    std::vector<Lot> bought;
};

class CraftSource
{
public:
    virtual ~CraftSource() = default;
    // Economy 2 ED2a: a source with a state of its own (a skill path): the bot's copy; none: the shared one serves
    virtual std::shared_ptr<CraftSource> For(std::uint64_t /*drawId*/) const { return nullptr; }
    virtual PathErrand Begin(AuctionIndex::Snapshot const& /*snapshot*/, PathTurn const& /*turn*/) { return {}; }
    virtual std::vector<AuctionRules::BuyLine> PathLines(AuctionIndex::Snapshot const& /*snapshot*/) const
    {
        return {};
    }
    // Whether a unit that comes by is broken down instead of sold, and the units its path keeps of a yield
    virtual bool BreaksLoot(AuctionIndex::Snapshot const& /*snapshot*/, std::uint32_t /*item*/) const { return false; }
    virtual std::uint32_t Keeps(std::uint32_t /*item*/) const { return 0; }
    virtual std::uint32_t Skill() const { return 0; }
    virtual std::vector<Made> Casts(AuctionIndex::Snapshot const& snapshot,
                                    std::map<std::uint32_t, std::uint32_t>& spare) = 0;
    // The inputs a crafter buys at a visit (SaleInputs::Decide); none from a source that buys none
    virtual InputPlan Inputs(AuctionIndex::Snapshot const& /*snapshot*/, CrafterOwn const& /*own*/,
                             std::uint64_t /*spendable*/) const
    {
        return {};
    }
    // Economy 2 ED2a: what one of a held item gives broken down (its expected units by item); empty: it stays whole
    virtual std::vector<std::pair<std::uint32_t, double>> Breaks(std::uint32_t /*item*/) const { return {}; }
    // The units of an item listed in one lot; 0 the whole
    virtual std::uint32_t LotOf(std::uint32_t /*item*/) const { return 0; }
};

// An auction standing in the house at the start (a race's lots): its seller, the lot and its buyout; listed with no
// deposit for its hours
struct Planted
{
    std::uint32_t seller{0};  // the bot's index
    Lot lot;
    std::uint32_t buyout{0};
    std::uint32_t hours{12};
};

// What the asks no offer answers do to every seller's belief (economy EC53, DECISIONS ED.2)
enum class AskRule : std::uint8_t
{
    Off,        // the server
    On,         // as built (AskInput::askedEach): the belief never lies under their median limit
    Stepped,    // an unsold listing lowers that limit too, by the belief's own step
    EmptyShelf  // they count only while no lot of the item stands
};

struct Market
{
    std::vector<Goods> goods;
    std::vector<BagRung> ladder;
    std::array<Band, WorldTravel::LEVEL_BAND_COUNT> bands;
    std::vector<BotSetup> bots;
    std::vector<Planted> planted;
    std::shared_ptr<PathSource> paths;  // empty: no path lines
    AuctionConfig config;
    AuctionRules::Fees fees;  // the shared house's: 5 and 5 % at rates 1
    std::uint8_t houseId{AuctionRules::HOUSE_NEUTRAL};
    double hours{1.0};
    std::uint32_t seed{1};
    std::vector<Shock> shocks;
    double demandAnchor{1.0};           // the reference value demand reads, a share of the goods' (AH29b's arms)
    std::shared_ptr<WearSource> wears;  // empty: no scroll is wanted (economy 2 ED2a)
    // What a unit's disenchant materials bring at auction, the seller's floor (ItemUsageValue::DisenchantSaleWorthEach,
    // AuctionRules::WithDisenchant); empty: none
    std::function<std::uint64_t(AuctionIndex::Snapshot const&, std::uint32_t)> disenchantEach;
    std::shared_ptr<UseSource> uses;  // empty: no use wants (economy EC59a)
    AskRule asks{AskRule::Off};
    bool lastListing{true};  // EC52: a lot made for sale has one listing at its cost past the relist limit
    bool measuresRates{
        false};  // a bot's minute is worth what it earned (CurrentRates over its own income), not the band's
    std::shared_ptr<PieceSource> pieces;  // empty: no bot wants gear or asks for a bag
    // The reference value sellers read by item, a share of the goods' (AH14b's cold starts); an item absent reads 1
    std::map<std::uint32_t, double> sellerReference;
    // AH28's trace: every lot decision of model hour traceHour, line by line; empty: none
    std::function<void(std::string const&)> trace;
    std::int64_t traceHour{0};
};

// A broken model for a negative control: the fault sits in the glue, never in a rule
enum class Fault : std::uint8_t
{
    None,
    CutNotPaid,          // a sale pays the seller the price and the deposit without taking the cut
    CeilingIgnored,      // the buy step hands the rule the line without its ceiling
    ExpirySkipped,       // the settlement leaves an unsold auction standing past its end
    KeptIgnored,         // the buy step's purse ignores what the market keeps
    RefusedLineDropped,  // the buy step drops a line the core refused for the visit instead of trying its next offer
    SponsorShutOut,      // the buy step leaves the sponsors' lines unbought (a buyer type shut out)
    BankFillIgnored,     // a holder's rules read an empty bank, so the bank's filling holds nothing back
    ResaleDrawn,         // the buy step draws a resale line's price limit under demand as any other line's
    CheapestFirst,       // the buy step takes the cheapest buyout, not one drawn within the buyer's band (EC24)
    AskWithoutBuyer,     // an ask left unbought carries no buyer, so each skip of one buyer is another ask (EC47)
    ServedKept,          // a purchase leaves the buyer's ask in the record (EC47)
    BuffsFirst,          // buffs and coatings are funded with the other use items, before bags, path and gear (EC59a)
    InputsFirst,         // a crafter buys its sale crafts' inputs before what it wants itself (EC59a)
    AsksTopLimit,        // the asks raise a seller's belief to their highest limit, not their median (EC53)
    ServedAsksRaise,     // asks that offers answer go on raising it (EC53)
    ShareIgnored,        // a scroll's line loses its upper price, the share of the purse (economy 2 ED2a)
    PresentIgnored,      // a wearer's read forgets the enchant its piece carries (economy 2 ED2a)
    PartDropped,         // the carried part of a disenchant's yield is no unit made (economy 2 ED2a)
    AsksOverBelief       // every seller asks a fifth over its belief, so each sale lifts the next price (ED2b)
};

enum class Invariant : std::uint8_t
{
    Copper,   // purses, the house's escrow and deposits, the fees taken and the copper spent outside = the start,
              // the income and the vendors' payouts
    Items,    // bags, the house, what buyers hold, what vendors took and renewing needs used = the units that came by
    Ceiling,  // no purchase or bid above its line's ceiling
    Floor,    // no listing below its floor
    Ends,     // after a settlement every listing stands with its end in the future
    Kept      // no purchase leaves the purse below what the market keeps (AuctionVisit.cpp MarketKeptNow)
};
constexpr std::size_t INVARIANT_COUNT = 6;
constexpr std::array<std::string_view, INVARIANT_COUNT> INVARIANT_WORDS = {"copper", "items", "ceiling",
                                                                           "floor",  "ends",  "kept"};

// Why the core refused a buyout or a bid
enum class Refusal : std::uint8_t
{
    Vanished,  // the auction left the house since the snapshot
    Own,       // the bot's own auction
    Outbid,    // under the house's next bid now
    Money      // the purse lacks it
};
constexpr std::size_t REFUSAL_COUNT = 4;
constexpr std::array<std::string_view, REFUSAL_COUNT> REFUSAL_WORDS = {"vanished", "own", "outbid", "money"};

template <typename Enum>
constexpr std::size_t Slot(Enum value)
{
    return static_cast<std::size_t>(value);
}

// One kind's (item class's) events in one model hour; copper amounts in copper
struct KindTally
{
    std::uint64_t posts{0};
    std::uint64_t relists{0};
    std::uint64_t sales{0};
    std::uint64_t expiries{0};
    std::uint64_t standing{0};  // lots in the house at the hour's end
    std::uint64_t buyouts{0};
    std::uint64_t bids{0};
    std::uint64_t won{0};       // auctions that ended with a bidder (also counted in sales)
    std::uint64_t vendored{0};  // lots a vendor took
    std::uint64_t depositsPaid{0};
    std::uint64_t depositsLost{0};
    std::uint64_t cuts{0};
    std::uint64_t gold{0};  // the sales' prices
    std::array<std::uint64_t, AuctionWords::REASON_COUNT> holds{};
    std::array<std::array<std::uint64_t, AuctionWords::REASON_COUNT>, OWNER_COUNT> skips{};  // by line owner
    std::array<std::uint64_t, REFUSAL_COUNT> refused{};

    void Add(KindTally const& other)
    {
        posts += other.posts;
        relists += other.relists;
        sales += other.sales;
        expiries += other.expiries;
        standing += other.standing;
        buyouts += other.buyouts;
        bids += other.bids;
        won += other.won;
        vendored += other.vendored;
        depositsPaid += other.depositsPaid;
        depositsLost += other.depositsLost;
        cuts += other.cuts;
        gold += other.gold;
        for (std::size_t reason = 0; reason < holds.size(); ++reason)
        {
            holds[reason] += other.holds[reason];
            for (std::size_t owner = 0; owner < OWNER_COUNT; ++owner)
                skips[owner][reason] += other.skips[owner][reason];
        }
        for (std::size_t refusal = 0; refusal < REFUSAL_COUNT; ++refusal)
            refused[refusal] += other.refused[refusal];
    }
};

// One item's listings, sales and buy-list lines left unbought (all owners) over the run
struct ItemTally
{
    std::uint64_t listings{0};
    std::uint64_t sales{0};
    std::array<std::uint64_t, AuctionWords::REASON_COUNT> skips{};
    // By the buyer's level band: its sales, and its path lines' buyouts and bids the core took, those it refused and
    // the lines the buy rule skipped by reason
    std::array<std::uint64_t, WorldTravel::LEVEL_BAND_COUNT> bandSales{};
    std::array<std::uint64_t, WorldTravel::LEVEL_BAND_COUNT> pathPlaced{};
    std::array<std::uint64_t, WorldTravel::LEVEL_BAND_COUNT> pathRefused{};
    std::array<std::array<std::uint64_t, AuctionWords::REASON_COUNT>, WorldTravel::LEVEL_BAND_COUNT> pathSkips{};
    std::array<std::array<std::uint64_t, AuctionWords::REASON_COUNT>, WorldTravel::LEVEL_BAND_COUNT> bagSkips{};
    std::array<std::uint64_t, LISTING_STATE_COUNT> states{};  // listings by the state the ask read (AskResult::state)
    std::optional<AuctionRules::AskResult> first;             // the item's first listing's terms
    std::map<std::uint32_t, std::uint64_t> sizes;             // listings by the lot's units
    std::uint64_t lowestUnitAsk{std::numeric_limits<std::uint64_t>::max()};  // the lowest listing's buyout a unit
    std::vector<float> saleOverTypical;  // each sale's unit price over the item's typical price then, where it had one
    // Economy EC19: the asks its buyers left unbought (AuctionRules::IsUnmetAsk, the book's EC39 record), by quarter
    // of the run
    std::array<std::uint64_t, 4> asks{};
    std::uint64_t crafted{0};  // units the sale crafts made
    // Economy EC47: by buyer (its guid), whether its last word on the item was an ask left unbought (true) or a
    // purchase (false): the buyers that asked, and those whose ask the record should still hold
    std::map<std::uint64_t, bool> asked;
    std::uint64_t vendored{0};         // units a vendor took
    std::uint64_t raised{0};           // listings the asks raised over the seller's own ask (EC53)
    std::uint64_t crafterVendored{0};  // units the crafters that buy inputs took to a vendor (EC47)
    std::uint64_t disenchanted{0};     // units broken down (economy 2 ED2a)
    std::uint64_t come{0};             // units that came by
    // An input's decisions by its product (EC40a), and the decisions that found this item on offer nowhere
    std::array<std::uint64_t, SaleInputs::REASON_COUNT> inputReasons{};
    std::uint64_t unoffered{0};
    // Economy 2 ED2b: the wants that began with an ask left unbought, those still open at the end, and the hours all of
    // them waited for a purchase (an open one until the end)
    std::map<std::uint64_t, std::int64_t> askedSince;  // by buyer
    std::uint64_t waits{0};
    std::uint64_t unserved{0};
    double waited{0.0};
};

// One kind of the sale chance (class, quality and level band, AuctionIndex::KindOf) in one model hour
struct LevelKindTally
{
    std::uint64_t listings{0};
    std::uint64_t sales{0};
    std::uint64_t vendored{0};  // lots a vendor took
    std::uint64_t standing{0};  // lots in the house at the hour's end
};

// An item's typical price in a publication
struct PricePoint
{
    std::uint32_t unitPrice{0};
    AuctionIndex::PriceBasis basis{AuctionIndex::PriceBasis::None};
};

// An item's standing lots at an hour's end: how many, how many distinct unit buyouts, the lowest and the highest
struct AskSpread
{
    std::uint64_t lots{0};
    std::uint64_t distinct{0};
    std::uint32_t lowest{0};
    std::uint32_t highest{0};
    std::uint64_t atFloor{0};  // lots at their ask's floor: one undercut under them falls below it (Ask holds)
};

struct HourTally
{
    std::map<std::uint32_t, KindTally> kinds;            // by item class
    std::map<std::uint32_t, LevelKindTally> levelKinds;  // by AuctionIndex::KindKey::code
    std::map<std::uint32_t, PricePoint> prices;          // the market's priced items at the hour's end, by item
    std::map<std::uint32_t, AskSpread> asks;             // by item
    std::map<std::uint32_t, std::uint64_t> sales;        // by item
    std::uint64_t crafterGold{0};  // economy EC40a: the purses of the crafters that buy inputs, at the hour's end
    // Economy EC47: the inputs the crafters bought over the hour, the published asks left unbought at its end with the
    // buyers still asking then (their last word on the item an ask, ItemTally::asked) and the units and copper of the
    // sales over it, by item
    std::uint64_t inputPurchases{0};
    std::map<std::uint32_t, std::uint32_t> unmet;
    std::map<std::uint32_t, std::uint32_t> asking;
    std::map<std::uint32_t, std::uint64_t> saleUnits;
    std::map<std::uint32_t, std::uint64_t> saleCopper;
    // Economy EC53: the items whose asks count as open at the hour's end though as many units as they want stand, all
    // dearer than their median limit
    std::set<std::uint32_t> openBesideStock;
    // the units the crafters that buy inputs have of an item at the hour's end: their lots standing and carried
    std::map<std::uint32_t, std::uint32_t> own;
};

// A buyer type's purchases over the run: the sales it won, their units, and the units its lines wanted (held at the
// start, taken up later or renewed; bag lines not counted)
struct TypeTally
{
    std::uint64_t purchases{0};
    std::uint64_t unitsBought{0};
    std::uint64_t unitsWanted{0};
};

// Economy 2 ED2a: one scroll a wearer bought: the price, what its time worth alone would have paid (with the visit's
// draw), the share of its spendable gold at the visit and which of the two set the line's price
struct ScrollSale
{
    std::uint64_t price{0};
    std::uint64_t timePays{0};
    double share{0.0};
    std::uint64_t spendable{0};
    bool byShare{false};
};

struct GroupGold
{
    std::uint32_t bots{0};
    std::uint64_t start{0};
    std::uint64_t end{0};
    std::uint64_t earned{0};     // copper that counts as income: from outside, vendors and sales
    std::uint64_t sales{0};      // of it, sales after the cut
    std::uint64_t stockCost{0};  // at the end, what its unsold made goods and bought inputs cost
};

struct Result
{
    std::array<std::uint64_t, INVARIANT_COUNT> violations{};
    std::array<std::string, INVARIANT_COUNT> first;  // the first violation of each, for the report
    std::vector<HourTally> hours;
    std::map<std::uint32_t, std::uint64_t> houseLots;  // by item class, at the end
    std::uint64_t unitsStart{0};                       // carried at the start
    std::uint64_t lotsCome{0};
    std::uint64_t unitsCome{0};
    std::uint64_t unitsVendored{0};
    std::uint64_t injected{0};      // income from outside the market
    std::uint64_t spent{0};         // copper out of the market, what the purses held
    std::uint64_t vendorIncome{0};  // vendors' payouts for lots that were no stock
    std::uint64_t moneyStart{0};
    std::uint64_t moneyEnd{0};
    std::uint64_t visits{0};
    std::uint64_t rounds{0};
    std::uint64_t publishes{0};
    std::array<std::uint64_t, WorldTravel::LEVEL_BAND_COUNT> bandVisits{};
    std::array<std::uint64_t, WorldTravel::LEVEL_BAND_COUNT> bandListings{};  // by the seller's band
    std::array<std::uint64_t, WorldTravel::LEVEL_BAND_COUNT> bandBuys{};      // sales by the buyer's band
    std::map<std::uint32_t, ItemTally> items;                                 // by item, over the run
    // At the end, by KindKey::code: each standing lot's buyout over the vendor price (sell price x units), the
    // standing lots without a sell price, and the kind's record in the last publication
    std::map<std::uint32_t, std::vector<double>> endAsks;
    std::map<std::uint32_t, std::uint64_t> endUnpriced;
    std::map<std::uint32_t, AuctionIndex::Record> endRecords;
    std::uint64_t gearUnitsWanted{0};  // units of the gear lines the bots held or took up
    std::uint64_t gearUnitsLeft{0};    // units of them unbought at the end
    std::array<TypeTally, BUYER_TYPE_COUNT> types{};
    std::uint64_t secondDeposits{0};    // listings of a lot its holder had listed before
    std::uint64_t vendoredListed{0};    // lots a vendor took after their holder listed them
    std::uint64_t floodUnits{0};        // units the floods brought (also in unitsCome)
    std::uint64_t shelfLots{0};         // auctions the shelf buys bought out
    std::uint64_t shelfRelisted{0};     // of them, lots listed again at once
    std::uint64_t unitsUsed{0};         // units the renewing needs used up
    std::uint64_t vendoredRelisted{0};  // lots a vendor took after their holder listed them twice or more
    std::uint64_t overdueAtEnd{0};      // auctions standing at the end whose end the last settlement passed
    std::uint64_t longestListing{0};    // the longest listing's duration, model seconds
    std::uint64_t unitsCrafted{0};      // products the sale crafts made
    std::uint64_t reagentsUsed{0};      // reagent units the sale crafts used
    // The seller's stock (AH28b): the reactions to unsold listings by AuctionRules::UnsoldChoice, the lots holders
    // banked and took out, the most lots one bank held at once and the lots a full bank refused
    std::array<std::uint64_t, AuctionRules::UNSOLD_CHOICE_COUNT> unsold{};
    std::uint64_t banked{0};
    std::uint64_t unbanked{0};
    std::uint64_t bankMost{0};
    std::uint64_t bankRefused{0};
    // The buyer (AH29b): the buyouts and bids placed for lines that answer price and those of them over the visit's
    // price limit per unit; with the bidders the bids placed by AuctionRules::BidderKind
    std::uint64_t demandPaid{0};
    std::uint64_t demandOver{0};
    // The flipper under demand (AH.35): of the lines whose reference value lies under their ceiling, the resale lines
    // that kept their ceiling, those drawn under it and the other lines drawn under it; the use lines' buyouts and bids
    // placed and those of them over the worth (with the visit's draw)
    std::uint64_t resaleKept{0};
    std::uint64_t resaleDrawn{0};
    std::uint64_t otherDrawn{0};
    std::uint64_t usePaid{0};
    std::uint64_t useOverWorth{0};
    std::array<std::uint64_t, AuctionRules::BIDDER_KIND_COUNT> bidsByKind{};
    // Economy EC40a, the crafters that buy their sale crafts' inputs: the purchases, the input units received and the
    // copper paid; the purchases for a product without asks and the visits whose inputs took more than the share (both
    // none under the rule); the decisions per product by reason; their purses at the start and the end
    std::uint64_t inputPurchases{0};
    std::uint64_t inputUnits{0};
    std::uint64_t inputCopper{0};
    std::uint64_t inputsWithoutAsks{0};
    std::uint64_t inputsOverShare{0};
    std::array<std::uint64_t, SaleInputs::REASON_COUNT> inputReasons{};
    // The inputs read on offer nowhere, and of them those another seller's lot with a buyout stood for in the house at
    // the visit: listed before the snapshot's publication (the snapshot missed it: a fault of the sim) or since (the
    // snapshot's age, as on the server)
    std::uint64_t inputsUnoffered{0};
    std::uint64_t unofferedInSnapshotHouse{0};
    std::uint64_t unofferedListedSince{0};
    // Economy EC59a: purchases taken after one that comes later in the funding order (none under the rule)
    std::uint64_t outOfOrder{0};
    std::uint64_t crafterMoneyStart{0};
    std::uint64_t crafterMoneyEnd{0};
    // Economy EC53: of the listings the asks raised (ItemTally::raised), those over the asks' median limit and over the
    // floor that backs them (none under the rule); and what each band's purses gained over the run
    std::uint64_t raisedOverAsks{0};
    std::array<std::int64_t, WorldTravel::LEVEL_BAND_COUNT> bandGold{};
    // Economy 2 ED2a: the scrolls wearers bought; those put on, of them over a weaker enchant, over an equal or better
    // one and those bought over the larger of time and share (both none under the rule); the purses by
    // BotSetup::group
    std::vector<ScrollSale> scrollSales;
    std::uint64_t scrollsWorn{0};
    std::uint64_t weakerReplaced{0};
    std::uint64_t equalReplaced{0};
    std::uint64_t scrollsOverBound{0};
    std::map<std::uint32_t, GroupGold> groupGold;
    std::map<std::uint32_t, std::pair<std::uint64_t, std::uint64_t>> piecesOf;  // by bot: gear bought, its copper
    std::vector<std::map<std::uint32_t, double>> dayRates;  // by day, a group's median rate (Market::measuresRates)
    std::map<std::uint32_t, std::uint64_t> skillCasts;      // the path's casts by product, 0: an enchant on own gear
    std::vector<std::uint32_t> skills;                      // the path crafters' skills at the end

    bool Clean() const
    {
        return std::all_of(violations.begin(), violations.end(), [](std::uint64_t count) { return count == 0; });
    }

    // Each kind over the run; standing is summed over the hours' ends, the end's house is houseLots
    std::map<std::uint32_t, KindTally> ByKind() const
    {
        std::map<std::uint32_t, KindTally> kinds;
        for (HourTally const& hour : hours)
            for (auto const& [kind, tally] : hour.kinds)
                kinds[kind].Add(tally);
        return kinds;
    }

    KindTally Total() const
    {
        KindTally total;
        for (auto const& [kind, tally] : ByKind())
            total.Add(tally);
        return total;
    }
};

// The shock's scripted reseller is an outside player, not a bot, so it lists by terms of its own [E]: its floor is
// the lowest buyout that beats a vendor at the shorter listing (ListFloor), its keep worth or the sell price; the
// listing runs RESELLER_FIRST_HOURS, RESELLER_RELIST_HOURS after an expiry where that one pays; the start bid a share
// of the buyout. Past the relist limit it keeps the lot
constexpr std::uint32_t RESELLER_FIRST_HOURS = 24;
constexpr std::uint32_t RESELLER_RELIST_HOURS = 48;
constexpr std::uint32_t RESELLER_START_PERCENT = 80;

inline AuctionRules::AskResult ResellerTerms(AuctionRules::AskInput const& in, AuctionConfig const& config,
                                             std::uint64_t wanted)
{
    using AuctionRules::AskResult;
    std::uint32_t const units = AuctionRules::Units(in.count);
    auto const floorAt = [&in, &config, units](std::uint32_t hours)
    {
        double const standing = static_cast<double>(AuctionRules::ExpirySeconds(in.fees, hours)) /
                                static_cast<double>(AuctionRules::SECONDS_PER_HOUR);
        double const p = AuctionRules::SaleChance(in.itemRecord, standing, config);
        return std::pair{p, AuctionRules::ListFloor(in.fees, p, in.sellPrice, units, in.vendorPayout, hours)};
    };
    AskResult result;
    std::uint64_t const listing = floorAt(RESELLER_FIRST_HOURS).second;
    if (listing == AuctionRules::NEVER_LISTS)
        return result;
    result.floor = std::max({listing, in.keepWorth, AuctionRules::SellTotal(in)});
    result.ask = std::min(std::max(wanted, result.floor), AuctionRules::MAX_LOT_PRICE);
    std::uint32_t const longer = in.expiredSteps ? RESELLER_RELIST_HOURS : RESELLER_FIRST_HOURS;
    auto const [longerP, longerFloor] = floorAt(longer);
    result.hours = longer == RESELLER_FIRST_HOURS || longerFloor <= result.ask ? longer : RESELLER_FIRST_HOURS;
    result.p = result.hours == longer ? longerP : floorAt(RESELLER_FIRST_HOURS).first;
    result.deposit = AuctionRules::Deposit(in.fees, in.sellPrice, units, result.hours * AuctionRules::SECONDS_PER_HOUR);
    result.cut = AuctionRules::Cut(in.fees, static_cast<std::uint32_t>(result.ask));
    result.expected = AuctionRules::ListingValue(result.p, result.ask, result.cut, result.deposit, in.vendorPayout);
    result.startBid = std::clamp<std::uint64_t>(std::max(result.ask * RESELLER_START_PERCENT / 100, result.floor), 1,
                                                std::max<std::uint64_t>(result.ask, 1));
    if (result.ask < result.floor)
        return result;
    if (in.expiredSteps > config.RelistLimit)
    {
        result.reason = AuctionWords::Reason::Expired;
        return result;
    }
    result.kind = AskResult::Kind::List;
    result.reason = in.expiredSteps ? AuctionWords::Reason::Expired : AuctionWords::Reason::AboveVendor;
    return result;
}

class Sim
{
public:
    explicit Sim(Market const& market, Fault fault = Fault::None) : _market(market), _fault(fault), _rng(market.seed)
    {
        for (Goods const& goods : market.goods)
            _goods[goods.item] = goods;
        for (BotSetup const& bot : market.bots)
        {
            Bot model;
            model.band = std::min<std::uint8_t>(bot.band, WorldTravel::LEVEL_BAND_COUNT - 1);
            model.money = bot.money;
            model.reserve = bot.reserve;
            model.freeSlots = bot.freeSlots;
            model.smallestBag = bot.smallestBag;
            model.lines = bot.lines;
            model.stock = bot.stock;
            model.pathSlot = bot.pathSlot;
            model.laterLines = bot.laterLines;
            model.laterFrom = bot.laterFromHours * static_cast<double>(HOUR_SECONDS);
            model.type = bot.type;
            model.renewals = bot.renewals;
            model.renewed.assign(bot.renewals.size(), 0);
            model.reagents = bot.reagents;
            model.greed = bot.greed;
            model.patience = bot.patience;
            model.thrift = bot.thrift;
            model.thoroughness = bot.thoroughness;
            model.buysInputs = bot.buysInputs;
            model.useKind = bot.useKind;
            model.townRun = bot.townRun;
            model.worn = bot.worn;
            model.group = bot.group;
            model.lootShare = bot.lootShare;
            model.living = bot.living.get();
            if (!model.living)
                model.living = &market.bands[model.band];
            double sum = 0.0;
            for (Arrival const& arrival : model.living->mix)
                model.mixSums.push_back(sum += std::max(arrival.weight, 0.0));
            model.level = bot.level;
            model.wearsPieces = bot.wearsPieces;
            model.salesStandFor = bot.salesStandFor;
            model.gear = bot.gear;
            model.bagSince = bot.bagSince;
            if (bot.buysInputs)
                _result.crafterMoneyStart += bot.money;
            model.drawId = (static_cast<std::uint64_t>(market.seed) << 32) | Guid(_bots.size());
            model.crafts = bot.crafts ? bot.crafts->For(model.drawId) : nullptr;
            if (!model.crafts)
                model.crafts = bot.crafts;
            for (auto const& [item, units] : bot.reagents)
                _result.unitsStart += units;
            _result.gearUnitsWanted += GearUnits(bot.lines);
            _result.types[Slot(bot.type)].unitsWanted += LineUnits(bot.lines);
            for (Lot const& lot : bot.stock)
                _result.unitsStart += lot.units;
            _bots.push_back(std::move(model));
            _result.moneyStart += bot.money;
        }
        for (Planted const& planted : market.planted)
            Plant(planted);
        _shocks = market.shocks;
        std::stable_sort(_shocks.begin(), _shocks.end(),
                         [](Shock const& left, Shock const& right) { return left.atHours < right.atHours; });
    }

    Result Run()
    {
        std::int64_t const end = std::max<std::int64_t>(std::llround(_market.hours * HOUR_SECONDS), 1);
        _end = static_cast<double>(end);
        _result.hours.resize(static_cast<std::size_t>((end + HOUR_SECONDS - 1) / HOUR_SECONDS));
        for (std::uint32_t index = 0; index < _bots.size(); ++index)
        {
            Schedule(index, false, 0.0);
            Schedule(index, true, 0.0);
            _result.bandGold[_bots[index].band] -= static_cast<std::int64_t>(_bots[index].money);
        }
        Publish(0);
        WeighPaths();
        // A round is the house's publish interval: settle the ends, audit, the bots' events in time order (buyers
        // see the round's stale snapshot), publish
        std::int64_t const interval = std::max<std::int64_t>(_market.config.PublishSeconds, 1);
        std::int64_t settled = 0;
        for (std::int64_t start = 0; start < end; start += interval)
        {
            Settle(start);
            settled = start;
            Audit(settled);
            while (_nextShock < _shocks.size() &&
                   _shocks[_nextShock].atHours * static_cast<double>(HOUR_SECONDS) <= static_cast<double>(start) &&
                   Apply(_shocks[_nextShock], start) && !Repeats(_shocks[_nextShock], start + interval))
                ++_nextShock;
            std::int64_t const roundEnd = std::min(start + interval, end);
            while (!_events.empty() && _events.top().at < static_cast<double>(roundEnd))
            {
                Event const next = _events.top();
                _events.pop();
                std::int64_t const now = static_cast<std::int64_t>(next.at);
                Flow(_bots[next.bot], next.at);
                if (next.visit)
                    Visit(next.bot, now);
                else
                    Arrive(next.bot, now);
                Schedule(next.bot, next.visit, next.at);
            }
            Publish(roundEnd);
            ++_result.rounds;
            if (roundEnd / HOUR_SECONDS != start / HOUR_SECONDS || roundEnd == end)
            {
                Standing(start / HOUR_SECONDS);
                if (roundEnd < end)
                    WeighPaths();
            }
        }
        for (Bot& bot : _bots)
            Flow(bot, _end);
        Audit(settled);
        for (Bot const& bot : _bots)
        {
            _result.moneyEnd += bot.money;
            _result.bandGold[bot.band] += static_cast<std::int64_t>(bot.money);
            _result.crafterMoneyEnd += bot.buysInputs ? bot.money : 0;
            _result.gearUnitsLeft += GearUnits(bot.lines);
            GroupGold& group = _result.groupGold[bot.group];
            ++group.bots;
            group.end += bot.money;
            for (Lot const& lot : bot.stock)
                group.stockCost += lot.costToMake * lot.units;
            for (auto const& [item, paid] : bot.paid)
                group.stockCost += paid.second;
            if (std::uint32_t const skill = bot.crafts ? bot.crafts->Skill() : 0)
                _result.skills.push_back(skill);
        }
        for (BotSetup const& bot : _market.bots)
            _result.groupGold[bot.group].start += bot.money;
        for (auto const& [id, auction] : _house)
        {
            _result.overdueAtEnd += auction.facts.endTime <= settled ? 1 : 0;
            _result.groupGold[_bots[auction.seller].group].stockCost +=
                auction.costToMake * AuctionRules::Units(auction.facts.count);
            ++_result.houseLots[ClassOf(auction.facts.item)];
            std::uint32_t const kind = LevelKindOf(auction.facts.item).code;
            double const vendor = static_cast<double>(GoodsOf(auction.facts.item).sellPrice) *
                                  std::max<std::uint32_t>(auction.facts.count, 1);
            if (vendor > 0.0)
                _result.endAsks[kind].push_back(static_cast<double>(auction.facts.buyout) / vendor);
            else
                ++_result.endUnpriced[kind];
        }
        for (auto& [item, tally] : _result.items)
            for (auto const& [buyer, asking] : tally.asked)
                if (asking)
                {
                    ++tally.unserved;
                    tally.waited += HoursOf(end - tally.askedSince.at(buyer));
                }
        for (HourTally const& hour : _result.hours)
            for (auto const& [kind, tally] : hour.levelKinds)
                _result.endRecords[kind] = _snapshot.KindRecord({kind});
        return _result;
    }

private:
    struct Bot
    {
        std::uint8_t band{0};
        std::uint64_t money{0};
        std::uint64_t reserve{0};
        std::uint32_t freeSlots{0};
        std::uint32_t smallestBag{0};
        std::vector<AuctionRules::BuyLine> lines;
        std::vector<Lot> stock;  // lots the bot carries to sell
        std::uint32_t pathSlot{0};
        std::vector<AuctionRules::BuyLine> laterLines;
        double laterFrom{0.0};  // model seconds
        AuctionMemory::SellerMemory memory;
        std::unordered_map<std::uint32_t, std::uint32_t> received;  // units bought and received, by item
        std::uint64_t owned{0};                                     // units bought and received
        std::uint64_t incomeDue{0};                                 // income applied so far
        std::uint64_t spendingDue{0};                               // spending applied so far
        BuyerType type{BuyerType::Plain};
        std::vector<Renewal> renewals;
        std::vector<std::uint64_t> renewed;  // units each renewal has added so far, at most its rate's
        std::map<std::uint32_t, std::uint32_t> reagents;
        double greed{0.0};
        double patience{0.0};
        double thrift{0.0};
        double thoroughness{0.0};
        std::uint64_t drawId{0};  // the bot in the belief draw's hash: the seed and the bot
        std::vector<Lot> bank;    // a holder's banked stock (AH28b)
        bool buysInputs{false};
        std::optional<std::uint32_t> useKind;   // economy EC59a
        std::vector<double> useDue;             // by the source's rates: the part of a unit used so far
        double usedUntil{0.0};                  // model hours
        std::vector<std::uint32_t> inputItems;  // items it bought as inputs: received as reagents
        // Economy EC47: of its held reagents, the units it bought and the copper it paid for them, by item
        std::map<std::uint32_t, std::pair<std::uint64_t, std::uint64_t>> paid;
        // Economy 2 ED2a
        std::shared_ptr<CraftSource> crafts;
        bool townRun{false};
        std::vector<WornPiece> worn;
        std::uint32_t group{0};
        double lootShare{1.0};
        std::map<std::uint32_t, double> yieldDue;         // the part of a unit its disenchants gave so far, by yield
        std::map<std::uint32_t, ScrollSale> scrollTerms;  // of its last purchase or bid, by scroll
        // Economy 2 ED2b
        Band const* living{nullptr};
        std::vector<double> mixSums;  // of its lots' weights
        std::uint32_t level{0};
        double salesStandFor{1.0};
        bool wearsPieces{false};
        std::vector<GearSlot> gear;
        double bagSince{0.0};
        WorldTravel::SlotMeasure measure;

        // A resale buyer or the scripted player carries what it bought as lots to sell
        bool Resells() const { return type == BuyerType::Resale || type == BuyerType::Scripted; }
    };

    // The house's own record of an auction (the core's AuctionEntry): its facts with the live bid and bidder, the
    // seller and the deposit, the ask that listed it and the lot's listings by its holder so far
    struct Auction
    {
        AuctionIndex::AuctionFacts facts;
        std::uint32_t seller{0};
        std::uint32_t deposit{0};
        AuctionRules::AskResult ask;
        std::uint32_t listed{0};
        std::uint64_t costToMake{0};
        bool forSkill{false};
        bool published{false};  // standing at the last publication: in the snapshot (economy EC40a's check)
    };

    struct Event
    {
        double at{0.0};  // model seconds
        std::uint64_t order{0};
        std::uint32_t bot{0};
        bool visit{false};

        bool operator>(Event const& other) const { return at != other.at ? at > other.at : order > other.order; }
    };

    using Ending = std::pair<std::int64_t, std::uint32_t>;  // end time, auction id

    static std::uint64_t Guid(std::uint32_t index) { return static_cast<std::uint64_t>(index) + 1; }

    static std::uint32_t BotOf(std::uint64_t guid) { return static_cast<std::uint32_t>(guid - 1); }

    static std::uint64_t GearUnits(std::vector<AuctionRules::BuyLine> const& lines)
    {
        std::uint64_t units = 0;
        for (AuctionRules::BuyLine const& line : lines)
            if (line.owner == AuctionRules::LineOwner::Gear)
                units += line.units;
        return units;
    }

    static std::uint64_t LineUnits(std::vector<AuctionRules::BuyLine> const& lines)
    {
        std::uint64_t units = 0;
        for (AuctionRules::BuyLine const& line : lines)
            units += line.units;
        return units;
    }

    // The core's money fields are uint32 (AuctionVisit.cpp Clamped)
    static std::uint32_t Copper32(std::uint64_t copper)
    {
        return static_cast<std::uint32_t>(std::min<std::uint64_t>(copper, std::numeric_limits<std::uint32_t>::max()));
    }

    Goods const& GoodsOf(std::uint32_t item) const
    {
        auto const found = _goods.find(item);
        return found == _goods.end() ? _unknown : found->second;
    }

    std::uint32_t ClassOf(std::uint32_t item) const { return GoodsOf(item).classId; }

    // The item's kind of the sale chance, from its template values as the server's callers resolve it
    AuctionIndex::KindKey LevelKindOf(std::uint32_t item) const
    {
        Goods const& goods = GoodsOf(item);
        if (goods.classId == UNKNOWN_CLASS)
            return {};
        return AuctionIndex::KindOf(goods.classId, goods.quality, goods.requiredLevel, goods.itemLevel);
    }

    HourTally& HourAt(std::int64_t now)
    {
        std::size_t const hour =
            std::min(static_cast<std::size_t>(std::max<std::int64_t>(now, 0) / HOUR_SECONDS), _result.hours.size() - 1);
        return _result.hours[hour];
    }

    KindTally& Tally(std::int64_t now, std::uint32_t item) { return HourAt(now).kinds[ClassOf(item)]; }

    LevelKindTally& LevelTally(std::int64_t now, std::uint32_t item)
    {
        return HourAt(now).levelKinds[LevelKindOf(item).code];
    }

    void Violate(Invariant invariant, std::string const& what)
    {
        if (!_result.violations[Slot(invariant)]++)
            _result.first[Slot(invariant)] = what;
    }

    static double HoursOf(std::int64_t seconds)
    {
        return static_cast<double>(seconds) / static_cast<double>(HOUR_SECONDS);
    }

    // Copper the server's income record counts (WorldTravel::AddIncome): from outside, a vendor's payout, a sale's
    // gold. In whole seconds, as every caller's clock: a part of one would run the record's clock backwards
    void Earn(Bot& bot, std::uint64_t copper, double at)
    {
        _result.groupGold[bot.group].earned += copper;
        if (_market.measuresRates)
            WorldTravel::AddIncome(bot.measure, _market.bands[bot.band].slots, static_cast<std::uint32_t>(at) * 1000u,
                                   Copper32(copper));
    }

    // What a minute of the bot is worth, copper; without Market::measuresRates its band's value
    float EarnOf(Bot const& bot) const
    {
        return _market.measuresRates
                   ? WorldTravel::CurrentRates(bot.measure, _market.bands[bot.band].slots).EarnCopperPerMinute
                   : Planner::Goals::BandEarnCopperPerMinute(WorldTravel::LEVEL_BAND_TOP[bot.band]);
    }

    double Uniform() { return (static_cast<double>(_rng()) + 0.5) / 4294967296.0; }

    // The next visit or lot of a bot: a Poisson process at its band's rate (model input, not a rule)
    void Schedule(std::uint32_t index, bool visit, double from)
    {
        Band const& band = *_bots[index].living;
        double const rate = visit ? band.visitsPerHour : band.lotsPerHour * _bots[index].lootShare;
        if (!(rate > 0.0) || (!visit && _bots[index].mixSums.empty()))
            return;
        double const at = from - std::log(Uniform()) / rate * static_cast<double>(HOUR_SECONDS);
        if (at < _end)
            _events.push({at, ++_order, index, visit});
    }

    // The band's income and spending up to the moment; spending takes at most the purse and counts what it took
    void Flow(Bot& bot, double at)
    {
        Band const& band = *bot.living;
        double const hours = at / static_cast<double>(HOUR_SECONDS);
        auto const income = static_cast<std::uint64_t>(std::floor(std::max(band.incomePerHour, 0.0) * hours));
        if (income > bot.incomeDue)
        {
            bot.money += income - bot.incomeDue;
            _result.injected += income - bot.incomeDue;
            Earn(bot, income - bot.incomeDue, at);
            bot.incomeDue = income;
        }
        auto const spending = static_cast<std::uint64_t>(std::floor(std::max(band.spendPerHour, 0.0) * hours));
        if (spending > bot.spendingDue)
        {
            std::uint64_t const took = std::min(bot.money, spending - bot.spendingDue);
            bot.money -= took;
            _result.spent += took;
            bot.spendingDue = spending;
        }
    }

    // A lot comes by; the bags' plan decides at once whether it is stock or a vendor's
    void Arrive(std::uint32_t index, std::int64_t now)
    {
        Bot& bot = _bots[index];
        std::vector<double> const& sums = bot.mixSums;
        double const pick = Uniform() * sums.back();
        std::size_t const at = std::min<std::size_t>(
            static_cast<std::size_t>(std::upper_bound(sums.begin(), sums.end(), pick) - sums.begin()), sums.size() - 1);
        Arrival const& arrival = bot.living->mix[at];
        Receive(bot, {arrival.item, std::max<std::uint32_t>(arrival.units, 1)}, now);
    }

    void Receive(Bot& bot, Lot const& lot, std::int64_t now)
    {
        ++_result.lotsCome;
        _result.unitsCome += lot.units;
        _result.items[lot.item].come += lot.units;
        Trace(bot, lot, now, "come");
        if (bot.crafts && bot.crafts->BreaksLoot(_snapshot, lot.item))
        {
            bot.reagents[lot.item] += lot.units;
            return;
        }
        Sized(bot, lot, now);
    }

    // Lots in the bot's sizes (AH28b): a lot that comes by is split into lots of the bot's units for the good
    // (AuctionRules::LotUnits), and a part joins a lot of the item the bot carries unlisted until that one has them;
    // each part is stock or a vendor's as any lot
    void Sized(Bot& bot, Lot const& lot, std::int64_t now)
    {
        std::uint32_t const size = AuctionRules::LotUnits(bot.drawId, lot.item, lot.units);
        for (std::uint32_t left = lot.units; left;)
        {
            Lot part = lot;
            part.units = std::min(size, left);
            left -= part.units;
            if (!Stock(bot, part, now))
            {
                Vendor(bot, part, now);
                continue;
            }
            auto const open = std::find_if(bot.stock.begin(), bot.stock.end(),
                                           [&part, size](Lot const& held)
                                           {
                                               return held.item == part.item && !held.listed &&
                                                      held.costToMake == part.costToMake &&
                                                      held.forSkill == part.forSkill && held.units < size;
                                           });
            if (open != bot.stock.end())
            {
                std::uint32_t const joined = std::min(size - open->units, part.units);
                open->units += joined;
                part.units -= joined;
            }
            if (part.units)
                bot.stock.push_back(part);
        }
    }

    // False while a shelf buy finds no shelf: it waits for the next round with one
    // A shelf buy over a span is applied again at the next round while that round starts inside the span
    static bool Repeats(Shock const& shock, std::int64_t next)
    {
        return shock.kind == Shock::Kind::ShelfBuy &&
               static_cast<double>(next) < (shock.atHours + shock.forHours) * static_cast<double>(HOUR_SECONDS);
    }

    bool Apply(Shock const& shock, std::int64_t now)
    {
        if (shock.kind == Shock::Kind::ShelfBuy)
            return ShelfBuy(shock, now);
        for (Bot& bot : _bots)
        {
            if (bot.band != shock.band || bot.type != BuyerType::Plain)
                continue;
            for (std::uint32_t lot = 0; lot < shock.lotsPerBot; ++lot)
            {
                Receive(bot, {shock.item, std::max<std::uint32_t>(shock.units, 1)}, now);
                _result.floodUnits += std::max<std::uint32_t>(shock.units, 1);
            }
        }
        return true;
    }

    // The scripted player at the auctioneer sees the whole house: every standing auction of the item that is not its
    // own, cheapest unit buyout first, bought out through the core's handler on one line whose ceiling is the dearest
    // unit buyout (so the ceiling invariant still holds); each bought lot is then listed again at the shock's multiple
    // of its price by the reseller's own terms (ResellerTerms)
    bool ShelfBuy(Shock const& shock, std::int64_t now)
    {
        if (shock.bot >= _bots.size())
            return true;
        Bot& bot = _bots[shock.bot];
        std::vector<std::pair<double, std::uint32_t>> offers;  // unit buyout, auction id
        std::uint32_t units = 0;
        std::uint64_t dearest = 0;
        for (auto const& [id, auction] : _house)
        {
            if (auction.facts.item != shock.item || auction.seller == shock.bot || !auction.facts.buyout)
                continue;
            std::uint32_t const count = AuctionRules::Units(auction.facts.count);
            offers.push_back({static_cast<double>(auction.facts.buyout) / count, id});
            units += count;
            dearest = std::max<std::uint64_t>(dearest, (auction.facts.buyout + count - 1) / count);
        }
        if (offers.empty())
            return shock.forHours > 0.0;
        std::sort(offers.begin(), offers.end());
        AuctionRules::BuyLine const line = AuctionRules::LineOf(AuctionRules::LineOwner::Use, shock.item, units,
                                                                static_cast<double>(dearest), -1.0, 1.0f, 0);
        _result.types[Slot(bot.type)].unitsWanted += units;
        std::size_t const before = bot.stock.size();
        std::vector<std::uint64_t> paid;
        for (auto const& [unit, id] : offers)
        {
            AuctionRules::BuyChoice choice;
            choice.kind = AuctionRules::BuyKind::Buyout;
            choice.auctionId = id;
            choice.price = _house.at(id).facts.buyout;
            if (Place(shock.bot, line, choice, now))
                paid.push_back(choice.price);
        }
        _result.shelfLots += paid.size();
        std::vector<Lot> bought(bot.stock.begin() + static_cast<std::ptrdiff_t>(before), bot.stock.end());
        bot.stock.resize(before);
        for (std::size_t index = 0; index < bought.size(); ++index)
        {
            Lot const& lot = bought[index];
            AuctionRules::AskInput const in = AskOf(bot, lot, true, now);
            AuctionRules::AskResult ask;
            if (index < paid.size())
            {
                auto const wanted = static_cast<std::uint64_t>(
                    std::llround(static_cast<double>(paid[index]) * std::max(shock.relistFactor, 0.0)));
                ask = ResellerTerms(in, _market.config, wanted);
            }
            if (ask.kind != AuctionRules::AskResult::Kind::List || bot.money < ask.deposit)
            {
                bot.stock.push_back(lot);
                continue;
            }
            List(shock.bot, lot, ask, now);
            ++_result.shelfRelisted;
        }
        return true;
    }

    // A renewing need at a visit: the units each renewal's rate used since the last come out of what the bot bought
    // and holds, and its line wants what it lacks of the renewal's units on hand
    void Renew(Bot& bot, std::int64_t now)
    {
        double const hours = static_cast<double>(now) / static_cast<double>(HOUR_SECONDS);
        for (std::size_t index = 0; index < bot.renewals.size(); ++index)
        {
            Renewal const& renewal = bot.renewals[index];
            std::uint32_t const item = renewal.line.item;
            auto const due = static_cast<std::uint64_t>(std::floor(std::max(renewal.unitsPerHour, 0.0) * hours));
            std::uint64_t const use = due > bot.renewed[index] ? due - bot.renewed[index] : 0;
            bot.renewed[index] = std::max(due, bot.renewed[index]);
            std::uint32_t& held = bot.received[item];
            auto const used = static_cast<std::uint32_t>(std::min<std::uint64_t>(use, held));
            held -= used;
            bot.owned -= used;
            _result.unitsUsed += used;
            std::uint32_t const lacking = renewal.line.units > held ? renewal.line.units - held : 0;
            auto const line =
                std::find_if(bot.lines.begin(), bot.lines.end(), [&renewal](AuctionRules::BuyLine const& wanted)
                             { return wanted.item == renewal.line.item && wanted.owner == renewal.line.owner; });
            std::uint32_t const wants = line == bot.lines.end() ? 0 : line->units;
            if (lacking <= wants)
                continue;
            _result.types[Slot(bot.type)].unitsWanted += lacking - wants;
            if (line != bot.lines.end())
                line->units = lacking;
            else
            {
                bot.lines.push_back(renewal.line);
                bot.lines.back().units = lacking;
            }
        }
    }

    // The assumed resale buyer's line (AH.27; PLAN 3.12 money-makers): the server's (AuctionImperfect.h ResaleLine) at
    // the published typical price; no typical price, no ceiling
    AuctionRules::BuyLine ResaleLine(AuctionRules::BuyLine const& line) const
    {
        AuctionIndex::ItemEntry const* entry = _snapshot.Find(line.item);
        return AuctionRules::ResaleLine(line, entry ? entry->typical.unitPrice : 0, GoodsOf(line.item).sellPrice,
                                        _market.fees);
    }

    // The belief draw's decision and factor, the expected price: the server's (AuctionSeller.h)
    static std::uint64_t Decision(std::int64_t now, std::uint32_t item, AuctionRules::DrawSide side)
    {
        return AuctionRules::ChoiceKey(now, item, side);
    }

    double Draw(Bot const& bot, std::int64_t now, std::uint32_t item, AuctionRules::DrawSide side) const
    {
        return AuctionRules::BeliefDraw(bot.drawId, bot.greed, now, item,
                                        _snapshot.EvidenceOf(item, LevelKindOf(item)).item, side);
    }

    AuctionIndex::TypicalPrice ExpectedOf(Bot const& bot, AuctionIndex::Evidence const& evidence) const
    {
        return AuctionRules::ExpectedOf(bot.drawId, evidence);
    }

    // Whether a choice pays the line more than the visit's price limit per unit of its need (AH29b's tally)
    bool OverLimit(AuctionRules::BuyLine const& line, AuctionRules::BuyChoice const& choice, std::uint64_t limit) const
    {
        auto const found = _house.find(choice.auctionId);
        if (found == _house.end())
            return false;
        AuctionRules::OfferInput const offer{found->second.facts, line.units, line.excessUnitWorth};
        return !AuctionRules::WithinCeiling(offer, limit, choice.price);
    }

    // The item's reference value as demand reads it: the goods', times the arm's anchor
    std::uint64_t DemandReference(std::uint32_t item) const
    {
        return static_cast<std::uint64_t>(
            std::llround(static_cast<double>(GoodsOf(item).reference) * std::max(_market.demandAnchor, 0.0)));
    }

    // The item's reference value as its sellers read it: the goods', times the arm's share (AH14b's cold starts)
    std::uint64_t SellerReference(std::uint32_t item) const
    {
        auto const share = _market.sellerReference.find(item);
        if (share == _market.sellerReference.end())
            return GoodsOf(item).reference;
        return static_cast<std::uint64_t>(
            std::llround(static_cast<double>(GoodsOf(item).reference) * std::max(share->second, 0.0)));
    }

    // The ask's input as the server builds it (AuctionVisit.cpp AskFor at the auctioneer; BankRulesInput.cpp
    // ReadAuction away, without the offers): the lot, the template's sell price, the vendor's payout, the reference
    // value, the published evidence (typical price and the item's record), the seller's memory, the
    // house's fees; for the queue rule (AH10) the shelf at the auctioneer (none away), the house, the item's class, a
    // made lot's cost to make and the seller's belief draw. The typical price is the bot's blend of the long and the
    // short memory (AH26); the price reads the steps it did not choose to list the same after (AH28b); a made lot's
    // cost is the crafter's marked-up cost and the lot is worth its materials to it
    AuctionRules::AskInput AskOf(Bot const& bot, Lot const& lot, bool atAuctioneer, std::int64_t now) const
    {
        Goods const& goods = GoodsOf(lot.item);
        AuctionRules::AskInput in;
        in.count = std::max<std::uint32_t>(lot.units, 1);
        in.sellPrice = goods.sellPrice;
        in.vendorPayout = AuctionRules::VendorPayout(goods.sellPrice, in.count, 0, 0, 1.0f);
        in.reference = SellerReference(lot.item);
        AuctionIndex::Evidence const evidence = _snapshot.EvidenceOf(lot.item, LevelKindOf(lot.item));
        in.typical = ExpectedOf(bot, evidence);
        in.itemRecord = evidence.item;
        if (atAuctioneer)
        {
            AuctionIndex::ItemEntry const* entry = _snapshot.Find(lot.item);
            in.shelf = entry ? &entry->offers : &_noOffers;
        }
        AuctionMemory::ItemMemory const memory = bot.memory.Of(lot.item);
        in.expiredSteps = AuctionRules::StepsOf(memory, now, bot.drawId).priced;
        in.listedSteps = memory.listedSteps;
        in.fees = _market.fees;
        in.houseId = _market.houseId;
        // a lot made for sale reads the asks (EC47); as built EC53's rule takes that reading's place
        AuctionIndex::ItemEntry const* known = _snapshot.Find(lot.item);
        AuctionRules::AsMade(in, lot.costToMake, !lot.forSkill, bot.drawId, lot.item,
                             _market.asks == AskRule::On || lot.forSkill ? 0 : ::Market::AsksPriceEach(known));
        if (!_market.lastListing)
            in.paidEach = 0;  // nothing else reads it (AuctionRules::LastListing)
        if (_market.disenchantEach)
            AuctionRules::WithDisenchant(in, _market.disenchantEach(_snapshot, lot.item));
        if (_market.asks != AskRule::Off)
            in.askedEach =
                AskedEachBy(_market.asks, AsksEachOf(lot.item), known && known->offers.auctions, in, _market.config);
        in.beliefFactor = AuctionRules::SellerDraw(bot.drawId, bot.greed, now, lot.item, in);
        if (_fault == Fault::AsksOverBelief)
            in.beliefFactor *= 1.2;
        return in;
    }

    // What the asks no offer answers add to every seller's belief (EC53), or a fault's reading of them
    std::uint64_t AsksEachOf(std::uint32_t item) const
    {
        AuctionIndex::ItemEntry const* entry = _snapshot.Find(item);
        if (entry && !entry->unmet.Empty() && _fault == Fault::ServedAsksRaise)
            return ::Market::AskedEach(entry->unmet);
        std::uint32_t const each = ::Market::OpenAsksEach(entry);
        return each && _fault == Fault::AsksTopLimit ? entry->unmet.topLimit : each;
    }

    // Counts a listing the asks raised: over the ask the same seller draws without them; it must not lie over their
    // median limit unless its floor does
    void CountRaised(Bot const& bot, Lot const& lot, AuctionRules::AskResult const& ask, std::int64_t now)
    {
        std::uint32_t const median = ::Market::OpenAsksEach(_snapshot.Find(lot.item));
        if (_market.asks == AskRule::Off || !median || ask.ask <= AskAt(bot, lot, now, true).ask)
            return;
        ++_result.items[lot.item].raised;
        std::uint64_t const most = static_cast<std::uint64_t>(median) * AuctionRules::Units(lot.units);
        _result.raisedOverAsks += ask.ask > most && ask.ask > ask.floor ? 1 : 0;
    }

    // The unsold steps a bot counts on an item, all of them (AuctionImperfect.h StepsOf, the server's rule)
    std::uint32_t StepsOf(Bot const& bot, std::uint32_t item, std::int64_t now) const
    {
        return AuctionRules::StepsOf(bot.memory.Of(item), now, bot.drawId).all;
    }

    // Before an unsold step (a hold or an expiry): the server's rule (AuctionImperfect.h BeforeStep)
    void Step(Bot& bot, std::uint32_t item, std::int64_t now)
    {
        AuctionRules::BeforeStep(bot.memory, item, now, bot.drawId);
    }

    // What the seller's chances (AH27) read of the bot: the plain facts the server fills too (AuctionSeller.cpp)
    AuctionRules::SellerFacts FactsOf(Bot const& bot) const
    {
        return {bot.drawId, bot.greed, bot.patience, bot.thrift, bot.thoroughness, WeightOf(bot)};
    }

    AuctionRules::Seller SellerOf(Bot const& bot, std::uint32_t item, std::int64_t now) const
    {
        return AuctionRules::SellerOf(FactsOf(bot), _snapshot.EvidenceOf(item, LevelKindOf(item)), item, now);
    }

public:
    // A unit's share of the asks in a seller's belief under a position of ED.2; `shelf`: a lot of the item stands
    static std::uint64_t AskedEachBy(AskRule rule, std::uint64_t each, bool shelf, AuctionRules::AskInput const& in,
                                     AuctionConfig const& config)
    {
        if (rule == AskRule::Off || (rule == AskRule::EmptyShelf && shelf))
            return 0;
        double left = static_cast<double>(each);
        if (rule == AskRule::Stepped)
            for (std::uint32_t n = std::min(in.expiredSteps, AuctionRules::OUTCOME_STEPS_MAX); n; --n)
                left *= 1.0 - AuctionRules::UnsoldStep(in, config);  // as OwnBelief
        return static_cast<std::uint64_t>(left);
    }

    // The selftest's view of a bot's seller (AH11c): its plain facts, the evidence it reads and the Seller built of
    // them
    AuctionRules::SellerFacts SellerFactsAt(std::size_t bot) const { return FactsOf(_bots.at(bot)); }
    AuctionIndex::Evidence EvidenceAt(std::uint32_t item) const
    {
        return _snapshot.EvidenceOf(item, LevelKindOf(item));
    }
    AuctionRules::Seller SellerAt(std::size_t bot, std::uint32_t item, std::int64_t now) const
    {
        return SellerOf(_bots.at(bot), item, now);
    }

private:
    // What a bot asks at the auctioneer: the rule's ask with the seller's chances (AH27); `blind` without the asks
    // (EC53)
    AuctionRules::AskResult AskAt(Bot const& bot, Lot const& lot, std::int64_t now, bool blind = false) const
    {
        AuctionRules::AskInput in = AskOf(bot, lot, true, now);
        if (blind)
            in.askedEach = 0;
        AuctionRules::AskResult const ask = AuctionRules::SellerAsk(in, SellerOf(bot, lot.item, now), _market.config);
        return AuctionRules::WithinRelistLimit(ask, in, StepsOf(bot, lot.item, now), _market.config);
    }

    // BankRulesInput.cpp ReadAuction: away from the auctioneer a lot is stock while it may be
    // (AuctionRules::MayBeStock, the reference value as the table's: white gear never, a made good no vendor pays for
    // when valued, consumables too) and listing it is worth more than what a vendor pays; else it is the vendor's. The
    // goods carry no bonding: the market holds no bound goods
    bool Stock(Bot const& bot, Lot const& lot, std::int64_t now) const
    {
        Goods const& goods = GoodsOf(lot.item);
        if (!AuctionRules::MayBeStock(goods.classId, goods.quality, goods.inventoryType, goods.sellPrice, 0,
                                      goods.reference > 0))
            return false;
        AuctionRules::AskInput const in = AskOf(bot, lot, false, now);
        return StockWorthOf(bot, lot, in, now) > in.vendorPayout;
    }

    // The stock judgement's worth away (AuctionImperfect.h StockWorthWithin): the seller the visit would be, drawn now
    std::uint32_t StockWorthOf(Bot const& bot, Lot const& lot, AuctionRules::AskInput const& away,
                               std::int64_t now) const
    {
        return AuctionRules::StockWorthWithin(away, SellerOf(bot, lot.item, now), StepsOf(bot, lot.item, now),
                                              _market.config);
    }

    // AH28's trace line of a lot's decision (it comes, goes to a vendor, is held, or is listed from stock at a visit):
    // the seller's memory, the evidence, the queue rule's view away, what stock is worth, the terms away and at the
    // auctioneer (kind 0 lists; reason AuctionWords::Reason's order)
    void Trace(Bot const& bot, Lot const& lot, std::int64_t now, std::string_view where) const
    {
        if (!_market.trace || now / HOUR_SECONDS != _market.traceHour)
            return;
        auto const terms = [](AuctionRules::AskResult const& ask)
        {
            return "kind " + std::to_string(static_cast<int>(ask.kind)) + " reason " +
                   std::to_string(static_cast<int>(ask.reason)) + " ask " + std::to_string(ask.ask) + " floor " +
                   std::to_string(ask.floor) + " p " + std::to_string(ask.p) + " hours " + std::to_string(ask.hours) +
                   " deposit " + std::to_string(ask.deposit) + " start " + std::to_string(ask.startBid) + " expected " +
                   std::to_string(ask.expected);
        };
        AuctionRules::AskInput const away = AskOf(bot, lot, false, now);
        AuctionRules::QueueView const view = AuctionRules::ViewQueue(away, _market.config);
        AuctionIndex::ItemEntry const* entry = _snapshot.Find(lot.item);
        std::string line =
            "trace | " + std::to_string(static_cast<double>(now) / HOUR_SECONDS) + " | " + std::string(where) +
            " | bot " + std::to_string(&bot - _bots.data()) + " item " + std::to_string(lot.item) + " units " +
            std::to_string(lot.units) + " listed " + std::to_string(lot.listed) + " | expired " +
            std::to_string(away.expiredSteps) + " vendor " + std::to_string(away.vendorPayout) + " typical " +
            std::to_string(away.typical.unitPrice) + " reference " + std::to_string(away.reference) + " item " +
            std::to_string(away.itemRecord.sales) + "/" + std::to_string(away.itemRecord.hours) + " | rate " +
            std::to_string(view.rate) + " state " + std::to_string(static_cast<int>(view.state)) + " belief " +
            std::to_string(view.belief) + " draw " + std::to_string(away.beliefFactor) + " worth " +
            std::to_string(StockWorthOf(bot, lot, away, now)) + " | away " +
            terms(AuctionRules::Ask(away, _market.config)) + " | there (shelf " +
            std::to_string(entry ? entry->offers.auctions : 0) + ") " + terms(AskAt(bot, lot, now));
        _market.trace(line);
    }

    void Vendor(Bot& bot, Lot const& lot, std::int64_t now)
    {
        std::uint32_t const payout =
            AuctionRules::VendorPayout(GoodsOf(lot.item).sellPrice, std::max<std::uint32_t>(lot.units, 1), 0, 0, 1.0f);
        bot.money += payout;
        Earn(bot, payout, static_cast<double>(now));
        _result.vendorIncome += payout;
        _result.unitsVendored += lot.units;
        _result.items[lot.item].vendored += lot.units;
        if (bot.buysInputs)
            _result.items[lot.item].crafterVendored += lot.units;
        if (lot.listed)
            ++_result.vendoredListed;
        if (lot.listed > 1)
            ++_result.vendoredRelisted;
        ++Tally(now, lot.item).vendored;
        ++LevelTally(now, lot.item).vendored;
    }

    // The bags' plan over the whole stock after a visit or a returned lot: what is no stock any more goes to a vendor
    void Away(Bot& bot, std::int64_t now)
    {
        std::vector<Lot> remaining;
        for (Lot const& lot : bot.stock)
        {
            if (Stock(bot, lot, now))
                remaining.push_back(lot);
            else
            {
                Trace(bot, lot, now, "away");
                Vendor(bot, lot, now);
            }
        }
        bot.stock = std::move(remaining);
    }

    // AuctionVisit.cpp ListNext then BuyNext: each stock lot asked once, a hold with the ask's reason (the deposit
    // above the purse: budget) marks the entry's other lots tried (MarkEntryTried: one hold and one expiry step per
    // entry and visit), then the buy list; afterwards the bags' plan. A holder (AH28b) first takes out the banked lots
    // it sells now and may bank a lot it carried instead of listing it
    void Visit(std::uint32_t index, std::int64_t now)
    {
        Bot& bot = _bots[index];
        ++_result.visits;
        ++_result.bandVisits[bot.band];
        // A crafter that buys inputs pays for what it wants itself first (EC59a, the server's funding order)
        _funded = 0;
        if (bot.buysInputs)
        {
            Errand(index, now);
            if (_fault != Fault::InputsFirst)
                Buy(index, now);
            BuyInputs(index, now);
        }
        Craft(bot);
        std::size_t const carried = bot.stock.size();
        Unbank(bot, now);
        std::vector<Lot> remaining;
        std::vector<std::uint32_t> heldEntries;
        for (std::size_t at = 0; at < bot.stock.size(); ++at)
        {
            Lot const& lot = bot.stock[at];
            if (std::find(heldEntries.begin(), heldEntries.end(), lot.item) != heldEntries.end())
            {
                remaining.push_back(lot);
                continue;
            }
            if (at < carried && Bank(bot, lot, at, now))
                continue;
            AuctionRules::AskResult const ask = AskAt(bot, lot, now);
            bool const lists = lot.units && ask.kind == AuctionRules::AskResult::Kind::List;
            if (!lists || bot.money < ask.deposit)
            {
                ++Tally(now, lot.item).holds[Slot(lists ? AuctionWords::Reason::Budget : ask.reason)];
                Trace(bot, lot, now, "held");
                Step(bot, lot.item, now);
                bot.memory.Held(lot.item);
                heldEntries.push_back(lot.item);
                remaining.push_back(lot);
                continue;
            }
            Trace(bot, lot, now, "listed");
            CountRaised(bot, lot, ask, now);
            List(index, lot, ask, now);
        }
        bot.stock = std::move(remaining);
        if (!bot.buysInputs || _fault == Fault::InputsFirst)
            Buy(index, now);
        Away(bot, now);
    }

    // A holder's banked lots read the bank's lots, none with the fault
    std::size_t BankedOf(Bot const& bot) const { return _fault == Fault::BankFillIgnored ? 0 : bot.bank.size(); }

    // The seller of a lot of the visit: its listing key names the lot's place, so each lot draws once
    AuctionRules::Seller LotSeller(Bot const& bot, std::uint32_t item, std::size_t at, std::int64_t now) const
    {
        AuctionRules::Seller seller = SellerOf(bot, item, now);
        seller.listing ^= static_cast<std::uint64_t>(at) << 24;
        return seller;
    }

    // A holder at the auctioneer takes out the banked lots it sells now (AuctionRules::SellsFromBank); they come after
    // the lots it carried and are not banked again in the visit
    void Unbank(Bot& bot, std::int64_t now)
    {
        if (bot.bank.empty())
            return;
        std::size_t const banked = BankedOf(bot);
        std::vector<Lot> kept;
        for (std::size_t at = 0; at < bot.bank.size(); ++at)
        {
            Lot const& lot = bot.bank[at];
            if (AuctionRules::SellsFromBank(LotSeller(bot, lot.item, at, now), banked))
            {
                bot.stock.push_back(lot);
                ++_result.unbanked;
            }
            else
                kept.push_back(lot);
        }
        bot.bank = std::move(kept);
    }

    // A holder keeps a lot it carried in the bank instead of listing it (AuctionRules::KeepsInBank)
    bool Bank(Bot& bot, Lot const& lot, std::size_t at, std::int64_t now)
    {
        AuctionRules::Seller const seller = LotSeller(bot, lot.item, at, now);
        return AuctionRules::BanksCarried(AuctionRules::Holder(seller), seller, BankedOf(bot)) && ToBank(bot, lot);
    }

    // The lot into the bank; a full bank takes none
    bool ToBank(Bot& bot, Lot const& lot)
    {
        if (bot.bank.size() >= AuctionRules::BANK_SLOTS)
        {
            ++_result.bankRefused;
            return false;
        }
        bot.bank.push_back(lot);
        ++_result.banked;
        _result.bankMost = std::max<std::uint64_t>(_result.bankMost, bot.bank.size());
        return true;
    }

    // The reaction to an unsold listing (AH28b), drawn per listing (AuctionRules::ChooseUnsold): a step lower as the
    // rule, the same again (its step counts for the relist limit only), a holder's bank or a vendor at once. True when
    // the lot left the stock
    bool Unsold(Bot& bot, Lot const& lot, std::uint32_t id, std::int64_t now)
    {
        AuctionRules::Seller seller = SellerOf(bot, lot.item, now);
        seller.listing = id;
        double const room = AuctionRules::UnsoldRoom(AuctionRules::Holder(seller), BankedOf(bot), false);
        AuctionRules::UnsoldChoice const choice = AuctionRules::ChooseUnsold(seller, room);
        ++_result.unsold[Slot(choice)];
        if (choice == AuctionRules::UnsoldChoice::Same)
            bot.memory.ListedSame(lot.item);
        if (choice == AuctionRules::UnsoldChoice::Bank)
            return ToBank(bot, lot);
        if (choice == AuctionRules::UnsoldChoice::Vendor)
        {
            Vendor(bot, lot, now);
            return true;
        }
        return false;
    }

    CrafterOwn OwnOf(std::uint32_t index, std::int64_t now) const
    {
        Bot const& bot = _bots[index];
        CrafterOwn own;
        own.reagents = &bot.reagents;
        own.stepsOf = [this, &bot, now](std::uint32_t item) { return StepsOf(bot, item, now); };
        for (auto const& [id, auction] : _house)
            if (auction.seller == index)
                own.standing[auction.facts.item] += AuctionRules::Units(auction.facts.count);
        for (Lot const& lot : bot.stock)
            own.stock[lot.item] += lot.units;
        return own;
    }

    // Economy 2 ED2a: what a crafter on its skill path does before the auctioneer (CraftSource::Begin)
    void Errand(std::uint32_t index, std::int64_t now)
    {
        Bot& bot = _bots[index];
        if (!bot.crafts)
            return;
        PathErrand const errand =
            bot.crafts->Begin(_snapshot, {OwnOf(index, now), bot.money, bot.reserve, WeightOf(bot)});
        bot.money -= errand.paid;
        _result.spent += errand.paid;
        for (Lot const& lot : errand.bought)
        {
            bot.reagents[lot.item] += lot.units;
            _result.unitsCome += lot.units;
            _result.items[lot.item].come += lot.units;
        }
    }

    // The sale crafts of a bot that holds reagents, before it lists: the products come to its stock
    void Craft(Bot& bot)
    {
        if (!bot.crafts || bot.reagents.empty())
            return;
        std::map<std::uint32_t, std::uint32_t> const yields = BreakDown(bot);
        auto const units = [&bot]()
        {
            std::uint64_t sum = 0;
            for (auto const& [item, count] : bot.reagents)
                sum += count;
            return sum;
        };
        std::uint64_t const before = units();
        std::map<std::uint32_t, std::uint32_t> const held = bot.reagents;
        std::vector<Made> made = bot.crafts->Casts(_snapshot, bot.reagents);
        _result.reagentsUsed += before - units();
        // Economy EC47: a lot made of bought reagents costs its crafter what it paid for them, its materials' value
        // where more (SkillPathLive.cpp MaterialCopperEach, the server's made cost): the copper of the bought units
        // the casts used, at their mean price, shared over the lots by their materials' value
        double paidUsed = 0.0;
        for (auto& [item, paid] : bot.paid)
        {
            auto const left = bot.reagents.find(item);
            auto const had = held.find(item);
            std::uint64_t const used =
                (had == held.end() ? 0 : had->second) - (left == bot.reagents.end() ? 0 : left->second);
            std::uint64_t const bought = std::min<std::uint64_t>(used, paid.first);
            if (!bought)
                continue;
            std::uint64_t const copper = paid.second * bought / paid.first;
            paidUsed += static_cast<double>(copper);
            paid.first -= bought;
            paid.second -= copper;
        }
        double valued = 0.0;
        for (Made const& lot : made)
            valued += static_cast<double>(lot.costToMake) * lot.units;
        for (Made& lot : made)
            if (lot.units && paidUsed > 0.0)
            {
                double const share = valued > 0.0 ? static_cast<double>(lot.costToMake) / valued : 1.0 / lot.units;
                lot.costToMake =
                    std::max<std::uint64_t>(lot.costToMake, static_cast<std::uint64_t>(std::ceil(paidUsed * share)));
            }
        for (Made const& lot : made)
        {
            if (lot.forSkill)
                _result.skillCasts[lot.item] += lot.units;
            if (lot.units && lot.item)
            {
                Carry(bot, lot);
                _result.unitsCrafted += lot.units;
                _result.items[lot.item].crafted += lot.units;
            }
        }
        // The disenchanted units its crafts leave are its to sell, at what their greens cost it
        for (auto const& [item, units] : yields)
        {
            std::uint32_t& held = bot.reagents[item];
            std::uint32_t const keeps = bot.crafts->Keeps(item);
            std::uint32_t const left = std::min(held > keeps ? held - keeps : 0, units);
            if (!left)
                continue;
            std::pair<std::uint64_t, std::uint64_t>& paid = bot.paid[item];
            std::uint64_t const bought = std::min<std::uint64_t>(left, paid.first);
            std::uint64_t const copper = bought ? paid.second * bought / paid.first : 0;
            paid.first -= bought;
            paid.second -= copper;
            held -= left;
            Carry(bot, {item, left, (copper + left - 1) / left, bot.crafts->LotOf(item)});
        }
    }

    // A crafter's product to its stock: in lots of the item's stack where the source names one (a bag stacks one), else
    // as one lot; a stack goes in lots of the crafter's habit (AuctionVisit.cpp, AH.32 idea 9)
    void Carry(Bot& bot, Made const& lot)
    {
        std::uint32_t const stack = std::min(lot.lot ? lot.lot : lot.units, lot.units);
        std::uint32_t const size = std::min(AuctionRules::LotUnits(bot.drawId, lot.item, stack), stack);
        for (std::uint32_t left = lot.units; left;)
        {
            std::uint32_t const units = std::min(size, left);
            bot.stock.push_back({lot.item, units, 0, lot.costToMake, lot.forSkill});
            left -= units;
        }
    }

    // Economy 2 ED2a: an enchanter disenchants the greens it bought at the same stop, before its crafts (ED4). A yield
    // comes in whole units; the part left is carried to the next one. The greens' price goes over the units they give,
    // each unit alike. Returns the units made, by item
    std::map<std::uint32_t, std::uint32_t> BreakDown(Bot& bot)
    {
        std::map<std::uint32_t, std::uint32_t> made;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> const held(bot.reagents.begin(), bot.reagents.end());
        for (auto const& [item, units] : held)
        {
            std::vector<std::pair<std::uint32_t, double>> const yields = bot.crafts->Breaks(item);
            if (!units || yields.empty())
                continue;
            bot.reagents.erase(item);
            _result.reagentsUsed += units;
            _result.items[item].disenchanted += units;
            double expected = 0.0;
            for (auto const& [yield, each] : yields)
                expected += each * units;
            std::pair<std::uint64_t, std::uint64_t> const paid = bot.paid[item];
            bot.paid.erase(item);
            double const copperEach = expected > 0.0 ? static_cast<double>(paid.second) / expected : 0.0;
            for (auto const& [yield, each] : yields)
            {
                double& due = bot.yieldDue[yield];
                double const before = std::floor(each * units);
                due += each * units;
                auto const whole = static_cast<std::uint32_t>(std::floor(due + 1e-9));
                due -= whole;
                if (!whole)
                    continue;
                made[yield] += whole;
                bot.reagents[yield] += whole;
                std::pair<std::uint64_t, std::uint64_t>& cost = bot.paid[yield];
                cost.first += whole;
                cost.second += static_cast<std::uint64_t>(std::llround(copperEach * whole));
                _result.unitsCrafted += _fault == Fault::PartDropped ? static_cast<std::uint64_t>(before) : whole;
                _result.items[yield].crafted += whole;
            }
        }
        return made;
    }

    void Plant(Planted const& planted)
    {
        AuctionIndex::AuctionFacts facts;
        facts.id = ++_lastId;
        facts.item = planted.lot.item;
        facts.count = planted.lot.units;
        facts.startBid = planted.buyout;
        facts.buyout = planted.buyout;
        facts.endTime = static_cast<std::int64_t>(planted.hours) * HOUR_SECONDS;
        facts.houseId = _market.houseId;
        AuctionRules::AskResult ask;
        ask.ask = planted.buyout;
        _house[facts.id] = {facts, planted.seller, 0, ask};
        _book.Add(facts, LevelKindOf(planted.lot.item));
        _endings.push({facts.endTime, facts.id});
        _result.unitsStart += planted.lot.units;
    }

    // The core lists the lot for the ask's duration scaled by the time rate (ExpirySeconds; the simulation's free
    // running time where its config sets one, ListingSeconds) and takes the deposit; the index's hook adds it under its
    // kind and the seller's memory notes it (AuctionVisit.cpp Listed)
    void List(std::uint32_t index, Lot const& lot, AuctionRules::AskResult const& ask, std::int64_t now)
    {
        Bot& bot = _bots[index];
        if (ask.ask < ask.floor || !(ask.floor < AuctionRules::NEVER_LISTS))
            Violate(Invariant::Floor, "item " + std::to_string(lot.item) + " listed at " + std::to_string(ask.ask) +
                                          " under its floor " + std::to_string(ask.floor));
        AuctionIndex::AuctionFacts facts;
        facts.id = ++_lastId;
        facts.item = lot.item;
        facts.count = lot.units;
        facts.startBid = Copper32(ask.startBid);
        facts.buyout = Copper32(ask.ask);
        facts.endTime = now + AuctionRules::ListingSeconds(_market.fees, _market.config, ask.hours);
        _result.longestListing = std::max<std::uint64_t>(_result.longestListing, facts.endTime - now);
        facts.houseId = _market.houseId;
        facts.added = now;
        bool const relist = StepsOf(bot, lot.item, now) != 0;
        bot.money -= ask.deposit;
        if (lot.listed)
            ++_result.secondDeposits;
        _house[facts.id] = {facts, index, ask.deposit, ask, lot.listed + 1, lot.costToMake, lot.forSkill};
        _book.Add(facts, LevelKindOf(lot.item));
        bot.memory.Listed(facts.id, lot.item, now, facts.endTime);
        _endings.push({facts.endTime, facts.id});
        KindTally& tally = Tally(now, lot.item);
        ++(relist ? tally.relists : tally.posts);
        ItemTally& item = _result.items[lot.item];
        ++item.listings;
        ++item.states[Slot(ask.state)];
        if (!item.first)
            item.first = ask;
        ++item.sizes[lot.units];
        item.lowestUnitAsk = std::min<std::uint64_t>(item.lowestUnitAsk, ask.ask / AuctionRules::Units(lot.units));
        ++LevelTally(now, lot.item).listings;
        tally.depositsPaid += ask.deposit;
        ++_result.bandListings[bot.band];
    }

    // PlannerUpkeep.cpp CopperWeightOf: the need factor at the purse now against the bot's reserve (the market's kept
    // copper stands in for upkeep's reserve), neutral traits, the band's top level
    AuctionRules::CopperWeight WeightOf(Bot const& bot) const
    {
        Planner::Snapshot snapshot;
        snapshot.level = static_cast<std::uint8_t>(WorldTravel::LEVEL_BAND_TOP[bot.band]);
        snapshot.money =
            static_cast<std::uint32_t>(std::min<std::uint64_t>(bot.money, std::numeric_limits<std::uint32_t>::max()));
        Planner::Goals::Need const need =
            Planner::Goals::NeedFor(snapshot, Planner::Goals::Weights{}, bot.reserve, EarnOf(bot));
        return {need.exchange, need.factor};
    }

    // A setup's use line holds copper at the reserve's share (built with CopperWeight{}): priced again at the bot's
    // weight now, as PlannerUpkeep.cpp BuyListOf builds it at every visit
    static AuctionRules::BuyLine AtWeight(AuctionRules::BuyLine const& line, AuctionRules::CopperWeight weight)
    {
        double const vendor = line.ceiling.gettingValue;
        return AuctionRules::UseLine(line.item, line.units, static_cast<std::uint32_t>(line.ceiling.worthValue),
                                     vendor > 0.0 ? static_cast<std::uint32_t>(vendor) : 0,
                                     static_cast<std::uint32_t>(line.excessUnitWorth), weight);
    }

    // PlannerUpkeep.cpp BuyListOf: the ladder's bags the index knows that add slots, each by its worth to the bot at
    // its weight, the ceiling at most the price of a vendor that stocks the bag
    void AddBagLines(Bot const& bot, AuctionRules::CopperWeight weight, std::vector<AuctionRules::BuyLine>& lines) const
    {
        WorldTravel::SlotBand const& band = _market.bands[bot.band].slots;
        WorldTravel::SlotRates const rates = WorldTravel::CurrentRates(bot.measure, band);
        for (BagRung const& rung : _market.ladder)
        {
            if (rung.slots <= bot.smallestBag || !_snapshot.Find(rung.item))
                continue;
            std::uint32_t const worth =
                WorldTravel::BagWorth(rates, bot.freeSlots, rung.slots, bot.smallestBag, band.BagHorizonHours);
            if (worth)
                lines.push_back(AuctionRules::BagLine(rung.item, worth, rung.stocked ? rung.buyCopper : 0, weight));
        }
    }

    // The control's fault: the glue hands the rule a copy of the line without its ceiling
    static AuctionRules::BuyLine Unbounded(AuctionRules::BuyLine line)
    {
        line.ceiling.worthValue = static_cast<double>(AuctionRules::MAX_LOT_PRICE) * 4.0;
        line.ceiling.gettingValue = -1.0;
        line.ceiling.factor = 1.0f;
        return line;
    }

    // Economy EC40a: a crafter that buys its sale crafts' inputs does so first at its visit (the town visit's order:
    // buy, craft, post), by the craft source's rule (SaleInputs) over the published snapshot and what it has of each
    // product; each line is decided as any other, one purchase per line and visit. The purchases for a product without
    // asks and a visit whose inputs took more than the share of what the bot could spend are tallied
    void BuyInputs(std::uint32_t index, std::int64_t now)
    {
        Bot& bot = _bots[index];
        if (!bot.crafts)
            return;
        CrafterOwn const own = OwnOf(index, now);
        std::uint64_t const spendable = AuctionRules::Spendable(bot.money, bot.reserve, 0);
        InputPlan const plan = bot.crafts->Inputs(_snapshot, own, spendable);
        for (auto const& [product, reason] : plan.decisions)
        {
            ++_result.inputReasons[Slot(reason)];
            ++_result.items[product].inputReasons[Slot(reason)];
        }
        for (std::uint32_t const item : plan.unoffered)
        {
            ++_result.items[item].unoffered;
            ++_result.inputsUnoffered;
            bool published = false;
            bool since = false;
            for (auto const& [id, auction] : _house)
                if (auction.facts.item == item && auction.facts.buyout && auction.seller != index)
                {
                    published = published || auction.published;
                    since = since || !auction.published;
                }
            _result.unofferedInSnapshotHouse += published ? 1 : 0;
            _result.unofferedListedSince += !published && since ? 1 : 0;
        }
        std::uint64_t const before = bot.money;
        std::uint32_t openBids = AuctionRules::OpenBids(_snapshot, Guid(index));
        std::vector<std::uint32_t> refused;
        for (InputLine const& input : plan.lines)
        {
            if (std::find(bot.inputItems.begin(), bot.inputItems.end(), input.line.item) == bot.inputItems.end())
                bot.inputItems.push_back(input.line.item);
            for (AuctionRules::BuyLine line = input.line; line.units;)
            {
                std::uint32_t const before = UnitsHeld(bot, line.item);
                if (!Decide(index, line, now, openBids, refused))
                    break;
                ++_result.inputPurchases;
                ++HourAt(now).inputPurchases;
                AuctionIndex::ItemEntry const* entry = _snapshot.Find(input.product);
                _result.inputsWithoutAsks += !entry || entry->unmet.Empty() ? 1 : 0;
                std::uint32_t const got = UnitsHeld(bot, line.item) - before;
                if (!bot.townRun || !got)  // a bid brings none yet
                    break;
                line.units -= std::min(got, line.units);
            }
        }
        std::uint64_t const spent = before > bot.money ? before - bot.money : 0;
        _result.inputCopper += spent;
        _result.inputsOverShare +=
            static_cast<double>(spent) > std::floor(SaleInputs::SHARE * static_cast<double>(spendable)) ? 1 : 0;
    }

    // AuctionVisit.cpp BuyNext and AwaitPurchase: the buy list once per visit at the published offers and the bot's
    // weight then, one decision per item, one bag per visit, the purse re-read at every line above the reserve, the
    // house's offers without leaving out the bot's own (the core refuses them); a line the core refused is decided
    // again without the auctions refused on the visit (AH19); a bid the core took counts as open; a buyout is drawn
    // within the buyer's band (EC24). The live visit also leaves out at once a lot gone since the snapshot
    // (AuctionIndex::Gone); the model reads the snapshot alone, so its vanished refusals are the live ones' bound
    void Buy(std::uint32_t index, std::int64_t now)
    {
        Bot& bot = _bots[index];
        if (!bot.laterLines.empty() && static_cast<double>(now) >= bot.laterFrom)
        {
            _result.gearUnitsWanted += GearUnits(bot.laterLines);
            _result.types[Slot(bot.type)].unitsWanted += LineUnits(bot.laterLines);
            bot.lines.insert(bot.lines.end(), bot.laterLines.begin(), bot.laterLines.end());
            bot.laterLines.clear();
        }
        Renew(bot, now);
        if (_fault == Fault::SponsorShutOut && bot.type == BuyerType::Sponsor)
            return;
        AuctionRules::CopperWeight const weight = WeightOf(bot);
        std::vector<AuctionRules::BuyLine> lines;
        for (AuctionRules::BuyLine const& line : bot.lines)
        {
            if (bot.type == BuyerType::Resale)
                lines.push_back(ResaleLine(line));
            else if (bot.townRun && line.owner == AuctionRules::LineOwner::Path)
                lines.push_back(PathAtWeight(line, weight));
            else
                lines.push_back(line.owner == AuctionRules::LineOwner::Use ? AtWeight(line, weight) : line);
        }
        WearBag(bot, now);
        AddBagLines(bot, weight, lines);
        if (_market.pieces && bot.wearsPieces)
            for (AuctionRules::BuyLine const& line : _market.pieces->Lines(_snapshot, PieceBuyerOf(bot, now)))
                lines.push_back(line);
        if (_market.paths)
        {
            auto const held = [&bot](std::uint32_t item) { return HeldOf(bot, item); };
            for (AuctionRules::BuyLine const& line : _market.paths->Lines(bot.band, bot.pathSlot, held))
                lines.push_back(line);
        }
        if (bot.crafts)
            for (AuctionRules::BuyLine const& line : bot.crafts->PathLines(_snapshot))
            {
                if (std::find(bot.inputItems.begin(), bot.inputItems.end(), line.item) == bot.inputItems.end())
                    bot.inputItems.push_back(line.item);
                lines.push_back(line);
            }
        std::vector<AuctionRules::BuyLine> late;
        if (_market.uses && bot.useKind)
        {
            UseUp(bot, now);
            for (UseWant const& want : _market.uses->Wants(
                     *bot.useKind, _snapshot, [&bot](std::uint32_t item) { return HeldOf(bot, item); }, weight,
                     EarnOf(bot)))
                (want.late && _fault != Fault::BuffsFirst ? late : lines).push_back(want.line);
        }
        std::map<std::uint32_t, ScrollSale> const termsBefore = bot.scrollTerms;
        std::uint32_t scroll = 0;
        if (_market.wears && !bot.worn.empty())
        {
            _market.wears->Renew(bot.worn, HoursOf(now), bot.level);
            if (std::optional<ScrollWant> want = _market.wears->Want(_snapshot, WearerOf(index, now)))
            {
                if (_fault == Fault::ShareIgnored)
                    want->line = GearWorth::GearLine(want->line.item, want->worth, 0, weight);
                lines.push_back(want->line);
                scroll = want->line.item;
                NoteTerms(bot, *want, now);
            }
        }
        lines = AuctionRules::BuyList(std::move(lines));
        for (AuctionRules::BuyLine const& line : AuctionRules::BuyList(std::move(late)))
            lines.push_back(line);
        std::uint64_t const guid = Guid(index);
        std::uint32_t openBids = AuctionRules::OpenBids(_snapshot, guid);
        std::vector<std::uint64_t> decided;
        std::vector<std::uint32_t> refused;
        bool bagTaken = false;
        for (AuctionRules::BuyLine const& line : lines)
        {
            std::uint64_t const key = AuctionRules::DecidedKey(line);
            if (std::find(decided.begin(), decided.end(), key) != decided.end())
                continue;
            decided.push_back(key);
            bool const bag = line.owner == AuctionRules::LineOwner::Bag;
            if (bag && bagTaken)
                continue;
            if (!bot.townRun)
            {
                bool const taken = Decide(index, line, now, openBids, refused);
                if (taken && bag)
                    bagTaken = true;
                if (!taken && scroll && line.item == scroll)
                    bot.scrollTerms = termsBefore;  // a bid of an earlier visit is judged by that visit
                continue;
            }
            for (AuctionRules::BuyLine open = line; open.units;)
            {
                std::uint32_t const before = HeldOf(bot, open.item) + UnitsHeld(bot, open.item);
                bool const taken = Decide(index, open, now, openBids, refused);
                std::uint32_t const got = HeldOf(bot, open.item) + UnitsHeld(bot, open.item) - before;
                open.units -= std::min(got, open.units);
                if (!taken || !got || !AuctionRules::ReopensAfterBuyout(open.owner, open.units > 0))
                    break;
            }
        }
    }

    // The units of an item a crafter holds as inputs
    static std::uint32_t UnitsHeld(Bot const& bot, std::uint32_t item)
    {
        auto const found = bot.reagents.find(item);
        return found == bot.reagents.end() ? 0u : found->second;
    }

    // A town run's path line at the bot's weight now, as PlannerUpkeep.cpp BuyListOf builds it at every visit; its
    // worth is what getting a unit otherwise costs at the neutral exchange
    static AuctionRules::BuyLine PathAtWeight(AuctionRules::BuyLine const& line, AuctionRules::CopperWeight weight)
    {
        auto const each = static_cast<std::uint32_t>(line.ceiling.worthValue);
        return AuctionRules::PathLine(line.item, line.units, each, each, weight,
                                      static_cast<std::uint32_t>(line.excessUnitWorth), 0);
    }

    Wearer WearerOf(std::uint32_t index, std::int64_t now) const
    {
        Bot const& bot = _bots[index];
        return {bot.worn,
                static_cast<double>(now) / static_cast<double>(HOUR_SECONDS),
                AuctionRules::Spendable(bot.money, bot.reserve, 0),
                WeightOf(bot),
                Guid(index),
                _market.houseId,
                now,
                _fault == Fault::PresentIgnored,
                bot.level,
                EarnOf(bot)};
    }

    PieceBuyer PieceBuyerOf(Bot const& bot, std::int64_t now) const
    {
        return {bot.gear,
                HoursOf(now),
                bot.level,
                EarnOf(bot),
                AuctionRules::Spendable(bot.money, bot.reserve, 0),
                WeightOf(bot),
                bot.freeSlots,
                bot.smallestBag};
    }

    // Economy 2 ED2b: a bag of a bot that wears pieces lasts the hours its worth counts (SlotBand::BagHorizonHours)
    void WearBag(Bot& bot, std::int64_t now) const
    {
        if (!_market.pieces || !bot.wearsPieces || !bot.smallestBag || _market.ladder.empty() ||
            bot.smallestBag > _market.ladder.back().slots ||
            HoursOf(now) - bot.bagSince < static_cast<double>(_market.bands[bot.band].slots.BagHorizonHours))
            return;
        bot.freeSlots -= std::min(bot.freeSlots, bot.smallestBag);
        bot.smallestBag = 0;
    }

    // A piece of gear bought goes on at once and what it replaces is gone; false: it goes on nobody
    bool PutOnPiece(Bot& bot, std::uint32_t item, std::uint32_t units, std::int64_t now)
    {
        if (!_market.pieces || !bot.wearsPieces)
            return false;
        std::optional<std::size_t> const slot = _market.pieces->SlotFor(item, PieceBuyerOf(bot, now));
        if (!slot)
            return false;
        bot.gear[*slot] = {item, _market.pieces->LevelOf(item), HoursOf(now)};
        _result.unitsUsed += units;
        return true;
    }

    // What a scroll bought at this visit is judged by when it arrives: the time worth's own line with the visit's draw,
    // and the share of the purse
    void NoteTerms(Bot& bot, ScrollWant const& want, std::int64_t now) const
    {
        AuctionRules::CopperWeight const weight = WeightOf(bot);
        double const factor = Draw(bot, now, want.line.item, AuctionRules::DrawSide::Buyer);
        ScrollSale& terms = bot.scrollTerms[want.line.item];
        terms.timePays = AuctionRules::CeilingOf(
            AuctionRules::DrawnLine(GearWorth::GearLine(want.line.item, want.timeWorth, 0, weight), factor));
        terms.share = want.share;
        terms.spendable = AuctionRules::Spendable(bot.money, bot.reserve, 0);
        terms.byShare = want.byShare;
    }

    // A scroll a wearer bought: put on at once where the server's rule puts a held one on
    // (EnchantPieces::ScrollUsesOf), else stock; the other units of its lot are stock too
    void Wear(Bot& bot, std::uint32_t item, std::uint32_t units, std::uint64_t price, std::int64_t now)
    {
        std::uint32_t const index = static_cast<std::uint32_t>(&bot - _bots.data());
        ScrollSale sale = bot.scrollTerms[item];
        sale.price = price;
        _result.scrollsOverBound +=
            static_cast<double>(price) > std::max(static_cast<double>(sale.timePays), sale.share);
        _result.scrollSales.push_back(sale);
        _market.wears->Renew(bot.worn, HoursOf(now), bot.level);
        if (std::optional<PutOn> const on = _market.wears->PieceFor(_snapshot, item, WearerOf(index, now)))
        {
            WornPiece& piece = bot.worn[on->piece];
            if (piece.enchant)
                ++(piece.enchant == on->enchant || piece.score >= on->score ? _result.equalReplaced
                                                                            : _result.weakerReplaced);
            piece.enchant = on->enchant;
            piece.score = on->score;
            ++_result.scrollsWorn;
            ++_result.unitsUsed;
            --units;
        }
        if (units)
            bot.stock.push_back({item, units});
    }

    static std::uint32_t HeldOf(Bot const& bot, std::uint32_t item)
    {
        auto const found = bot.received.find(item);
        return found == bot.received.end() ? 0u : found->second;
    }

    // Economy EC59a: what a bot with use wants used since its last visit, a unit at a time of whatever it holds of the
    // slot; a slot it holds nothing of saves no use up
    void UseUp(Bot& bot, std::int64_t now)
    {
        double const hours = static_cast<double>(now) / static_cast<double>(HOUR_SECONDS);
        double const since = hours - bot.usedUntil;
        bot.usedUntil = hours;
        std::vector<UseRate> const& rates = _market.uses->Rates(*bot.useKind);
        bot.useDue.resize(rates.size(), 0.0);
        for (std::size_t at = 0; at < rates.size(); ++at)
        {
            double& due = bot.useDue[at];
            due += std::max(rates[at].unitsPerHour, 0.0) * since;
            for (std::uint32_t const item : rates[at].items)
            {
                auto const found = bot.received.find(item);
                if (found == bot.received.end())
                    continue;
                auto const used = static_cast<std::uint32_t>(std::min<double>(std::floor(due), found->second));
                found->second -= used;
                bot.owned -= used;
                due -= used;
                _result.unitsUsed += used;
            }
            due = std::min(due, 1.0);
        }
    }

    // The place of a line in the funding order (EC.26), written from the plan, not from the list: healing and the other
    // fight items, bags, path materials, gear; then buffs and coatings; then the inputs to make for sale. The flipper's
    // and the upgrades' lines have no place in it
    int FundingPlace(Bot const& bot, AuctionRules::BuyLine const& line) const
    {
        switch (line.owner)
        {
            case AuctionRules::LineOwner::Use:
                return bot.useKind && _market.uses && _market.uses->Late(*bot.useKind, line.item) ? 5 : 1;
            case AuctionRules::LineOwner::Bag:
                return 2;
            case AuctionRules::LineOwner::Path:
                return 3;
            case AuctionRules::LineOwner::Gear:
                return 4;
            case AuctionRules::LineOwner::SaleInput:
                return 6;
            default:
                return 0;
        }
    }

    // One line until the core takes a purchase or the rule skips: a refusal leaves its auction out and the line is
    // decided again (AuctionVisit.cpp AwaitPurchase, DecideLine); true when a purchase was taken
    bool Decide(std::uint32_t index, AuctionRules::BuyLine const& wanted, std::int64_t now, std::uint32_t& openBids,
                std::vector<std::uint32_t>& refused)
    {
        Bot const& bot = _bots[index];
        AuctionIndex::ItemEntry const* entry = _snapshot.Find(wanted.item);
        AuctionIndex::CurrentOffers const& offers = entry ? entry->offers : _noOffers;
        // The queue rule's buyer (AH10): the units its led bids bring are on their way, and its worth carries its draw;
        // with demand (AH29b) the visit's price limit, drawn once per visit, carries the same draw
        double const factor = Draw(bot, now, wanted.item, AuctionRules::DrawSide::Buyer);
        AuctionRules::BuyLine const line =
            AuctionRules::DrawnLine(AuctionRules::LineAfterBids(wanted, offers, Guid(index)), factor);
        if (!line.units)
            return false;
        AuctionRules::BuyLine const bounded = _fault == Fault::CeilingIgnored ? Unbounded(line) : line;
        std::uint64_t const reference = DemandReference(line.item);
        // The flipper's resale line keeps its ceiling, which follows the price from below (AH.35); the fault decides
        // it as a use line. The tally counts the resale lines a use line's ceiling would answer price for
        bool const resale = line.owner == AuctionRules::LineOwner::Resale;
        AuctionRules::BuyLine asUse = bounded;
        asUse.owner = AuctionRules::LineOwner::Use;
        AuctionRules::BuyLine const& decided = resale && _fault == Fault::ResaleDrawn ? asUse : bounded;
        bool const answers = AuctionRules::AnswersPrice(decided, reference, factor);
        std::uint64_t const limit =
            AuctionRules::DemandLimit(decided, reference, factor, bot.drawId, static_cast<std::uint64_t>(now));
        if (AuctionRules::AnswersPrice(resale ? asUse : bounded, reference, factor))
        {
            bool const drawn = limit < AuctionRules::CeilingOf(bounded);
            if (resale)
                ++(drawn ? _result.resaleDrawn : _result.resaleKept);
            else
                _result.otherDrawn += drawn;
        }
        AuctionRules::BidderKind const kind =
            AuctionRules::BidderOf(bot.drawId, bot.patience, AuctionRules::MoneySense(bot.thrift, bot.thoroughness));
        for (;;)
        {
            AuctionRules::BuyInput buyer;
            buyer.spendable = AuctionRules::Spendable(bot.money, _fault == Fault::KeptIgnored ? 0 : bot.reserve, 0);
            buyer.openBids = openBids;
            buyer.openBidsMax = _market.config.OpenBidsMax;
            buyer.now = now;
            buyer.ownGuid = Guid(index);
            buyer = AuctionRules::BidderBuyer(buyer, kind, line.owner, _market.fees, _market.config);
            if (_fault != Fault::CheapestFirst)
                buyer = AuctionRules::SpreadBuyer(buyer, bot.drawId, static_cast<std::uint64_t>(now), line.item);
            AuctionRules::BuyChoice const choice =
                AuctionRules::ChooseAtVisit(offers, bounded, _market.houseId, refused, buyer, limit);
            if (choice.kind == AuctionRules::BuyKind::Skip)
            {
                ++Tally(now, line.item).skips[Slot(line.owner)][Slot(choice.reason)];
                ++_result.items[line.item].skips[Slot(choice.reason)];
                if (line.owner == AuctionRules::LineOwner::Path)
                    ++_result.items[line.item].pathSkips[bot.band][Slot(choice.reason)];
                if (line.owner == AuctionRules::LineOwner::Bag)
                    ++_result.items[line.item].bagSkips[bot.band][Slot(choice.reason)];
                // EC39's record, as the visit hands it to the index (AuctionVisit.cpp DecideLine): the crafters read it
                if (AuctionRules::IsUnmetAsk(choice, line.owner, false))
                {
                    _book.Ask({line.item, AuctionRules::UnmetLimitEach(AuctionRules::CeilingOf(bounded), limit),
                               line.units, now, _fault == Fault::AskWithoutBuyer ? 0 : Guid(index)});
                    std::int64_t const end = std::max<std::int64_t>(std::llround(_market.hours * HOUR_SECONDS), 1);
                    ++_result.items[line.item].asks[std::min<std::int64_t>(now * 4 / end, 3)];
                    ItemTally& item = _result.items[line.item];
                    bool& asking = item.asked[Guid(index)];
                    if (!asking)
                    {
                        ++item.waits;
                        item.askedSince[Guid(index)] = now;
                    }
                    asking = true;
                }
                return false;
            }
            bool const over = answers && OverLimit(line, choice, limit);
            bool const placed = Place(index, line, choice, now);
            // EC47, as the visit notes it (AuctionVisit.cpp AwaitPurchase): the purchase ends the buyer's ask
            if (placed && _fault != Fault::ServedKept)
                _book.Served(line.item, Guid(index));
            if (placed)
                if (auto const asked = _result.items.find(line.item); asked != _result.items.end())
                    if (auto const buyer = asked->second.asked.find(Guid(index)); buyer != asked->second.asked.end())
                    {
                        if (buyer->second)
                            asked->second.waited += HoursOf(now - asked->second.askedSince.at(Guid(index)));
                        buyer->second = false;
                    }
            if (placed)
            {
                if (int const place = FundingPlace(bot, line))
                {
                    _result.outOfOrder += place < _funded ? 1 : 0;
                    _funded = std::max(_funded, place);
                }
                _result.demandPaid += answers;
                _result.demandOver += over;
                if (bot.type != BuyerType::Resale && line.owner == AuctionRules::LineOwner::Use)
                {
                    ++_result.usePaid;
                    _result.useOverWorth +=
                        OverLimit(line, choice, static_cast<std::uint64_t>(std::llround(line.ceiling.worthValue)));
                }
                if (choice.kind == AuctionRules::BuyKind::Bid)
                    ++_result.bidsByKind[Slot(kind)];
            }
            if (line.owner == AuctionRules::LineOwner::Path)
            {
                ItemTally& item = _result.items[line.item];
                ++(placed ? item.pathPlaced : item.pathRefused)[bot.band];
            }
            if (placed)
            {
                if (choice.kind == AuctionRules::BuyKind::Bid)
                    ++openBids;
                return true;
            }
            if (_fault == Fault::RefusedLineDropped)
                return false;
            refused.push_back(choice.auctionId);
        }
    }

    bool Refuse(std::int64_t now, std::uint32_t item, Refusal refusal)
    {
        ++Tally(now, item).refused[Slot(refusal)];
        return false;
    }

    // The core's bid handler (AuctionHouseHandler.cpp HandleAuctionPlaceBid): refused when the auction left the house,
    // is the bot's own, the price is under the next bid and not the buyout, or the purse lacks it; a leader pays the
    // raise, an outbid bidder gets its bid back (the core mails it), a price at the buyout ends it as a sale
    bool Place(std::uint32_t index, AuctionRules::BuyLine const& line, AuctionRules::BuyChoice const& choice,
               std::int64_t now)
    {
        Bot& bot = _bots[index];
        auto const found = _house.find(choice.auctionId);
        if (found == _house.end())
            return Refuse(now, line.item, Refusal::Vanished);
        Auction& auction = found->second;
        if (auction.seller == index)
            return Refuse(now, line.item, Refusal::Own);
        std::uint64_t const price = choice.price;
        bool const buyout = auction.facts.buyout && price >= auction.facts.buyout;
        if (!buyout && price < AuctionRules::NextBid(auction.facts))
            return Refuse(now, line.item, Refusal::Outbid);
        std::uint64_t const guid = Guid(index);
        bool const leads = auction.facts.bidder == guid;
        std::uint64_t const due = leads ? price - auction.facts.bid : price;
        if (bot.money < due)
            return Refuse(now, line.item, Refusal::Money);
        AuctionRules::OfferInput const offer{auction.facts, line.units, line.excessUnitWorth};
        if (AuctionRules::LineCost(offer, price) > AuctionRules::CeilingOf(line) * AuctionRules::Covered(offer))
            Violate(Invariant::Ceiling, "item " + std::to_string(line.item) + " " +
                                            std::string(AuctionRules::OwnerWord(line.owner)) + " line paid " +
                                            std::to_string(price) + " over its ceiling " +
                                            std::to_string(AuctionRules::CeilingOf(line)) + " per unit");
        bot.money -= due;
        if (bot.money < bot.reserve)
            Violate(Invariant::Kept, "item " + std::to_string(line.item) + " paid " + std::to_string(due) +
                                         " and left " + std::to_string(bot.money) + " under the kept " +
                                         std::to_string(bot.reserve));
        if (!leads && auction.facts.bidder)
            _bots[BotOf(auction.facts.bidder)].money += auction.facts.bid;
        auction.facts.bid = Copper32(price);
        auction.facts.bidder = guid;
        KindTally& tally = Tally(now, line.item);
        if (buyout)
        {
            ++tally.buyouts;
            Sell(choice.auctionId, now);
        }
        else
            ++tally.bids;
        return true;
    }

    // A sale at the auction's bid (the core sets the bid to the buyout): the seller gets the bid and the deposit less
    // the cut, the buyer the lot; the index's hooks record the sale and remove it (AuctionVisit.cpp Sold)
    void Sell(std::uint32_t id, std::int64_t now)
    {
        auto const found = _house.find(id);
        Auction const auction = found->second;
        _house.erase(found);
        std::uint32_t const price = auction.facts.bid;
        std::uint32_t const cut = AuctionRules::Cut(_market.fees, price);
        Bot& seller = _bots[auction.seller];
        seller.money += static_cast<std::uint64_t>(price) + auction.deposit - (_fault == Fault::CutNotPaid ? 0 : cut);
        auto const counted = static_cast<std::uint64_t>(static_cast<double>(price - cut) * seller.salesStandFor);
        Earn(seller, counted, static_cast<double>(now));
        _result.groupGold[seller.group].sales += counted;
        _feesKept += cut;
        _book.Sale(auction.facts, now);
        _book.Remove(id);
        seller.memory.Sold(id, auction.facts.item, _market.config.RelistLimit);
        Bot& buyer = _bots[BotOf(auction.facts.bidder)];
        if (buyer.buysInputs &&
            std::find(buyer.inputItems.begin(), buyer.inputItems.end(), auction.facts.item) != buyer.inputItems.end())
        {
            std::pair<std::uint64_t, std::uint64_t>& paid = buyer.paid[auction.facts.item];
            paid.first += AuctionRules::Units(auction.facts.count);
            paid.second += price;
        }
        HourAt(now).saleUnits[auction.facts.item] += AuctionRules::Units(auction.facts.count);
        HourAt(now).saleCopper[auction.facts.item] += price;
        ++_result.bandBuys[buyer.band];
        TypeTally& type = _result.types[Slot(buyer.type)];
        ++type.purchases;
        type.unitsBought += AuctionRules::Units(auction.facts.count);
        if (_market.wears && buyer.scrollTerms.count(auction.facts.item))
            Wear(buyer, auction.facts.item, auction.facts.count, price, now);
        else if (PutOnPiece(buyer, auction.facts.item, auction.facts.count, now))
        {
            auto& [pieces, copper] = _result.piecesOf[BotOf(auction.facts.bidder)];
            pieces += AuctionRules::Units(auction.facts.count);
            copper += price;
        }
        else
        {
            std::uint32_t const bag = buyer.smallestBag;
            Deliver(buyer, auction.facts.item, auction.facts.count);
            if (buyer.smallestBag != bag)
                buyer.bagSince = HoursOf(now);
        }
        KindTally& tally = Tally(now, auction.facts.item);
        ++tally.sales;
        tally.gold += price;
        ++_result.items[auction.facts.item].sales;
        ++_result.items[auction.facts.item].bandSales[buyer.band];
        if (AuctionIndex::ItemEntry const* entry = _snapshot.Find(auction.facts.item);
            entry && entry->typical.unitPrice)
            _result.items[auction.facts.item].saleOverTypical.push_back(
                static_cast<float>(static_cast<double>(price) / AuctionRules::Units(auction.facts.count) /
                                   static_cast<double>(entry->typical.unitPrice)));
        ++HourAt(now).sales[auction.facts.item];
        ++LevelTally(now, auction.facts.item).sales;
        tally.cuts += cut;
    }

    // An unsold end: the house keeps the deposit, the lot goes back to the seller (the core mails it), the hooks
    // record the expiry and remove it (AuctionVisit.cpp Expired); with the unsold reaction (AH28b) the seller's choice
    void Expire(std::uint32_t id, std::int64_t now)
    {
        auto const found = _house.find(id);
        Auction const auction = found->second;
        _house.erase(found);
        _feesKept += auction.deposit;
        _book.Expire(auction.facts);
        _book.Remove(id);
        Bot& seller = _bots[auction.seller];
        Step(seller, auction.facts.item, now);
        seller.memory.Expired(id, auction.facts.item);
        Lot const lot{auction.facts.item, auction.facts.count, auction.listed, auction.costToMake, auction.forSkill};
        if (!Unsold(seller, lot, id, now))
            seller.stock.push_back(lot);
        KindTally& tally = Tally(now, auction.facts.item);
        ++tally.expiries;
        tally.depositsLost += auction.deposit;
        Away(seller, now);
    }

    // The buyer receives the lot: its lines of the item shrink by the units; a bag that adds slots replaces the
    // smallest one (assumed: the other bags are not smaller; equipping is the engine's); a bot that resells carries
    // the lot as stock, a lot of its own it has not listed yet
    void Deliver(Bot& bot, std::uint32_t item, std::uint32_t units)
    {
        if (bot.Resells())
            bot.stock.push_back({item, units});
        else if (bot.buysInputs &&
                 std::find(bot.inputItems.begin(), bot.inputItems.end(), item) != bot.inputItems.end())
        {
            bot.reagents[item] += units;
            _result.inputUnits += units;
        }
        else
        {
            bot.owned += units;
            bot.received[item] += units;
        }
        std::uint32_t left = units;
        for (AuctionRules::BuyLine& line : bot.lines)
        {
            if (line.item != item || !left)
                continue;
            std::uint32_t const taken = std::min(left, line.units);
            line.units -= taken;
            left -= taken;
        }
        std::erase_if(bot.lines, [](AuctionRules::BuyLine const& line) { return !line.units; });
        for (BagRung const& rung : _market.ladder)
            if (rung.item == item && rung.slots > bot.smallestBag)
            {
                bot.freeSlots += rung.slots - bot.smallestBag;
                bot.smallestBag = rung.slots;
            }
    }

    // The core's expiry pass: an auction at its end is a sale when it has a bidder, else an expiry
    void Settle(std::int64_t now)
    {
        while (!_endings.empty() && _endings.top().first <= now)
        {
            std::uint32_t const id = _endings.top().second;
            _endings.pop();
            auto const found = _house.find(id);
            if (found == _house.end())
                continue;
            if (found->second.facts.bidder)
            {
                ++Tally(now, found->second.facts.item).won;
                Sell(id, now);
                continue;
            }
            if (_fault == Fault::ExpirySkipped)
                continue;
            Expire(id, now);
        }
    }

    // AuctionIndex.cpp Publish: the alive auctions' bid and bidder, the standing prices (AH8), the history's window, a
    // new snapshot; and the listing hours of the lots standing for the model time since the last publication (the
    // server's own from AH6)
    void Publish(std::int64_t now)
    {
        _book.Refresh(
            [this](AuctionIndex::OfferLine& line)
            {
                auto const found = _house.find(line.id);
                if (found == _house.end())
                    return false;
                line.bid = found->second.facts.bid;
                line.bidder = found->second.facts.bidder;
                return true;
            });
        std::int64_t const window =
            static_cast<std::int64_t>(_market.config.HistoryDays) * AuctionIndex::SECONDS_PER_DAY;
        _book.TakeStanding(now, static_cast<std::int64_t>(_market.config.StandingSeconds));
        _book.Prune(now, window);
        _book.AccrueListingHours(now, now - _publishedAt, window);
        _publishedAt = now;
        _snapshot = AuctionIndex::Snapshot{};
        _book.Fill(_snapshot, now, window);
        for (auto& [id, auction] : _house)
            auction.published = true;
        _snapshot.sequence = ++_result.publishes;
    }

    void WeighPaths()
    {
        if (_market.paths)
            _market.paths->Weigh(_snapshot);
    }

    // The next lower ask under the lot's: the queue rule's copper under a level (AH10)
    std::uint64_t UnderAsk(AuctionIndex::AuctionFacts const& facts) const
    {
        std::uint32_t const units = AuctionRules::Units(facts.count);
        std::uint32_t const unit = facts.buyout / units;
        return static_cast<std::uint64_t>(unit ? unit - 1 : 0) * units;
    }

    void Standing(std::int64_t hour)
    {
        HourTally& tally = _result.hours[std::min(static_cast<std::size_t>(hour), _result.hours.size() - 1)];
        for (Bot const& bot : _bots)
        {
            tally.crafterGold += bot.buysInputs ? bot.money : 0;
            if (bot.buysInputs)
                for (Lot const& lot : bot.stock)
                    tally.own[lot.item] += lot.units;
        }
        if (_market.measuresRates && hour % 24 == 23)
        {
            std::map<std::uint32_t, std::vector<double>> rates;
            for (Bot const& bot : _bots)
                rates[bot.group].push_back(EarnOf(bot));
            _result.dayRates.emplace_back();
            for (auto& [group, values] : rates)
            {
                std::sort(values.begin(), values.end());
                _result.dayRates.back()[group] = values[(values.size() - 1) / 2];
            }
        }
        std::map<std::uint32_t, std::vector<std::uint32_t>> unitAsks;
        std::map<std::uint32_t, std::uint64_t> atFloor;
        for (auto const& [id, auction] : _house)
        {
            if (auction.ask.floor && auction.facts.buyout && UnderAsk(auction.facts) < auction.ask.floor)
                ++atFloor[auction.facts.item];
            ++tally.kinds[ClassOf(auction.facts.item)].standing;
            ++tally.levelKinds[LevelKindOf(auction.facts.item).code].standing;
            if (auction.seller < _bots.size() && _bots[auction.seller].buysInputs)
                tally.own[auction.facts.item] += AuctionRules::Units(auction.facts.count);
            if (auction.facts.buyout)
                unitAsks[auction.facts.item].push_back(auction.facts.buyout / AuctionRules::Units(auction.facts.count));
        }
        for (auto& [item, asks] : unitAsks)
        {
            std::sort(asks.begin(), asks.end());
            AskSpread& spread = tally.asks[item];
            spread.lots = asks.size();
            spread.distinct = static_cast<std::uint64_t>(std::unique(asks.begin(), asks.end()) - asks.begin());
            spread.lowest = asks.front();
            spread.highest = asks[spread.distinct - 1];
            spread.atFloor = atFloor[item];
        }
        for (auto const& [item, goods] : _goods)
        {
            AuctionIndex::ItemEntry const* entry = _snapshot.Find(item);
            if (entry && entry->typical.unitPrice)
                tally.prices[item] = {entry->typical.unitPrice, entry->typical.basis};
            if (!entry || !entry->unmet.asks)
                continue;
            tally.unmet[item] = entry->unmet.asks;
            if (::Market::OpenAskedUnits(*entry) && entry->offers.units >= entry->unmet.units)
                tally.openBesideStock.insert(item);
            if (auto const asked = _result.items.find(item); asked != _result.items.end())
                tally.asking[item] =
                    static_cast<std::uint32_t>(std::count_if(asked->second.asked.begin(), asked->second.asked.end(),
                                                             [](auto const& buyer) { return buyer.second; }));
        }
    }

    // The invariants over the whole market after a settlement
    void Audit(std::int64_t settled)
    {
        std::uint64_t escrow = 0;
        std::uint64_t deposits = 0;
        std::uint64_t listed = 0;
        for (auto const& [id, auction] : _house)
        {
            if (auction.facts.endTime <= settled)
                Violate(Invariant::Ends, "auction " + std::to_string(id) + " ended at " +
                                             std::to_string(auction.facts.endTime) + " s and stands at " +
                                             std::to_string(settled) + " s");
            escrow += auction.facts.bidder ? auction.facts.bid : 0;
            deposits += auction.deposit;
            listed += auction.facts.count;
        }
        std::uint64_t purses = 0;
        std::uint64_t carried = 0;
        std::uint64_t owned = 0;
        for (Bot const& bot : _bots)
        {
            purses += bot.money;
            owned += bot.owned;
            for (auto const& [item, units] : bot.reagents)
                carried += units;
            for (Lot const& lot : bot.stock)
                carried += lot.units;
            for (Lot const& lot : bot.bank)
                carried += lot.units;
        }
        std::uint64_t const held = purses + escrow + deposits + _feesKept + _result.spent;
        std::uint64_t const entered = _result.moneyStart + _result.injected + _result.vendorIncome;
        if (held != entered)
            Violate(Invariant::Copper, "at " + std::to_string(settled) + " s the market holds " + std::to_string(held) +
                                           " copper of " + std::to_string(entered));
        std::uint64_t const gone = _result.unitsVendored + _result.unitsUsed + _result.reagentsUsed;
        if (carried + listed + owned + gone != _result.unitsStart + _result.unitsCome + _result.unitsCrafted)
            Violate(Invariant::Items,
                    "at " + std::to_string(settled) + " s " + std::to_string(carried + listed + owned + gone) +
                        " units of " + std::to_string(_result.unitsStart + _result.unitsCome + _result.unitsCrafted));
    }

    Market const& _market;
    Fault _fault;
    int _funded{0};  // the visit's latest place in the funding order that took a purchase (EC59a)
    std::mt19937 _rng;
    std::unordered_map<std::uint32_t, Goods> _goods;
    Goods _unknown;
    AuctionIndex::CurrentOffers const _noOffers;
    std::vector<Bot> _bots;
    std::unordered_map<std::uint32_t, Auction> _house;
    AuctionIndex::Book _book;
    AuctionIndex::Snapshot _snapshot;
    std::int64_t _publishedAt{0};  // the last publication, model seconds
    std::priority_queue<Event, std::vector<Event>, std::greater<Event>> _events;
    std::priority_queue<Ending, std::vector<Ending>, std::greater<Ending>> _endings;
    std::uint64_t _order{0};
    std::uint32_t _lastId{0};
    std::uint64_t _feesKept{0};  // cuts and lost deposits
    double _end{0.0};
    std::vector<Shock> _shocks;  // by time
    std::size_t _nextShock{0};
    Result _result;
};
}  // namespace MarketSim

#endif
