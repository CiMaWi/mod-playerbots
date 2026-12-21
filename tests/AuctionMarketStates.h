/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AUCTIONMARKETSTATES_H
#define _PLAYERBOT_AUCTIONMARKETSTATES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AuctionMarketSim.h"
#include "MarketRules.h"
#include "RecipeIndex.h"
#include "SkillPathRules.h"
#include "TraitRules.h"

// The invented markets of the auction market simulation (auction house round 2 AH21, PLAN 3.12): a market by its
// state (the units that come by against the units the lines want: scarce, balanced, glut), by its buyers' wealth
// (flush or poor against their reserve), an empty world, and two shocks (a scripted player buys a shelf empty; a flood
// of one good). The clock's rate, the visits per hour and the assumed buyers (AH.27: sponsor, bought profession,
// resale) are parameters. No number comes from a night: every number here is an assumption [E] of the model's inputs,
// named in the print; the rules stay the headers' (R4). Demand renews at a rate (MarketSim::Renewal) so a market can
// stay steady; the supply is set from that demand by the state's ratio.
namespace MarketStates
{
enum class Supply : std::uint8_t
{
    Scarce,
    Balanced,
    Glut
};
constexpr std::array<std::string_view, 3> SUPPLY_WORDS = {"scarce", "balanced", "glut"};
constexpr std::array<double, 3> SUPPLY_RATIOS = {0.5, 1.0, 2.0};  // [E] units that come by per unit wanted

enum class Wealth : std::uint8_t
{
    Flush,
    Poor
};

enum class ShockKind : std::uint8_t
{
    None,
    ShelfBuy,
    Flood
};

// The price history the typical price reads (AuctionConfig Market.HistoryDays): a sale leaves it after the window and
// weighs half after half of it
inline double const WINDOW_HOURS = AuctionConfig{}.HistoryDays * 24.0;

// [E] At 0.1 visits per bot hour a buyer lacks about one lot at a visit: the material's use (1 unit an hour) over ten
// hours is its lot of 10, the consumable's (0.5 an hour) its lot of 5; gear is bought one piece at a time. At 1 visit
// an hour a flush buyer lacking one unit takes a whole lot (the server's own ChooseLine does the same), so every visit
// overbuys and the market has no settled state (AH21 review).
constexpr double VISITS_PER_HOUR = 0.1;
// [E] Three price windows: the late quarter's prices (the last 126 h) read sales from hour 210 on, after the opening
// (asks at the reference value, an empty history) and after a shock at hour 168 and its lots' listings (first
// listing and relist, 36 h at the clock rate 0.5) have left the window.
constexpr double RUN_HOURS = 504.0;

// The assumed buyers, as bits of Params::buyers
constexpr std::uint32_t BUYER_SPONSOR = 1;
constexpr std::uint32_t BUYER_PROFESSION = 2;
constexpr std::uint32_t BUYER_RESALE = 4;
constexpr std::array<std::pair<std::string_view, std::uint32_t>, 3> BUYER_BITS = {
    {{"sponsor", BUYER_SPONSOR}, {"bought-profession", BUYER_PROFESSION}, {"resale", BUYER_RESALE}}};

constexpr std::uint32_t PROPOSAL_DRAW = 10;  // [E] the proposal's belief draw, percent; its size is asked at the gate

// The queue rule's alternatives a market runs under (AH10), set in the market's AuctionConfig fields the simulation
// alone sets (no server option); the defaults are the proposal's
struct Arm
{
    bool bidByWorth{true};
    std::uint32_t drawPercent{PROPOSAL_DRAW};
    std::array<std::uint32_t, 3> runningSeconds{};  // 0: nominal x the clock rate
    AuctionImperfection imperfect{};                // the imperfect actors' switches (AH26 to AH30)
    double demandAnchor{1.0};   // the reference value demand reads, a share of the goods' (AH29b's arms: 0.8, 1, 1.2)
    double depositRate{1.0};    // Rate.Auction.Deposit (AH30's arms: 1, 1/2, 1/6)
    bool nominalChance{false};  // the starting sale chance in nominal hours: its even odds scaled by the clock rate
    // The material's reference value its sellers read, a share of the goods' (AH14b's cold starts: 4, 1/4)
    double sellerReference{1.0};
};

// The imperfect actors' switches by their command-line names (--estimate); each step adds the rows of its own
constexpr std::array<std::pair<std::string_view, bool AuctionImperfection::*>, 16> IMPERFECTIONS{{
    {"estimate", &AuctionImperfection::Estimate},
    {"memories", &AuctionImperfection::Memories},
    {"undercut", &AuctionImperfection::Undercut},
    {"habits", &AuctionImperfection::Habits},
    {"non-readers", &AuctionImperfection::NonReaders},
    {"speculation", &AuctionImperfection::Speculation},
    {"reserve", &AuctionImperfection::Reserve},
    {"margin", &AuctionImperfection::Margin},
    {"length", &AuctionImperfection::Length},
    {"way-back", &AuctionImperfection::WayBack},
    {"unsold", &AuctionImperfection::Unsold},
    {"holders", &AuctionImperfection::Holders},
    {"lot-sizes", &AuctionImperfection::LotSizes},
    {"mark-up", &AuctionImperfection::MarkUp},
    {"demand", &AuctionImperfection::Demand},
    {"bidders", &AuctionImperfection::Bidders},
}};

inline bool AnyOn(AuctionImperfection const& imperfect)
{
    return std::any_of(IMPERFECTIONS.begin(), IMPERFECTIONS.end(),
                       [&imperfect](auto const& row) { return imperfect.*row.second; });
}

constexpr Arm PROPOSAL{};

struct Params
{
    Supply supply{Supply::Balanced};
    Wealth wealth{Wealth::Flush};
    bool fresh{false};  // an empty world: level-band-0 bots with no gold who all gather and buy (DP.16)
    ShockKind shock{ShockKind::None};
    double clockRate{0.5};  // [E] Rate.Auction.Time: a 24 h listing stands 12 h, so lots end and relist in a run
    double visitsPerHour{VISITS_PER_HOUR};
    std::uint32_t buyers{0};
    double hours{RUN_HOURS};
    Arm arm{};
    std::optional<std::uint32_t> flippers{};  // resale buyers where BUYER_RESALE is set; none: ASSUMED_EACH
};

// The command line's changes to a preset's parameters
struct Overrides
{
    std::optional<double> clockRate;
    std::optional<double> visitsPerHour;
    std::optional<std::uint32_t> buyers;
    std::optional<bool> bidByWorth;
    std::optional<std::uint32_t> drawPercent;
    std::optional<std::array<std::uint32_t, 3>> runningSeconds;
    std::optional<std::uint32_t> flippers;  // resale buyers in every market; 0 none
    AuctionImperfection imperfect{};        // the switches turned on
    std::optional<double> demandAnchor;     // demand's anchor, a share of the reference value
    std::optional<double> depositRate;
    bool nominalChance{false};
    std::optional<double> sellerReference;  // the material's sellers' reference value, a share of the goods'

    bool Any() const
    {
        return clockRate || visitsPerHour || buyers || bidByWorth || drawPercent || runningSeconds || flippers ||
               demandAnchor || depositRate || nominalChance || sellerReference || AnyOn(imperfect);
    }
};

struct StatePreset
{
    std::string_view name;
    std::string_view what;
    Params params;
};

constexpr std::uint32_t ALL_BUYERS = BUYER_SPONSOR | BUYER_PROFESSION | BUYER_RESALE;

inline std::array<StatePreset, 10> const STATE_PRESETS = {
    {{"scarce-flush", "half the units the lines want come by; flush buyers", {Supply::Scarce, Wealth::Flush}},
     {"scarce-poor", "half the units the lines want come by; poor buyers", {Supply::Scarce, Wealth::Poor}},
     {"balanced-flush", "as many units come by as the lines want; flush buyers", {Supply::Balanced, Wealth::Flush}},
     {"balanced-poor", "as many units come by as the lines want; poor buyers", {Supply::Balanced, Wealth::Poor}},
     {"glut-flush", "twice the units the lines want come by; flush buyers", {Supply::Glut, Wealth::Flush}},
     {"glut-poor", "twice the units the lines want come by; poor buyers", {Supply::Glut, Wealth::Poor}},
     {"buyer-types",
      "balanced-flush with every assumed buyer: sponsor, bought profession, resale",
      {Supply::Balanced, Wealth::Flush, false, ShockKind::None, 0.5, VISITS_PER_HOUR, ALL_BUYERS}},
     {"fresh-world",
      "an empty house, no records; level-band-0 bots with no gold who gather and buy",
      {Supply::Balanced, Wealth::Poor, true}},
     {"shock-buyout",
      "balanced-flush (lots stand on its shelf and no surplus refills it at once, unlike a glut's); a scripted player "
      "buys the material's shelf empty and lists it again",
      {Supply::Balanced, Wealth::Flush, false, ShockKind::ShelfBuy}},
     {"shock-flood",
      "balanced-flush; a flood of the material comes to the sellers",
      {Supply::Balanced, Wealth::Flush, false, ShockKind::Flood}}}};

// ---- the invented goods ([E]: none is a real item; a reference value four times the sell price) ----
constexpr std::uint32_t MATERIAL = 3001;   // a trade good in stacks
constexpr std::uint32_t USE_ITEM = 3002;   // a consumable a bot uses up
constexpr std::uint32_t GEAR_ITEM = 3003;  // a piece of armour, one of a kind
struct Good
{
    MarketSim::Goods goods;
    std::uint32_t lotUnits;   // units of a lot that comes by
    std::uint32_t lineUnits;  // the units a buyer keeps on hand
    double ratePerBuyer;      // units a plain buyer uses per hour
    double worthShare;        // a buyer's worth per unit over the reference value
};
inline std::array<Good, 3> const GOODS = {{{{MATERIAL, 7, 1, 100, 400, 0, 10}, 10, 10, 1.0, 1.5},
                                           {{USE_ITEM, 0, 1, 25, 100, 5, 15}, 5, 5, 0.5, 1.5},
                                           {{GEAR_ITEM, 4, 2, 1500, 6000, 10, 15}, 1, 1, 0.02, 1.5}}};

// ---- the bots ([E] all) ----
constexpr std::uint8_t SELLER_BAND = 0;
constexpr std::uint8_t BUYER_BAND = 1;
constexpr std::uint8_t PROFESSION_BAND = 2;
constexpr std::uint8_t RESALE_BAND = 3;  // the resale buyers and the scripted player
constexpr std::uint8_t SPONSOR_BAND = 4;
constexpr std::uint32_t SELLERS = 10;
constexpr std::uint32_t BUYERS = 20;
constexpr std::uint32_t FRESH_BOTS = 30;
constexpr std::uint32_t ASSUMED_EACH = 2;  // bots of each assumed buyer type: the greediest few
constexpr std::uint64_t RESERVE = 20000;
constexpr std::uint64_t FLUSH_MONEY = 10 * RESERVE;
constexpr std::uint64_t POOR_MONEY = RESERVE + RESERVE / 10;
constexpr double FLUSH_INCOME = 2000.0;  // copper per bot hour
constexpr double POOR_INCOME = 200.0;
constexpr std::uint64_t SELLER_MONEY = 20000;  // for the deposits
constexpr double FRESH_INCOME = 100.0;
constexpr double PATH_PRICE_SHARE = 2.0;  // a bought profession's path counts the material at twice its reference
constexpr double PROFESSION_RATE = 2.0;   // material units per hour a bought profession's path uses
constexpr double RESALE_RATE = 5.0;       // material units per hour a resale buyer looks for
constexpr double SHOCK_HOUR = 168.0;      // one price window: the opening has left the history
constexpr double RELIST_FACTOR = 2.0;     // the scripted player's ask over the price it paid
constexpr double LATE_SHARE = 0.25;       // [E] the run's last quarter: the price a market has settled at
// The shocks' size (AH21c: a flood of 500 units against the ~3400 the buyers use in a price window moved nothing): a
// flood brings one price window's use of the material, what the typical price's window holds; a shelf buy buys the
// shelf empty at every round from the shock until the window the late quarter's price reads begins, so its own
// purchases have left that window
inline double ShelfBuyHours(double runHours)
{
    return std::max(0.0, runHours * (1.0 - LATE_SHARE) - WINDOW_HOURS - SHOCK_HOUR);
}
constexpr std::uint64_t SCRIPTED_MONEY = 100000000;

inline MarketSim::Renewal RenewalOf(AuctionRules::BuyLine line, double unitsPerHour) { return {line, unitsPerHour}; }

// A plain buyer's need of a good: an item use line at the neutral exchange (AtWeight prices it at the bot's weight at
// each visit); gear a gear line at its worth
inline MarketSim::Renewal NeedOf(Good const& good, double rate)
{
    auto const worth = static_cast<std::uint32_t>(static_cast<double>(good.goods.reference) * good.worthShare);
    if (good.goods.classId == 4)
        return RenewalOf(AuctionRules::LineOf(AuctionRules::LineOwner::Gear, good.goods.item, good.lineUnits, worth,
                                              -1.0, 1.0f, good.goods.sellPrice),
                         rate);
    return RenewalOf(AuctionRules::UseLine(good.goods.item, good.lineUnits, worth, 0, good.goods.sellPrice, {}), rate);
}

inline MarketSim::BotSetup BotOf(MarketSim::BuyerType type, std::uint8_t band, std::uint64_t money,
                                 std::uint64_t reserve)
{
    MarketSim::BotSetup bot;
    bot.type = type;
    bot.band = band;
    bot.money = money;
    bot.reserve = reserve;
    bot.freeSlots = 16;
    bot.smallestBag = 16;
    return bot;
}

inline Params Applied(Params params, Overrides const& overrides)
{
    params.clockRate = overrides.clockRate.value_or(params.clockRate);
    params.visitsPerHour = overrides.visitsPerHour.value_or(params.visitsPerHour);
    params.buyers = overrides.buyers.value_or(params.buyers);
    params.arm.bidByWorth = overrides.bidByWorth.value_or(params.arm.bidByWorth);
    params.arm.drawPercent = overrides.drawPercent.value_or(params.arm.drawPercent);
    params.arm.runningSeconds = overrides.runningSeconds.value_or(params.arm.runningSeconds);
    params.arm.demandAnchor = overrides.demandAnchor.value_or(params.arm.demandAnchor);
    params.arm.depositRate = overrides.depositRate.value_or(params.arm.depositRate);
    params.arm.nominalChance = params.arm.nominalChance || overrides.nominalChance;
    params.arm.sellerReference = overrides.sellerReference.value_or(params.arm.sellerReference);
    for (auto const& [name, on] : IMPERFECTIONS)
        if (overrides.imperfect.*on)
            params.arm.imperfect.*on = true;
    if (overrides.flippers)
    {
        params.flippers = overrides.flippers;
        params.buyers = *overrides.flippers ? params.buyers | BUYER_RESALE : params.buyers & ~BUYER_RESALE;
    }
    return params;
}

// The arm's fee and chance terms at a clock rate: the deposit's rate and, with the starting sale chance in nominal
// hours, its even odds at the hours a listing runs (StartRate reads running hours: 24 nominal hours run 4 at 1/6)
inline void ApplyTerms(MarketSim::Market& market, Arm const& arm, double clockRate)
{
    market.fees.rates.deposit = static_cast<float>(arm.depositRate);
    if (arm.nominalChance)
        market.config.ChanceEvenHours = AuctionRules::NominalEvenHours(AuctionConfig{}.ChanceEvenHours, clockRate);
}

inline MarketSim::Market StateMarket(Params const& params, std::uint32_t seed)
{
    MarketSim::Market market;
    market.seed = seed;
    market.hours = params.hours;
    market.fees.rates.time = static_cast<float>(params.clockRate);
    market.config.BidByWorth = params.arm.bidByWorth;
    market.config.DrawPercent = params.arm.drawPercent;
    market.config.RunningSeconds = params.arm.runningSeconds;
    market.config.Imperfect = params.arm.imperfect;
    market.demandAnchor = params.arm.demandAnchor;
    market.sellerReference[MATERIAL] = params.arm.sellerReference;
    ApplyTerms(market, params.arm, params.clockRate);
    for (Good const& good : GOODS)
        market.goods.push_back(good.goods);
    for (std::size_t band = 0; band < market.bands.size(); ++band)
    {
        market.bands[band].slots = WorldTravel::DEFAULT_SLOT_BANDS[band];
        market.bands[band].visitsPerHour = params.visitsPerHour;
    }
    bool const flush = params.wealth == Wealth::Flush;
    // The demand per good, units per hour, of the bots that use what they buy (resale passes it on)
    std::array<double, GOODS.size()> demand{};
    auto const wants = [&demand](MarketSim::BotSetup& bot, std::size_t good, MarketSim::Renewal const& renewal)
    {
        bot.renewals.push_back(renewal);
        demand[good] += renewal.unitsPerHour;
    };
    std::uint32_t sellers = SELLERS;
    if (params.fresh)
    {
        sellers = FRESH_BOTS;
        market.bands[SELLER_BAND].incomePerHour = FRESH_INCOME;
        for (std::uint32_t index = 0; index < FRESH_BOTS; ++index)
        {
            MarketSim::BotSetup bot = BotOf(MarketSim::BuyerType::Plain, SELLER_BAND, 0, 0);
            for (std::size_t good = 0; good < GOODS.size(); ++good)
                wants(bot, good, NeedOf(GOODS[good], GOODS[good].ratePerBuyer * BUYERS / FRESH_BOTS));
            market.bots.push_back(bot);
        }
    }
    else
    {
        for (std::uint32_t index = 0; index < SELLERS; ++index)
            market.bots.push_back(BotOf(MarketSim::BuyerType::Plain, SELLER_BAND, SELLER_MONEY, 0));
        market.bands[BUYER_BAND].incomePerHour = flush ? FLUSH_INCOME : POOR_INCOME;
        for (std::uint32_t index = 0; index < BUYERS; ++index)
        {
            MarketSim::BotSetup bot =
                BotOf(MarketSim::BuyerType::Plain, BUYER_BAND, flush ? FLUSH_MONEY : POOR_MONEY, RESERVE);
            for (std::size_t good = 0; good < GOODS.size(); ++good)
                wants(bot, good, NeedOf(GOODS[good], GOODS[good].ratePerBuyer));
            market.bots.push_back(bot);
        }
    }
    Good const& material = GOODS[0];
    if (params.buyers & BUYER_SPONSOR)
    {
        market.bands[SPONSOR_BAND].incomePerHour = FLUSH_INCOME;
        for (std::uint32_t index = 0; index < ASSUMED_EACH; ++index)
        {
            MarketSim::BotSetup bot = BotOf(MarketSim::BuyerType::Sponsor, SPONSOR_BAND, FLUSH_MONEY, RESERVE);
            wants(bot, 0, NeedOf(material, material.ratePerBuyer));
            market.bots.push_back(bot);
        }
    }
    if (params.buyers & BUYER_PROFESSION)
    {
        market.bands[PROFESSION_BAND].incomePerHour = FLUSH_INCOME;
        auto const copper =
            static_cast<std::uint32_t>(static_cast<double>(material.goods.reference) * PATH_PRICE_SHARE);
        for (std::uint32_t index = 0; index < ASSUMED_EACH; ++index)
        {
            MarketSim::BotSetup bot = BotOf(MarketSim::BuyerType::Profession, PROFESSION_BAND, FLUSH_MONEY, RESERVE);
            wants(bot, 0,
                  RenewalOf(AuctionRules::PathLine(MATERIAL, material.lineUnits, copper, 0, {1.0f, 1.0f},
                                                   material.goods.sellPrice, 0),
                            PROFESSION_RATE));
            market.bots.push_back(bot);
        }
    }
    if (params.buyers & BUYER_RESALE)
        for (std::uint32_t index = 0; index < params.flippers.value_or(ASSUMED_EACH); ++index)
        {
            MarketSim::BotSetup bot = BotOf(MarketSim::BuyerType::Resale, RESALE_BAND, FLUSH_MONEY, 0);
            bot.renewals.push_back(RenewalOf(
                AuctionRules::UseLine(MATERIAL, material.lineUnits, 0, 0, material.goods.sellPrice, {}), RESALE_RATE));
            market.bots.push_back(bot);
        }
    // The supply: the state's ratio of the demand, in lots of each good, spread over the sellers
    MarketSim::Band& band = market.bands[SELLER_BAND];
    double lots = 0.0;
    for (std::size_t good = 0; good < GOODS.size(); ++good)
    {
        double const perHour =
            SUPPLY_RATIOS[static_cast<std::size_t>(params.supply)] * demand[good] / GOODS[good].lotUnits;
        band.mix.push_back({GOODS[good].goods.item, GOODS[good].lotUnits, perHour});
        lots += perHour;
    }
    band.lotsPerHour = lots / sellers;
    if (params.shock == ShockKind::ShelfBuy)
    {
        MarketSim::Shock shock;
        shock.kind = MarketSim::Shock::Kind::ShelfBuy;
        shock.atHours = SHOCK_HOUR;
        shock.item = MATERIAL;
        shock.bot = static_cast<std::uint32_t>(market.bots.size());
        shock.relistFactor = RELIST_FACTOR;
        shock.forHours = ShelfBuyHours(params.hours);
        market.shocks.push_back(shock);
        market.bots.push_back(BotOf(MarketSim::BuyerType::Scripted, RESALE_BAND, SCRIPTED_MONEY, 0));
    }
    if (params.shock == ShockKind::Flood)
    {
        MarketSim::Shock shock;
        shock.kind = MarketSim::Shock::Kind::Flood;
        shock.atHours = SHOCK_HOUR;
        shock.item = MATERIAL;
        shock.band = SELLER_BAND;
        shock.units = material.lotUnits;
        shock.lotsPerBot = static_cast<std::uint32_t>(
            std::ceil(demand[0] * WINDOW_HOURS / static_cast<double>(material.lotUnits * sellers)));
        market.shocks.push_back(shock);
    }
    // [E] The greed trait (AH.25): spread evenly over [-1, 1] within each type and band, so no group leans one way;
    // the resale buyers and the scripted player are the greediest
    std::map<std::pair<MarketSim::BuyerType, std::uint8_t>, std::vector<std::size_t>> groups;
    for (std::size_t index = 0; index < market.bots.size(); ++index)
    {
        MarketSim::BotSetup& bot = market.bots[index];
        if (bot.type == MarketSim::BuyerType::Resale || bot.type == MarketSim::BuyerType::Scripted)
            bot.greed = 1.0;
        else
            groups[{bot.type, bot.band}].push_back(index);
    }
    for (auto const& [group, members] : groups)
        for (std::size_t at = 0; at < members.size(); ++at)
            market.bots[members[at]].greed =
                members.size() > 1 ? -1.0 + 2.0 * static_cast<double>(at) / static_cast<double>(members.size() - 1)
                                   : 0.0;
    // The other traits (AH.32) as the server rolls a bot's (TraitRules::Roll), with no race or class shift, from the
    // bot and the seed
    for (std::size_t index = 0; index < market.bots.size(); ++index)
    {
        TraitRules::BotTraits const traits = TraitRules::Roll(static_cast<std::uint32_t>(index + 1), seed, 0, 0);
        MarketSim::BotSetup& bot = market.bots[index];
        bot.patience = TraitRules::Unit(traits, TraitRules::Trait::Patience);
        bot.thrift = TraitRules::Unit(traits, TraitRules::Trait::Thrift);
        bot.thoroughness = TraitRules::Unit(traits, TraitRules::Trait::Orderliness);
    }
    return market;
}

// The arm in words, for the prints
inline std::string ImperfectWords(Arm const& arm)
{
    std::string words;
    for (auto const& [name, on] : IMPERFECTIONS)
        if (arm.imperfect.*on)
            words += (words.empty() ? ", imperfect: " : " ") + std::string(name);
    if (arm.imperfect.Demand && arm.demandAnchor != 1.0)
        words += " at " + std::to_string(std::lround(arm.demandAnchor * 100.0)) + " % of the reference value";
    if (arm.nominalChance)
        words += ", the starting sale chance in nominal hours";
    if (arm.depositRate != 1.0)
        words += ", deposit rate " + std::to_string(arm.depositRate).substr(0, 6);
    if (arm.sellerReference != 1.0)
        words += ", the material's sellers read " + std::to_string(std::lround(arm.sellerReference * 100.0)) +
                 " % of its reference value";
    return words;
}

inline std::string ArmWords(Arm const& arm)
{
    std::string words = std::string("the queue rule, state by the queue, bids ") +
                        (arm.bidByWorth ? "by worth" : "today's least raise") + ", belief draw " +
                        std::to_string(arm.drawPercent) + " %";
    if (arm.runningSeconds != std::array<std::uint32_t, 3>{})
        words += ", a 12/24/48 h listing runs " + std::to_string(arm.runningSeconds[0]) + "/" +
                 std::to_string(arm.runningSeconds[1]) + "/" + std::to_string(arm.runningSeconds[2]) + " s";
    return words + ImperfectWords(arm);
}

// The preset's inputs and assumptions, and each buyer type's purchases
inline void PrintState(std::ostream& out, Params const& params, MarketSim::Result const& result)
{
    out << "\n## The invented market's inputs (all assumed [E])\n\n";
    out << "- State " << SUPPLY_WORDS[static_cast<std::size_t>(params.supply)] << ": "
        << SUPPLY_RATIOS[static_cast<std::size_t>(params.supply)]
        << " units come by per unit the using lines want, per good; ";
    if (params.fresh)
        out << "an empty world: " << FRESH_BOTS << " bots of level band 0 with no gold and no reserve gather and buy, "
            << FRESH_INCOME << " copper of income per hour.\n";
    else
        out << SELLERS << " sellers, " << BUYERS << " buyers " << (params.wealth == Wealth::Flush ? "flush" : "poor")
            << ": a purse of " << (params.wealth == Wealth::Flush ? FLUSH_MONEY : POOR_MONEY)
            << " copper against a reserve of " << RESERVE << ", "
            << (params.wealth == Wealth::Flush ? FLUSH_INCOME : POOR_INCOME) << " copper of income per hour.\n";
    out << "- Clock rate " << params.clockRate << " (Rate.Auction.Time), " << params.visitsPerHour
        << " visits per bot hour, " << params.hours << " model hours.\n";
    out << "- " << ArmWords(params.arm) << ".\n";
    out << "- Goods: a material in lots of " << GOODS[0].lotUnits << ", a consumable in lots of " << GOODS[1].lotUnits
        << ", a piece of armour alone; a plain buyer's worth is " << GOODS[0].worthShare
        << " times the reference value; it keeps " << GOODS[0].lineUnits << ", " << GOODS[1].lineUnits << " and "
        << GOODS[2].lineUnits << " units on hand and uses " << GOODS[0].ratePerBuyer << ", " << GOODS[1].ratePerBuyer
        << " and " << GOODS[2].ratePerBuyer << " units an hour.\n";
    if (params.buyers & BUYER_SPONSOR)
        out << "- Assumed sponsor: " << ASSUMED_EACH << " bots of the top band with the material's use line.\n";
    if (params.buyers & BUYER_PROFESSION)
        out << "- Assumed bought profession: " << ASSUMED_EACH << " flush bots with a path line for the material at "
            << PATH_PRICE_SHARE << " times its reference, " << PROFESSION_RATE << " units an hour.\n";
    if (params.buyers & BUYER_RESALE)
        out << "- Assumed resale: " << params.flippers.value_or(ASSUMED_EACH)
            << " bots, a use line's owner with a resale tag (AH22 owns the "
            << "line); ceiling the typical price less the cut, the first deposit and a margin of "
            << AuctionRules::RESALE_MARGIN << "; what they buy is listed again by Ask.\n";
    if (params.shock == ShockKind::ShelfBuy)
        out << "- Shock at hour " << SHOCK_HOUR << ": a scripted player buys the material's shelf empty at every "
            << "round for " << ShelfBuyHours(params.hours) << " h (" << result.shelfLots << " auctions) and lists "
            << result.shelfRelisted << " lots again at " << RELIST_FACTOR
            << " times the price it paid, never under the floor.\n";
    if (params.shock == ShockKind::Flood)
        out << "- Shock at hour " << SHOCK_HOUR << ": one price window's use of the material comes to the sellers ("
            << result.floodUnits << " units).\n";
    out << "- Lots listed again by their holder (a second deposit): " << result.secondDeposits
        << "; lots a vendor took after a listing: " << result.vendoredListed
        << "; units the needs used up: " << result.unitsUsed << ".\n\n";
    out << "| buyer type | purchases | units bought | units wanted |\n|---|---|---|---|\n";
    for (std::size_t type = 0; type < MarketSim::BUYER_TYPE_COUNT; ++type)
    {
        MarketSim::TypeTally const& tally = result.types[type];
        if (tally.purchases || tally.unitsWanted)
            out << "| " << MarketSim::BUYER_TYPE_WORDS[type] << " | " << tally.purchases << " | " << tally.unitsBought
                << " | " << tally.unitsWanted << " |\n";
    }
}

// ---- the properties (PLAN 3.12): each a pure function over one run or two, met or failed with its numbers ----
constexpr double DRIFT_LIMIT = 1.0;       // [E] no drift: the typical price's trend within 1 % a day either way (AH.33)
constexpr std::size_t TREND_POINTS = 12;  // a trend is fitted over 12 daily prices or more (AH.33's trend.py)
constexpr double SPREAD_SHARE = 0.5;      // [E] lots differ: two prices or more in half the hours with two lots or more
constexpr double RETURN_WIDTH = 0.25;     // [E] returned: the late price within a quarter of the unshocked run's
// [E] An item decides a price property only where it sold this often in the span judged in each run: a typical price
// over fewer sales is one of a handful of sale prices, and which one sits in the middle is chance
constexpr std::uint64_t MIN_SALES = 20;
constexpr std::array<std::uint32_t, 8> SEEDS = {1, 2, 3, 4, 5, 6, 7, 8};  // [E] the seeds today's rules are judged over

struct Verdict
{
    bool met{false};
    std::string numbers;
    double measure{0.0};  // the number that decides it, for its spread over seeds
    bool decided{true};   // false where a condition of the property did not occur (a shock that moved nothing)
};

// [E] Two prices within this share of each other are level: the simulation's measure of a move, not a rule's step
constexpr double LEVEL_SHARE = 0.03;

inline double Resolution() { return LEVEL_SHARE; }

inline std::string Whole(double value) { return std::to_string(std::llround(value)); }

// The items with a typical price in any hour of the run
inline std::set<std::uint32_t> PricedItems(MarketSim::Result const& result)
{
    std::set<std::uint32_t> items;
    for (MarketSim::HourTally const& hour : result.hours)
        for (auto const& [item, point] : hour.prices)
            if (point.unitPrice)
                items.insert(item);
    return items;
}

// An item's typical prices from an hour on, the hours with a price only
inline std::vector<double> PricesFrom(MarketSim::Result const& result, std::uint32_t item, std::size_t from)
{
    std::vector<double> prices;
    for (std::size_t hour = from; hour < result.hours.size(); ++hour)
    {
        auto const found = result.hours[hour].prices.find(item);
        if (found != result.hours[hour].prices.end() && found->second.unitPrice)
            prices.push_back(found->second.unitPrice);
    }
    return prices;
}

// An item's sales from an hour on
inline std::uint64_t SalesFrom(MarketSim::Result const& result, std::uint32_t item, std::size_t from)
{
    std::uint64_t sales = 0;
    for (std::size_t hour = from; hour < result.hours.size(); ++hour)
    {
        auto const found = result.hours[hour].sales.find(item);
        sales += found == result.hours[hour].sales.end() ? 0 : found->second;
    }
    return sales;
}

// The first hour of the run's last quarter
inline std::size_t LateFrom(MarketSim::Result const& result)
{
    return result.hours.size() -
           static_cast<std::size_t>(std::ceil(static_cast<double>(result.hours.size()) * LATE_SHARE));
}

// An item's mean typical price over the run's last quarter; 0 none
inline double LatePrice(MarketSim::Result const& result, std::uint32_t item)
{
    std::vector<double> const prices = PricesFrom(result, item, LateFrom(result));
    double sum = 0.0;
    for (double const price : prices)
        sum += price;
    return prices.empty() ? 0.0 : sum / static_cast<double>(prices.size());
}

// The price's direction from the second run to the first: no item that sold at least MIN_SALES times late in both
// runs lies the other way by more than one undercut step, and one lies the expected way by more. The measure: the
// deciding items' ratio first over second that lies least the expected way
inline Verdict Direction(MarketSim::Result const& first, MarketSim::Result const& second, bool above)
{
    Verdict verdict{true, ""};
    std::size_t moved = 0;
    std::optional<double> least;
    std::set<std::uint32_t> items = PricedItems(first);
    for (std::uint32_t const item : PricedItems(second))
        items.insert(item);
    for (std::uint32_t const item : items)
    {
        double const a = LatePrice(first, item);
        double const b = LatePrice(second, item);
        std::uint64_t const sales =
            std::min(SalesFrom(first, item, LateFrom(first)), SalesFrom(second, item, LateFrom(second)));
        std::string word;
        if (!a || !b)
            word = "unpriced";
        else if (sales < MIN_SALES)
            word = "thin, " + std::to_string(sales) + " sales";
        else
        {
            double const ratio = a / b;
            double const towards = above ? ratio - 1.0 : 1.0 - ratio;
            if (!least || towards < (above ? *least - 1.0 : 1.0 - *least))
                least = ratio;
            word = towards > Resolution() ? (above ? "above" : "below")
                                          : (towards < -Resolution() ? (above ? "below" : "above") : "level");
            moved += towards > Resolution() ? 1 : 0;
            verdict.met = verdict.met && towards >= -Resolution();
        }
        verdict.numbers += (verdict.numbers.empty() ? "" : ", ") + std::string("item ") + std::to_string(item) + " " +
                           Whole(a) + " against " + Whole(b) + " (" + word + ")";
    }
    verdict.met = verdict.met && moved > 0;
    verdict.measure = least.value_or(0.0);
    verdict.numbers = "late typical price per unit: " + (items.empty() ? "no item priced" : verdict.numbers);
    return verdict;
}

// A shortage raises the price: the scarce run's late prices lie above the balanced run's (Direction)
inline Verdict Shortage(MarketSim::Result const& scarce, MarketSim::Result const& balanced)
{
    return Direction(scarce, balanced, true);
}

// A glut lowers it to the floor and the rest goes to a vendor without a second deposit: the glut's late prices lie
// below the balanced run's (Direction), a standing lot sits at its floor in some hour (one undercut step under it falls
// below the floor, so Ask holds the next lot), units go to a vendor, and no lot a vendor took had been listed twice
inline Verdict Glut(MarketSim::Result const& glut, MarketSim::Result const& balanced)
{
    Verdict verdict = Direction(glut, balanced, false);
    std::uint64_t floorHours = 0;
    for (MarketSim::HourTally const& hour : glut.hours)
        for (auto const& [item, spread] : hour.asks)
            floorHours += spread.atFloor ? 1 : 0;
    verdict.met = verdict.met && floorHours > 0 && glut.unitsVendored > 0 && !glut.vendoredRelisted;
    verdict.numbers += "; item-hours with a lot at its floor " + std::to_string(floorHours) + "; units vendored " +
                       std::to_string(glut.unitsVendored) + "; vendored lots listed twice or more " +
                       std::to_string(glut.vendoredRelisted) + " (second deposits " +
                       std::to_string(glut.secondDeposits) + ", deposits lost " +
                       std::to_string(glut.Total().depositsLost) + " c against sales of " +
                       std::to_string(glut.Total().gold) + " c)";
    return verdict;
}

// A tenth, signed or not, for the prints
inline std::string Tenths(double value, bool sign = false)
{
    long long const tenths = std::llround(std::abs(value) * 10.0);
    std::string const head = value < 0.0 && tenths ? "-" : (sign ? "+" : "");
    return head + std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
}

// The trend of an item's typical price (AH.33, trend.py's fit): log-linear over its price at every 24th model hour
// from the run's first third on, the slope in % a day and the scatter around it (the residuals' spread, %)
struct Trend
{
    bool fitted{false};
    double perDay{0.0};
    double scatter{0.0};
    std::size_t points{0};
};

// The trend from a model hour on (AH14b: from a cold start's reach hour)
inline Trend TrendFrom(MarketSim::Result const& result, std::uint32_t item, std::size_t from)
{
    std::vector<std::pair<double, double>> points;
    for (std::size_t hour = 24; hour <= result.hours.size(); hour += 24)
    {
        if (hour < from)
            continue;
        auto const found = result.hours[hour - 1].prices.find(item);
        if (found != result.hours[hour - 1].prices.end() && found->second.unitPrice)
            points.emplace_back(static_cast<double>(hour) / 24.0,
                                std::log(static_cast<double>(found->second.unitPrice)));
    }
    Trend trend;
    trend.points = points.size();
    if (points.size() < TREND_POINTS)
        return trend;
    double meanX = 0.0;
    double meanY = 0.0;
    for (auto const& [x, y] : points)
    {
        meanX += x / static_cast<double>(points.size());
        meanY += y / static_cast<double>(points.size());
    }
    double cross = 0.0;
    double square = 0.0;
    for (auto const& [x, y] : points)
    {
        cross += (x - meanX) * (y - meanY);
        square += (x - meanX) * (x - meanX);
    }
    double const slope = cross / square;
    double residuals = 0.0;
    for (auto const& [x, y] : points)
    {
        double const residual = y - (meanY + slope * (x - meanX));
        residuals += residual * residual / static_cast<double>(points.size());
    }
    trend.fitted = true;
    trend.perDay = (std::exp(slope) - 1.0) * 100.0;
    trend.scatter = std::sqrt(residuals) * 100.0;
    return trend;
}

inline Trend TrendOf(MarketSim::Result const& result, std::uint32_t item)
{
    return TrendFrom(result, item, (result.hours.size() + 2) / 3);
}

// Constant supply and demand show no drift (AH.33): every item that sold often enough from the run's first third on
// trends within the limit; a swing around a level is the scatter, printed and never judged. The measure: the steepest
// trend, % a day
inline Verdict Drift(MarketSim::Result const& result)
{
    Verdict verdict{true, "trend from the first third on, % a day (scatter around it, %): "};
    std::size_t measured = 0;
    for (std::uint32_t const item : PricedItems(result))
    {
        Trend const trend = TrendOf(result, item);
        std::uint64_t const sales = SalesFrom(result, item, (result.hours.size() + 2) / 3);
        if (!trend.fitted || sales < MIN_SALES)
        {
            verdict.numbers += "item " + std::to_string(item) + " thin, " + std::to_string(sales) + " sales, " +
                               std::to_string(trend.points) + " daily prices; ";
            continue;
        }
        ++measured;
        verdict.met = verdict.met && std::abs(trend.perDay) <= DRIFT_LIMIT;
        if (std::abs(trend.perDay) >= std::abs(verdict.measure))
            verdict.measure = trend.perDay;
        verdict.numbers +=
            "item " + std::to_string(item) + " " + Tenths(trend.perDay, true) + " (" + Tenths(trend.scatter) + "); ";
    }
    verdict.met = verdict.met && measured > 0;
    return verdict;
}

// A dead run (AH10's stops): the material or the consumable listed by nobody in the run's last four days while lots of
// it went to a vendor there
constexpr std::size_t DEAD_HOURS = 96;

inline bool Dead(MarketSim::Result const& result, std::vector<MarketSim::Goods> const& goods)
{
    std::size_t const from = result.hours.size() > DEAD_HOURS ? result.hours.size() - DEAD_HOURS : 0;
    for (MarketSim::Goods const& good : goods)
    {
        if (good.item != MATERIAL && good.item != USE_ITEM)
            continue;
        std::uint64_t listed = 0;
        std::uint64_t vendored = 0;
        for (std::size_t hour = from; hour < result.hours.size(); ++hour)
        {
            auto const found = result.hours[hour].kinds.find(good.classId);
            if (found == result.hours[hour].kinds.end())
                continue;
            listed += found->second.posts + found->second.relists;
            vendored += found->second.vendored;
        }
        if (!listed && vendored)
            return true;
    }
    return false;
}

// Every buyer type buys its share: each type whose lines wanted units bought some (units bought over units wanted).
// The measure: the lowest units bought over units wanted
inline Verdict Shares(MarketSim::Result const& result)
{
    Verdict verdict{true, "units bought of units wanted: "};
    std::optional<double> lowest;
    std::size_t types = 0;
    for (std::size_t type = 0; type < MarketSim::BUYER_TYPE_COUNT; ++type)
    {
        MarketSim::TypeTally const& tally = result.types[type];
        if (!tally.unitsWanted)
            continue;
        ++types;
        verdict.met = verdict.met && tally.unitsBought > 0;
        double const share = static_cast<double>(tally.unitsBought) / static_cast<double>(tally.unitsWanted);
        lowest = std::min(lowest.value_or(share), share);
        verdict.numbers += std::string(MarketSim::BUYER_TYPE_WORDS[type]) + " " + std::to_string(tally.unitsBought) +
                           " of " + std::to_string(tally.unitsWanted) + "; ";
    }
    verdict.met = verdict.met && types > 0;
    verdict.measure = lowest.value_or(0.0);
    return verdict;
}

// Standing lots differ in price: of the hours' ends with two standing lots of an item or more, at least the share
// shows two unit buyouts or more
inline Verdict Spread(MarketSim::Result const& result)
{
    std::uint64_t samples = 0;
    std::uint64_t differing = 0;
    for (MarketSim::HourTally const& hour : result.hours)
        for (auto const& [item, spread] : hour.asks)
            if (spread.lots >= 2)
            {
                ++samples;
                differing += spread.distinct >= 2 ? 1 : 0;
            }
    bool const met = samples && static_cast<double>(differing) >= SPREAD_SHARE * static_cast<double>(samples);
    return {met,
            std::to_string(differing) + " of " + std::to_string(samples) +
                " item-hours with two standing lots or more show two prices or more",
            samples ? static_cast<double>(differing) / static_cast<double>(samples) : 0.0};
}

// A listing ends within the run: listings ended, none stands past its end, and none lasts longer than the run
inline Verdict Ends(MarketSim::Result const& result)
{
    MarketSim::KindTally const total = result.Total();
    std::uint64_t const run = result.hours.size() * MarketSim::HOUR_SECONDS;
    bool const met = total.sales + total.expiries > 0 && !result.overdueAtEnd && result.longestListing <= run;
    return {met,
            std::to_string(total.sales) + " sold (" + std::to_string(total.won) + " won by a bid of " +
                std::to_string(total.bids) + " bids), " + std::to_string(total.expiries) + " expired, " +
                std::to_string(result.overdueAtEnd) + " past their end, longest listing " +
                Whole(static_cast<double>(result.longestListing) / MarketSim::HOUR_SECONDS) + " h of a " +
                Whole(static_cast<double>(run) / MarketSim::HOUR_SECONDS) + " h run",
            static_cast<double>(result.longestListing) / MarketSim::HOUR_SECONDS};
}

// The lowest, the median and the highest of numbers (AH21c: today's late price spans a factor of about 3 between
// seeds, so a rule is judged over the seeds); zeros for none
struct SeedRange
{
    double lowest{0.0};
    double median{0.0};
    double highest{0.0};
};

inline SeedRange RangeOf(std::vector<double> values)
{
    if (values.empty())
        return {};
    std::sort(values.begin(), values.end());
    std::size_t const middle = values.size() / 2;
    double const median = values.size() % 2 ? values[middle] : (values[middle - 1] + values[middle]) / 2.0;
    return {values.front(), median, values.back()};
}

// An item's typical price at an hour in each run that has one
inline std::vector<double> PricesAt(std::vector<MarketSim::Result const*> const& runs, std::uint32_t item,
                                    std::size_t hour)
{
    std::vector<double> prices;
    for (MarketSim::Result const* run : runs)
    {
        if (hour >= run->hours.size())
            continue;
        auto const found = run->hours[hour].prices.find(item);
        if (found != run->hours[hour].prices.end() && found->second.unitPrice)
            prices.push_back(found->second.unitPrice);
    }
    return prices;
}

// After a shock the price returns, judged against the same market without the shock over every seed (AH21c: one
// paired path diverges by chance): the shock happened and moved the price (within half the price window after it, the
// shocked item's typical price lay beyond the width outside the unshocked runs' range at that hour, the shock's way:
// below after a flood, above after a shelf buy), and its late price lies within the width of the unshocked runs'
// range of late prices. The measure: the late price over the unshocked runs' median
inline Verdict Returns(MarketSim::Result const& shocked, std::vector<MarketSim::Result const*> const& bases,
                       std::uint32_t item, double shockHour)
{
    double const a = LatePrice(shocked, item);
    std::vector<double> late;
    for (MarketSim::Result const* base : bases)
        if (double const price = LatePrice(*base, item))
            late.push_back(price);
    SeedRange const range = RangeOf(late);
    bool const happened = shocked.shelfLots || shocked.floodUnits;
    bool const down = shocked.floodUnits > 0;
    double gap = 0.0;
    auto const from = static_cast<std::size_t>(std::max(shockHour, 0.0));
    std::size_t const to = std::min(shocked.hours.size(), static_cast<std::size_t>(shockHour + WINDOW_HOURS / 2.0));
    for (std::size_t hour = from; hour < to; ++hour)
    {
        auto const s = shocked.hours[hour].prices.find(item);
        std::vector<double> const unshocked = PricesAt(bases, item, hour);
        if (s == shocked.hours[hour].prices.end() || !s->second.unitPrice || unshocked.empty())
            continue;
        SeedRange const at = RangeOf(unshocked);
        double const price = s->second.unitPrice;
        gap = std::max(gap, down ? 1.0 - price / at.lowest : price / at.highest - 1.0);
    }
    bool const moved = gap > RETURN_WIDTH;
    bool const back =
        a && !late.empty() && a >= (1.0 - RETURN_WIDTH) * range.lowest && a <= (1.0 + RETURN_WIDTH) * range.highest;
    return {happened && moved && back,
            "item " + std::to_string(item) + " late typical price " + Whole(a) + " against " + Whole(range.lowest) +
                " to " + Whole(range.highest) + " unshocked over " + std::to_string(late.size()) +
                " seeds; the shock " + (moved ? "moved" : "did not move") + " it (widest gap " +
                (down ? "below the lowest" : "above the highest") + " unshocked run within " +
                Whole(WINDOW_HOURS / 2.0) + " h: " + Whole(gap * 100.0) + " %); shelf bought " +
                std::to_string(shocked.shelfLots) + " auctions, flood " + std::to_string(shocked.floodUnits) + " units",
            range.median ? a / range.median : 0.0, happened && moved};
}

// ---- the crafter (PLAN AH21 item 4): profession coverage's sale crafts called from the model ----
// SkillPath::Weigher::SaleCrafts is pure (std and pure headers): a crafter bot holds reagents, and at each visit the
// rule, weighed over the published snapshot, says what they make. Real ids, for the recipe index: tailoring's Bolt of
// Linen Cloth from two Linen Cloth. Every price is assumed [E].
constexpr std::uint32_t LINEN = 2589;
constexpr std::uint32_t BOLT = 2996;
constexpr std::uint32_t BOLT_SPELL = 2963;
constexpr std::uint16_t TAILORING = 197;
constexpr std::uint32_t CRAFT_REAGENTS = 200;  // [E] linen the crafter holds
constexpr std::uint32_t DEAR_BOLT = 300;       // [E] the planted bolts' unit buyout in the dear market
constexpr std::uint32_t CHEAP_BOLT = 5;        // [E] and in the cheap one, under the bolt's vendor price
constexpr std::uint32_t PLANTED_BOLTS = 5;
// [E] the cheap market's bolts when they never run out (economy EC19): more than the buyers renew over the 48 hours,
// so no buyer leaves an ask unbought; with PLANTED_BOLTS the cheap bolts sell out and the asks left open bring supply
constexpr std::uint32_t PLENTY_BOLTS = 1500;

class SaleCrafter : public MarketSim::CraftSource
{
public:
    SaleCrafter(std::shared_ptr<Recipes::RecipeIndex const> index, SkillPath::PathBot bot,
                std::unordered_map<std::uint32_t, std::uint32_t> sell, AuctionRules::Fees fees, AuctionConfig config,
                SkillPath::Fault fault = SkillPath::Fault::None,
                std::unordered_map<std::uint32_t, std::uint32_t> stacks = {}, bool buysInputs = false,
                SaleInputs::Fault inputFault = SaleInputs::Fault::None)
        : _index(std::move(index)),
          _bot(std::move(bot)),
          _sell(std::move(sell)),
          _fees(fees),
          _config(config),
          _fault(fault),
          _stacks(std::move(stacks)),
          _buysInputs(buysInputs),
          _inputFault(inputFault)
    {
        if (_buysInputs)
            for (Recipes::Recipe const& recipe : _index->Recipes())
                if (recipe.effect == Recipes::Effect::Make && recipe.product && !recipe.reagents.empty() &&
                    std::find(_bot.knownRecipes.begin(), _bot.knownRecipes.end(), recipe.spell) !=
                        _bot.knownRecipes.end())
                    _made.push_back(&recipe);
    }

    std::vector<MarketSim::Made> Casts(AuctionIndex::Snapshot const& snapshot,
                                       std::map<std::uint32_t, std::uint32_t>& spare) const override
    {
        ::Market::View const view = ViewOf(snapshot);
        SkillPath::PathWorld const world{
            *_index, {}, [this](std::uint32_t item) { return SellOf(item); }, {}, {}, _fault, {}, view, {}};
        std::vector<MarketSim::Made> made;
        for (SkillPath::Craft const& craft : SkillPath::Weigher(_bot, world).SaleCrafts(SkillPath::Path{}, spare))
            for (Recipes::Recipe const& recipe : _index->Recipes())
                if (recipe.spell == craft.spell && recipe.product)
                    made.push_back({recipe.product, craft.casts * std::max<std::uint32_t>(recipe.productCount, 1),
                                    craft.copperEach, StackOf(recipe.product)});
        return made;
    }

    // Economy EC40a: the inputs a crafter buys for each product it knows (SaleInputs::Decide): their prices the
    // cheapest buyouts in the published offers, the proceeds EC19's (Weigher::SaleProceeds at those prices), and as the
    // crafter's own answer to the asks its lots, its unlisted units with the products its held reagents make and its
    // sales within the asks' window. Each input a line of its casts' units at its ratio's price, no worth beyond them
    MarketSim::InputPlan Inputs(AuctionIndex::Snapshot const& snapshot, MarketSim::CrafterOwn const& own,
                                std::uint64_t spendable) const override
    {
        MarketSim::InputPlan plan;
        if (!_buysInputs)
            return plan;
        ::Market::View const view = ViewOf(snapshot);
        SkillPath::PathWorld const world{
            *_index, {}, [this](std::uint32_t item) { return SellOf(item); }, {}, {}, _fault, {}, view, {}};
        SkillPath::Weigher const weigher(_bot, world);
        auto const unitsOf = [](std::map<std::uint32_t, std::uint32_t> const* units, std::uint32_t item)
        {
            if (!units)
                return 0u;
            auto const found = units->find(item);
            return found == units->end() ? 0u : found->second;
        };
        auto const priceOf = [&snapshot](std::uint32_t item)
        {
            AuctionIndex::ItemEntry const* entry = snapshot.Find(item);
            return entry ? entry->offers.cheapestUnitBuyout : 0u;
        };
        std::uint64_t committed = 0;
        for (Recipes::Recipe const* recipe : _made)
        {
            std::uint32_t const each = std::max<std::uint32_t>(recipe->productCount, 1);
            std::uint32_t heldCasts = std::numeric_limits<std::uint32_t>::max();
            double inputs = 0.0;
            bool offered = true;
            for (Recipes::ItemCount const& reagent : recipe->reagents)
                if (reagent.count)
                {
                    heldCasts = std::min(heldCasts, unitsOf(own.reagents, reagent.item) / reagent.count);
                    std::uint32_t const price = priceOf(reagent.item);
                    offered = offered && price;
                    inputs += static_cast<double>(price) * reagent.count;
                }
            if (heldCasts == std::numeric_limits<std::uint32_t>::max())
                continue;
            AuctionIndex::ItemEntry const* entry = snapshot.Find(recipe->product);
            SaleInputs::Own const mine{unitsOf(&own.standing, recipe->product),
                                       unitsOf(&own.stock, recipe->product) + heldCasts * each};
            SaleInputs::Input in;
            in.askedUnits = entry ? entry->unmet.units : 0;
            in.openUnits = entry ? SaleInputs::OpenUnits(*entry, mine, _inputFault) : 0;
            in.productsPerCast = each;
            in.proceedsPerCast = weigher.SaleProceeds(*recipe, inputs);
            in.inputsPerCast = offered ? inputs : 0.0;
            in.spendable = spendable;
            in.committed = committed;
            in.lists = !own.stepsOf || own.stepsOf(recipe->product) <= _config.RelistLimit;
            SaleInputs::Choice const choice = SaleInputs::Decide(in, _inputFault);
            plan.decisions.emplace_back(recipe->product, choice.reason);
            if (choice.reason == SaleInputs::Reason::NoOffer)
                for (Recipes::ItemCount const& reagent : recipe->reagents)
                    if (reagent.count && !priceOf(reagent.item))
                        plan.unoffered.push_back(reagent.item);
            if (!choice.casts)
                continue;
            committed += choice.spendCap;
            for (Recipes::ItemCount const& reagent : recipe->reagents)
                if (reagent.count)
                    plan.lines.push_back(
                        {AuctionRules::LineOf(AuctionRules::LineOwner::Resale, reagent.item,
                                              choice.casts * reagent.count,
                                              SaleInputs::LimitEach(priceOf(reagent.item), choice), -1.0, 1.0f, 0),
                         recipe->product});
        }
        return plan;
    }

private:
    ::Market::View ViewOf(AuctionIndex::Snapshot const& snapshot) const
    {
        ::Market::View view{std::make_shared<AuctionIndex::Snapshot const>(snapshot), _fees, _config, {}};
        if (!_stacks.empty())
            view.lotOf = [this](std::uint32_t item) { return StackOf(item); };
        return view;
    }

    std::uint32_t StackOf(std::uint32_t item) const
    {
        auto const found = _stacks.find(item);
        return found == _stacks.end() ? 0 : found->second;
    }

    double SellOf(std::uint32_t item) const
    {
        auto const found = _sell.find(item);
        return found == _sell.end() ? 0.0 : static_cast<double>(found->second);
    }

    std::shared_ptr<Recipes::RecipeIndex const> _index;
    SkillPath::PathBot _bot;
    std::unordered_map<std::uint32_t, std::uint32_t> _sell;
    AuctionRules::Fees _fees;
    AuctionConfig _config;
    SkillPath::Fault _fault;
    std::unordered_map<std::uint32_t, std::uint32_t> _stacks;  // the stack of an item listed (EC19); none: the whole
    bool _buysInputs{false};                                   // economy EC40a: Inputs answers
    SaleInputs::Fault _inputFault{SaleInputs::Fault::None};
    std::vector<Recipes::Recipe const*> _made;  // the known recipes that make a product from reagents
};

// A seller of a few bolts (`planted`) at the dear or the cheap price, flush buyers who use bolts, and a tailor who
// holds linen and knows the bolt (every number [E])
inline MarketSim::Market CrafterMarket(std::shared_ptr<Recipes::RecipeIndex const> index, bool dear, std::uint32_t seed,
                                       std::uint32_t planted = PLANTED_BOLTS)
{
    MarketSim::Market market;
    market.seed = seed;
    market.hours = 48.0;
    market.fees.rates.time = 0.5f;
    market.goods = {{LINEN, 7, 1, 13, 50, 0, 5}, {BOLT, 7, 1, 40, 400, 0, 10}};
    for (std::size_t band = 0; band < market.bands.size(); ++band)
    {
        market.bands[band].slots = WorldTravel::DEFAULT_SLOT_BANDS[band];
        market.bands[band].visitsPerHour = 1.0;
    }
    market.bands[BUYER_BAND].incomePerHour = FLUSH_INCOME;
    market.bots.push_back(BotOf(MarketSim::BuyerType::Plain, SELLER_BAND, SELLER_MONEY, 0));
    for (std::uint32_t lot = 0; lot < planted; ++lot)
        market.planted.push_back({0, {BOLT, 1}, dear ? DEAR_BOLT : CHEAP_BOLT, 48});
    for (std::uint32_t buyer = 0; buyer < BUYERS / 2; ++buyer)
    {
        MarketSim::BotSetup bot = BotOf(MarketSim::BuyerType::Plain, BUYER_BAND, FLUSH_MONEY, RESERVE);
        bot.renewals.push_back(RenewalOf(AuctionRules::UseLine(BOLT, 5, 600, 0, 40, {}), 0.5));
        market.bots.push_back(bot);
    }
    MarketSim::BotSetup crafter = BotOf(MarketSim::BuyerType::Plain, PROFESSION_BAND, SELLER_MONEY, 0);
    crafter.reagents[LINEN] = CRAFT_REAGENTS;
    market.bots.push_back(crafter);
    SkillPath::PathBot tailor;
    tailor.level = 20;
    tailor.cls = 8;
    tailor.skills = {{TAILORING, 75, 150}};
    tailor.knownRecipes = {BOLT_SPELL};
    std::unordered_map<std::uint32_t, std::uint32_t> sell;
    for (MarketSim::Goods const& goods : market.goods)
        sell[goods.item] = goods.sellPrice;
    market.crafts = std::make_shared<SaleCrafter>(std::move(index), tailor, sell, market.fees, market.config);
    return market;
}
// ---- economy EC19: crafters make what buyers asked for (EC.13) ----
// Nobody lists Linen Bags; flush buyers each want one (a use line) and leave their asks unbought; a tailor holds
// bolts and thread and knows the bag and Brown Linen Pants, which nobody asks for nor buys. The sale crafts read the
// asks (EC39's record): bags are made in lots of the units asked, listed one a lot (a bag stacks one), and the asks
// fall as they sell. Another seller's pants stand unbought at a price (w7's cooked food): under Fault::AsksBlind
// (today's rule before EC19) their standing price makes the tailor craft pants too. Every number [E]
constexpr std::uint32_t THREAD = 2320;
constexpr std::uint32_t LINEN_BAG = 4238;
constexpr std::uint32_t BAG_SPELL = 3755;
constexpr std::uint32_t LINEN_PANTS = 4343;
constexpr std::uint32_t PANTS_SPELL = 3914;
constexpr std::uint32_t BAG_WORTH = 1500;       // [E] a buyer's worth of a bag
constexpr std::uint32_t BAG_BUYERS = 10;        // [E] each wants one
constexpr std::uint32_t PANTS_STANDING = 2000;  // [E] the unit buyout of the pants that stand unbought
constexpr std::uint32_t ASK_BOLTS = 60;         // [E] the tailor's bolts: twenty bags
// [E] economy EC40a's variant: a seller's lots of bolts and thread the tailor buys, at their unit buyouts
constexpr std::uint32_t INPUT_LOTS = 20;
constexpr std::uint32_t INPUT_LOT_UNITS = 5;
constexpr std::uint32_t INPUT_BOLT = 120;
constexpr std::uint32_t INPUT_THREAD = 10;
constexpr double ASK_HOURS = 48.0;

inline MarketSim::Market AskedBagMarket(std::shared_ptr<Recipes::RecipeIndex const> index, SkillPath::Fault fault,
                                        std::uint32_t seed, std::optional<SaleInputs::Fault> inputs = std::nullopt)
{
    MarketSim::Market market;
    market.seed = seed;
    market.hours = ASK_HOURS;
    market.fees.rates.time = 0.5f;
    market.goods = {{BOLT, 7, 1, 40, 0, 0, 10},
                    {THREAD, 7, 1, 2, 0, 0, 5},
                    {LINEN_BAG, 1, 1, 25, 0, 0, 15},
                    {LINEN_PANTS, 4, 1, 10, 0, 0, 12}};
    for (std::size_t band = 0; band < market.bands.size(); ++band)
    {
        market.bands[band].slots = WorldTravel::DEFAULT_SLOT_BANDS[band];
        market.bands[band].visitsPerHour = 1.0;
    }
    market.bands[BUYER_BAND].incomePerHour = FLUSH_INCOME;
    market.bots.push_back(BotOf(MarketSim::BuyerType::Plain, SELLER_BAND, SELLER_MONEY, 0));
    for (std::uint32_t lot = 0; lot < 3; ++lot)
        market.planted.push_back({0, {LINEN_PANTS, 1}, PANTS_STANDING, 48});
    for (std::uint32_t buyer = 0; buyer < BAG_BUYERS; ++buyer)
    {
        MarketSim::BotSetup bot = BotOf(MarketSim::BuyerType::Plain, BUYER_BAND, FLUSH_MONEY, RESERVE);
        bot.lines.push_back(AuctionRules::UseLine(LINEN_BAG, 1, BAG_WORTH, 0, 25, {}));
        market.bots.push_back(bot);
    }
    MarketSim::BotSetup crafter = BotOf(MarketSim::BuyerType::Plain, PROFESSION_BAND, SELLER_MONEY, 0);
    if (inputs)
    {
        // economy EC40a: the tailor holds nothing and buys bolts and thread from a seller's lots
        crafter = BotOf(MarketSim::BuyerType::Plain, PROFESSION_BAND, FLUSH_MONEY, RESERVE);
        crafter.buysInputs = true;
        for (std::uint32_t lot = 0; lot < INPUT_LOTS; ++lot)
        {
            market.planted.push_back({0, {BOLT, INPUT_LOT_UNITS}, INPUT_LOT_UNITS * INPUT_BOLT, 48});
            market.planted.push_back({0, {THREAD, INPUT_LOT_UNITS}, INPUT_LOT_UNITS * INPUT_THREAD, 48});
        }
    }
    else
    {
        crafter.reagents[BOLT] = ASK_BOLTS;
        crafter.reagents[THREAD] = ASK_BOLTS;
    }
    market.bots.push_back(crafter);
    SkillPath::PathBot tailor;
    tailor.level = 20;
    tailor.cls = 8;
    tailor.skills = {{TAILORING, 150, 150}};
    tailor.knownRecipes = {BAG_SPELL, PANTS_SPELL};
    std::unordered_map<std::uint32_t, std::uint32_t> sell;
    for (MarketSim::Goods const& goods : market.goods)
        sell[goods.item] = goods.sellPrice;
    market.crafts = std::make_shared<SaleCrafter>(
        std::move(index), tailor, sell, market.fees, market.config, fault,
        std::unordered_map<std::uint32_t, std::uint32_t>{{LINEN_BAG, 1}, {LINEN_PANTS, 1}}, inputs.has_value(),
        inputs.value_or(SaleInputs::Fault::None));
    return market;
}

// ---- economy EC40a: crafters buy inputs to make for sale (EC.13) ----
// The invented markets with a product made of the material: every plain buyer uses it too (a use line), nobody lists
// it, and SALE_CRAFTERS tailors who know its recipe (an invented one, added to the recipe index fixture by ProductDump)
// start with a purse and nothing else, no income and no spending: what they buy and sell is all that moves their
// gold. The sellers' material stream also brings what the product uses at the state's ratio, so a state stays what
// it says with the product made. Every number [E]
constexpr std::uint32_t SALE_PRODUCT = 3005;
constexpr std::uint32_t SALE_SPELL = 3005001;
constexpr std::uint32_t SALE_MATERIAL_UNITS = 2;  // material units a cast uses
inline Good const SALE_GOOD = {{SALE_PRODUCT, 0, 1, 300, 1200, 5, 15}, 5, 5, 0.25, 1.5};
constexpr std::uint32_t SALE_CRAFTERS = 2;

// Economy EC47: how the product's buyers own it. Used up: each buyer's need of it renews and a unit leaves the world
// at use (the consumed-use model, EC40a's product). Binds at use: each buyer wants one unit once and keeps it, never
// resold (gear that binds; the closest the model has: a one-unit use line held from the start, never renewed, listed
// one a lot as gear stacks one)
enum class ProductKind : std::uint8_t
{
    UsedUp,
    BindsAtUse
};

// The recipe index fixture with the product's recipe: tailoring, SALE_MATERIAL_UNITS units of the material a cast, one
// product. The dump's declared record count rises by one
inline std::string ProductDump(std::string dump)
{
    std::size_t const at = dump.find("records ");
    std::size_t const end = at == std::string::npos ? at : dump.find('\n', at);
    if (at == std::string::npos || end == std::string::npos)
        return dump;
    std::string const count = std::to_string(std::stoul(dump.substr(at + 8, end - at - 8)) + 1);
    dump.replace(at + 8, end - at - 8, count);
    if (!dump.empty() && dump.back() != '\n')
        dump += '\n';
    return dump + "R\t197\t" + std::to_string(SALE_SPELL) + "\tInvented Product\t1\t25\t50\t0\t0\t1\t1\t" +
           std::to_string(SALE_PRODUCT) + "\t1\t2000\t0\t" + std::to_string(MATERIAL) + ":" +
           std::to_string(SALE_MATERIAL_UNITS) + "\t\t\t0\t0\t0\t0\t\t\t0\t0\t0\n";
}

// A state's market (not the fresh world) with the product, its buyers and SALE_CRAFTERS crafters; `buys` off is the
// paired run: the crafters hold nothing to make and buy nothing, so the asks stay unbought. `kind` how the buyers own
// the product (EC47); the material stream is sized by the used-up product's demand for both kinds, so a state stays
// the same market
inline MarketSim::Market SaleInputMarket(Params const& params, std::shared_ptr<Recipes::RecipeIndex const> index,
                                         std::uint32_t seed, bool buys,
                                         SaleInputs::Fault fault = SaleInputs::Fault::None,
                                         ProductKind kind = ProductKind::UsedUp)
{
    MarketSim::Market market = StateMarket(params, seed);
    market.goods.push_back(SALE_GOOD.goods);
    double demand = 0.0;
    auto const worth =
        static_cast<std::uint32_t>(static_cast<double>(SALE_GOOD.goods.reference) * SALE_GOOD.worthShare);
    for (MarketSim::BotSetup& bot : market.bots)
        if (bot.type == MarketSim::BuyerType::Plain && bot.band == BUYER_BAND)
        {
            if (kind == ProductKind::UsedUp)
                bot.renewals.push_back(NeedOf(SALE_GOOD, SALE_GOOD.ratePerBuyer));
            else
                bot.lines.push_back(AuctionRules::UseLine(SALE_PRODUCT, 1, worth, 0, SALE_GOOD.goods.sellPrice, {}));
            demand += SALE_GOOD.ratePerBuyer;
        }
    MarketSim::Band& band = market.bands[SELLER_BAND];
    double const lots = SUPPLY_RATIOS[static_cast<std::size_t>(params.supply)] * demand * SALE_MATERIAL_UNITS /
                        static_cast<double>(GOODS[0].lotUnits);
    for (MarketSim::Arrival& arrival : band.mix)
        if (arrival.item == MATERIAL)
            arrival.weight += lots;
    band.lotsPerHour += lots / SELLERS;
    for (std::uint32_t at = 0; at < SALE_CRAFTERS; ++at)
    {
        MarketSim::BotSetup crafter = BotOf(MarketSim::BuyerType::Plain, RESALE_BAND, FLUSH_MONEY, RESERVE);
        crafter.buysInputs = buys;
        market.bots.push_back(crafter);
    }
    SkillPath::PathBot tailor;
    tailor.level = 20;
    tailor.cls = 8;
    tailor.skills = {{TAILORING, 75, 150}};
    tailor.knownRecipes = {SALE_SPELL};
    std::unordered_map<std::uint32_t, std::uint32_t> sell;
    for (MarketSim::Goods const& goods : market.goods)
        sell[goods.item] = goods.sellPrice;
    market.crafts = std::make_shared<SaleCrafter>(
        std::move(index), tailor, sell, market.fees, market.config, SkillPath::Fault::None,
        std::unordered_map<std::uint32_t, std::uint32_t>{
            {SALE_PRODUCT, kind == ProductKind::UsedUp ? SALE_GOOD.lotUnits : 1}},
        buys, fault);
    return market;
}

// ---- AH.17: a product nobody listed, its maker's first lots (PLAN 3.12) ----
// A product with no reference value and no sale: a maker holds lots it made from materials of a known cost, buyers
// want it (flush ones at a worth above that cost; `worth` sets it). Under the queue rule the first listing's belief is
// that cost, with the mark-up (AH28b) the maker's marked-up cost; under today's rule the evidence has no price. With
// `cheapUnit` another seller's lots of it stand at that unit buyout (every number [E])
constexpr std::uint32_t PRODUCT = 3004;
// [E] per unit: its materials at their prices, no cast term (AH.32; at 120 a lot is held: a 48 h deposit of 100 at even
// odds asks a buyout of 137 or more)
constexpr std::uint64_t PRODUCT_COST = 400;
constexpr std::uint32_t PRODUCT_LOTS = 8;      // [E] the maker's first lots, one unit each
constexpr std::uint32_t PRODUCT_WORTH = 1200;  // [E] a buyer's worth per unit
constexpr double PRODUCT_HOURS = 96.0;
// [E] the buyers come after the maker's first listing, so nobody has asked for the product then (EC47: where buyers
// asked, their asks price a made lot's first ask, AuctionRules::AsMade)
constexpr double PRODUCT_BUYERS_FROM = 12.0;

inline MarketSim::Market FirstProductMarket(Arm const& arm, std::uint32_t seed, std::uint32_t worth = PRODUCT_WORTH,
                                            std::uint32_t cheapUnit = 0)
{
    MarketSim::Market market;
    market.seed = seed;
    market.hours = PRODUCT_HOURS;
    market.fees.rates.time = 0.5f;
    market.config.BidByWorth = arm.bidByWorth;
    market.config.DrawPercent = arm.drawPercent;
    market.config.RunningSeconds = arm.runningSeconds;
    market.config.Imperfect = arm.imperfect;
    market.demandAnchor = arm.demandAnchor;
    ApplyTerms(market, arm, market.fees.rates.time);
    market.goods = {{PRODUCT, 7, 1, 30, 0, 0, 15}};
    for (std::size_t band = 0; band < market.bands.size(); ++band)
    {
        market.bands[band].slots = WorldTravel::DEFAULT_SLOT_BANDS[band];
        market.bands[band].visitsPerHour = VISITS_PER_HOUR;
    }
    market.bands[BUYER_BAND].incomePerHour = FLUSH_INCOME;
    MarketSim::BotSetup maker = BotOf(MarketSim::BuyerType::Plain, SELLER_BAND, SELLER_MONEY, 0);
    for (std::uint32_t lot = 0; lot < PRODUCT_LOTS; ++lot)
        maker.stock.push_back({PRODUCT, 1, 0, PRODUCT_COST});
    market.bots.push_back(maker);
    if (cheapUnit)
    {
        market.bots.push_back(BotOf(MarketSim::BuyerType::Plain, SELLER_BAND, SELLER_MONEY, 0));
        for (std::uint32_t lot = 0; lot < PRODUCT_LOTS; ++lot)
            market.planted.push_back({1, {PRODUCT, 1}, cheapUnit, 48});
    }
    for (std::uint32_t buyer = 0; buyer < BUYERS / 2; ++buyer)
    {
        MarketSim::BotSetup bot = BotOf(MarketSim::BuyerType::Plain, BUYER_BAND, FLUSH_MONEY, RESERVE);
        bot.laterLines.push_back(AuctionRules::UseLine(PRODUCT, 1, worth, 0, 30, {}));
        bot.laterFromHours = PRODUCT_BUYERS_FROM;
        bot.greed = -1.0 + 2.0 * static_cast<double>(buyer) / static_cast<double>(BUYERS / 2 - 1);
        market.bots.push_back(bot);
    }
    return market;
}

}  // namespace MarketStates

#endif
