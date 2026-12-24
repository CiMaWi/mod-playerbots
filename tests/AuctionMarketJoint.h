/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AUCTIONMARKETJOINT_H
#define _PLAYERBOT_AUCTIONMARKETJOINT_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AuctionMarketEnchant.h"
#include "AuctionMarketSim.h"
#include "AuctionMarketStates.h"
#include "AuctionMarketUses.h"
#include "CraftedAsks.h"
#include "CraftedUses.h"
#include "GearWorthRules.h"
#include "ItemWorthRules.h"

// Economy 2 ED2b (EC.20) in the market simulation: every price rule in one market, each behind a switch (--preset
// joint). The elixirs' and glyphs' market (AuctionMarketUses.h) and the enchantments' (AuctionMarketEnchant.h) trade in
// one house; low bots wear out trousers and bags and tailors make them; bots of level 41 and 44 loot, sell and buy
// gear of their level. Each bot's minute is worth what the simulation let it earn, sales included, so what buyers pay
// raises what sellers pay. w7 marks a number read off lab30's world w7 on 2026-12-24; every other number is an
// assumption [E]
namespace MarketStates
{
// [E] w7's rich bots sell many goods, here only gear: a sale counts this often in a rich bot's income record (not in
// its purse), so that about half of its income is sales and follows the simulated prices as strongly as on w7
constexpr double SALES_STAND_FOR = 5.0;

struct JointRules
{
    bool inputs{false};       // EC40b: crafters buy inputs to make for sale
    bool lastListing{false};  // EC52: a made lot's last listing at its cost
    bool askedPieces{false};  // EC55b: a bot asks for a bag or a piece nobody lists
    bool uses{false};         // EC59b, EC62a: elixirs and glyphs only a player makes are wanted
    bool scrollWorth{false};  // ED2c: a scroll is worth a share of the purse and asked for by its price
    bool rateCeiling{false};  // ED1
    MarketSim::AskRule asks{MarketSim::AskRule::Off};  // ED.2
    bool vellum{true};                                 // no rule: vellum stands on offer, as on w7's shelf
    double salesStandFor{SALES_STAND_FOR};
};
constexpr JointRules JOINT_OFF{};
constexpr JointRules JOINT_ON{true, true, true, true, true, true};

// ED1's proposal (briefs' E-live): the ceiling 1000 % of every band's value, levels 40 to 59 valued at 1,500
constexpr std::uint32_t RAISED_CEILING_PERCENT = 1000;
constexpr std::uint32_t RAISED_BAND_COPPER = 1500;
constexpr std::uint8_t RICH_BAND = 2;

enum JointGroup : std::uint32_t
{
    JOINT_LOOTERS = CHAIN_SCRIBES + 1,  // of potions, bolts and thread
    JOINT_USERS,                        // of elixirs and glyphs
    JOINT_MAKERS,                       // alchemists and glyph scribes, whose materials are given
    JOINT_BEGINNERS,
    JOINT_TAILORS,
    JOINT_NEWCOMERS,
    JOINT_SETTLED
};

// Copper a minute of a bot's whole income at the 10th, 50th and 90th percentile (w7, bots online an hour or more), over
// INCOME_PER_RATE, what w7's logged income is of the rate
constexpr double INCOME_PER_RATE = 1.27;
using IncomeSpread = std::array<double, 3>;
constexpr IncomeSpread LOW_INCOME = {36.0, 116.0, 217.0};
constexpr IncomeSpread MIDDLE_INCOME = {138.0, 335.0, 944.0};
constexpr double CRAFTER_INCOME = 635.0;  // [E] the band's value
constexpr double TOP_INCOME = 1270.0;     // [E] the band's value

// The rich band. w7: 28 of its 58 bots of levels 40 to 59 are at 40 to 42, and about half of their income is sales
struct RichBot
{
    std::uint32_t level{0};
    double income{0.0};  // copper a minute, w7's percentiles and points between; the first is [E], under ED1's floor
};
constexpr std::array<RichBot, 12> RICH_BOTS = {{{41, 500.0},
                                                {41, 991.0},
                                                {41, 1600.0},
                                                {41, 2210.0},
                                                {41, 3348.0},
                                                {44, 1242.0},
                                                {44, 2000.0},
                                                {44, 2759.0},
                                                {44, 2759.0},
                                                {44, 3500.0},
                                                {44, 4800.0},
                                                {44, 7171.0}}};
constexpr double RICH_OUTSIDE_SHARE = 0.5;   // w7: the rest is sales, which the simulation must bring
constexpr double RICH_PURSE_HOURS = 8.0;     // [E] of its income above its reserve at the start
constexpr double RICH_LOTS_PER_HOUR = 0.35;  // [E] pieces of gear a bot loots, about what the slots below use up
constexpr double RICH_SPENT_SHARE = 0.5;     // [E] of its outside income; the other half is gold for the house, so that
                                             // its worth limits a price and not its purse
constexpr std::uint32_t SLOTS_EACH = 3;      // [E] slots one of the items below stands for
// Real looted gear of level 40 and 41 (item levels 45 and 46), one a slot: shoulders, chest, waist, legs, wrists, sword
constexpr std::array<std::uint32_t, 6> RICH_GEAR = {14432, 14237, 14258, 14257, 14268, 15215};

constexpr std::uint32_t BEGINNERS = 20;
constexpr std::uint32_t BEGINNER_LEVEL = 8;
constexpr std::uint32_t BAG_SLOTS = 6;
constexpr double WORN_PIECES = 15.0;            // [E] pieces whose stats make up the gear strength
constexpr std::uint32_t WORN_BEHIND = 8;        // [E] item levels under the bot's that quests keep a slot at
constexpr double LOOTED_CLOTH_PER_HOUR = 0.24;  // [E] bolts, and as much thread, a looter brings: under the bags' need
constexpr std::uint32_t CLOTH_LOT = 5;
constexpr std::uint32_t JOINT_HERBS = 3;  // times USE_CASTS, for the more buyers

struct JointSources
{
    ChainParts chain;
    std::vector<UseGood> uses;
    std::vector<MarketSim::Goods> useGoods;
    GlyphMarket glyphs;
    std::vector<MarketSim::Goods> pieceGoods;  // the rich gear, the bag, bolts and thread
    std::vector<CraftedUses::Piece> pieces;    // the bag and the trousers, as a player makes them
};

// The bots' gear and bags. A worn piece falls an item level behind for each level's hours, at most WORN_BEHIND under
// the bot; a listed piece is a gear line at GearWorth::Worth, and what nobody lists is asked for by CraftedAsks
class JointPieces : public MarketSim::PieceSource
{
public:
    JointPieces(std::vector<MarketSim::Goods> const& goods, std::vector<CraftedUses::Piece> pieces, bool asks)
        : _pieces(std::move(pieces)), _asks(asks)
    {
        for (MarketSim::Goods const& row : goods)
            _levels[row.item] = row.itemLevel;
    }

    std::uint32_t LevelOf(std::uint32_t item) const override { return _levels.at(item); }

    std::vector<AuctionRules::BuyLine> Lines(AuctionIndex::Snapshot const& snapshot,
                                             MarketSim::PieceBuyer const& buyer) const override
    {
        auto const offerOf = [&snapshot](std::uint32_t item) -> std::uint64_t
        {
            AuctionIndex::ItemEntry const* entry = snapshot.Find(item);
            return entry ? entry->offers.cheapestUnitBuyout : 0;
        };
        std::vector<AuctionRules::BuyLine> lines;
        std::array<float, GearWorth::EQUIPMENT_SLOTS> lags{};
        std::uint32_t offered = 0;
        for (MarketSim::GearSlot const& slot : buyer.gear)
        {
            lags[PIECE_SLOT] = static_cast<float>(buyer.level) - static_cast<float>(WornLevel(slot, buyer));
            std::uint32_t const worth = WorthOf(slot.item, buyer);
            if (!worth || !offerOf(slot.item) ||
                std::any_of(lines.begin(), lines.end(),
                            [&slot](AuctionRules::BuyLine const& line) { return line.item == slot.item; }))
                continue;
            offered |= 1u << PIECE_SLOT;
            lines.push_back(GearWorth::GearLine(slot.item, worth, 0, buyer.weight));
        }
        if (!_asks)
            return lines;
        CraftedAsks::Buyer const asker{buyer.level, buyer.spendable, buyer.weight, false};
        if (std::optional<CraftedAsks::Ask> const ask = CraftedAsks::BagAsk(
                _pieces, asker, buyer.smallestBag >= BAG_SLOTS || offerOf(LINEN_BAG),
                [&](CraftedUses::Piece const& piece)
                { return CraftedAsks::Read{BagWorthTo(buyer), GearWorth::NO_SLOT, offerOf(piece.item), 0}; }))
            lines.push_back(AuctionRules::BagLine(ask->item, ask->worth, 0, buyer.weight));
        if (std::optional<CraftedAsks::Ask> const ask = CraftedAsks::GearAsk(
                _pieces, asker, lags, offered, [&](CraftedUses::Piece const& piece)
                { return CraftedAsks::Read{WorthOf(piece.item, buyer), PIECE_SLOT, offerOf(piece.item), 0}; },
                [](CraftedUses::Piece const&) { return true; }))
            lines.push_back(GearWorth::GearLine(ask->item, ask->worth, 0, buyer.weight));
        return lines;
    }

    std::optional<std::size_t> SlotFor(std::uint32_t item, MarketSim::PieceBuyer const& buyer) const override
    {
        std::optional<std::size_t> worst;
        for (std::size_t at = 0; at < buyer.gear.size(); ++at)
            if (buyer.gear[at].item == item &&
                (!worst || WornLevel(buyer.gear[at], buyer) < WornLevel(buyer.gear[*worst], buyer)))
                worst = at;
        return worst;
    }

private:
    static constexpr std::uint8_t PIECE_SLOT = 6;  // the legs, the only slot a player's piece here fits

    static double WornLevel(MarketSim::GearSlot const& slot, MarketSim::PieceBuyer const& buyer)
    {
        double const fallen =
            std::floor(std::max(buyer.hours - slot.since, 0.0) / GearWorth::HoursPerLevel(buyer.level));
        double const least = buyer.level > WORN_BEHIND ? buyer.level - WORN_BEHIND : 1.0;
        return std::max(static_cast<double>(slot.itemLevel) - fallen, least);
    }

    // For the slot the item fits that lags most
    std::uint32_t WorthOf(std::uint32_t item, MarketSim::PieceBuyer const& buyer) const
    {
        std::optional<std::size_t> const slot = SlotFor(item, buyer);
        if (!slot)
            return 0;
        GearWorth::WorthInput in;
        in.itemLevel = LevelOf(item);
        in.itemScore = static_cast<float>(WEARER_STATS_PER_LEVEL * in.itemLevel);
        in.wornScore = static_cast<float>(WEARER_STATS_PER_LEVEL * WornLevel(buyer.gear[*slot], buyer));
        in.level = buyer.level;
        in.summedScore = static_cast<float>(WORN_PIECES * WEARER_STATS_PER_LEVEL * in.level);
        in.earnCopperPerMinute = buyer.earn;
        in.hoursPerLevel = GearWorth::HoursPerLevel(in.level);
        return GearWorth::Worth(in);
    }

    static std::uint32_t BagWorthTo(MarketSim::PieceBuyer const& buyer)
    {
        WorldTravel::SlotBand const& band = WorldTravel::DEFAULT_SLOT_BANDS[WorldTravel::LevelBand(buyer.level)];
        WorldTravel::SlotRates rates = WorldTravel::CurrentRates(WorldTravel::SlotMeasure{}, band);
        rates.EarnCopperPerMinute = buyer.earn;
        return WorldTravel::BagWorth(rates, buyer.freeSlots, BAG_SLOTS, buyer.smallestBag, band.BagHorizonHours);
    }

    std::unordered_map<std::uint32_t, std::uint32_t> _levels;
    std::vector<CraftedUses::Piece> _pieces;
    bool _asks{false};
};

// The use wants of two sources: the kinds from `first` on are the second's
class JoinedUses : public MarketSim::UseSource
{
public:
    JoinedUses(std::shared_ptr<UseSource const> low, std::uint32_t first, std::shared_ptr<UseSource const> high)
        : _low(std::move(low)), _first(first), _high(std::move(high))
    {
    }

    std::vector<MarketSim::UseWant> Wants(std::uint32_t kind, AuctionIndex::Snapshot const& snapshot,
                                          std::function<std::uint32_t(std::uint32_t)> const& held,
                                          AuctionRules::CopperWeight weight, float earn) const override
    {
        return kind < _first ? _low->Wants(kind, snapshot, held, weight, earn)
                             : _high->Wants(kind - _first, snapshot, held, weight, earn);
    }
    std::vector<MarketSim::UseRate> const& Rates(std::uint32_t kind) const override
    {
        return kind < _first ? _low->Rates(kind) : _high->Rates(kind - _first);
    }
    bool Late(std::uint32_t kind, std::uint32_t item) const override
    {
        return kind < _first ? _low->Late(kind, item) : _high->Late(kind - _first, item);
    }

private:
    std::shared_ptr<UseSource const> _low;
    std::uint32_t _first{0};
    std::shared_ptr<UseSource const> _high;
};

// The five points of a spread the bots of a group take in turn
inline double IncomeAt(IncomeSpread const& spread, std::size_t at)
{
    std::array<double, 5> const points = {spread[0], (spread[0] + spread[1]) / 2.0, spread[1],
                                          (spread[1] + spread[2]) / 2.0, spread[2]};
    return points[at % points.size()] / INCOME_PER_RATE;
}

// A bot that keeps the lots and visits of the band it comes from, with `gross` copper a minute more in and out: its
// rate is real and its purse moves as in its own market
inline std::shared_ptr<MarketSim::Band const> LivingOf(MarketSim::Band band, double gross)
{
    band.incomePerHour += gross * WorldTravel::MINUTES_PER_HOUR;
    band.spendPerHour += gross * WorldTravel::MINUTES_PER_HOUR;
    return std::make_shared<MarketSim::Band const>(std::move(band));
}

inline MarketSim::Market JointMarket(JointRules const& rules, JointSources const& sources, double clockRate,
                                     std::uint32_t seed, double hours = RUN_HOURS)
{
    bool const seesAsks = rules.asks != MarketSim::AskRule::Off;
    MarketSim::Market market = CraftedUseMarket(sources.uses, sources.useGoods, sources.chain.index, clockRate, seed,
                                                rules.uses, false, {&sources.glyphs});
    ChainRules chainRules{rules.scrollWorth, rules.scrollWorth, 1.0, rules.vellum};
    chainRules.seesAsks = seesAsks;
    MarketSim::Market chain = EnchantMarket(sources.chain, chainRules, clockRate, seed, hours);
    market.hours = hours;
    market.asks = rules.asks;
    market.lastListing = rules.lastListing;
    market.measuresRates = true;

    // the use market's looters also bring the tailors' bolts and thread
    MarketSim::Band& loot = market.bands[SELLER_BAND];
    double const cloth = LOOTED_CLOTH_PER_HOUR / CLOTH_LOT;
    double const potions = loot.lotsPerHour / 2.0;
    loot.mix = {{LOOTED_POTION, LOOTED_LOT, potions},
                {LOOTED_HEALING, LOOTED_LOT, potions},
                {BOLT, CLOTH_LOT, cloth},
                {THREAD, CLOTH_LOT, cloth}};
    loot.lotsPerHour = 2.0 * (potions + cloth);

    auto const grossOf = [](std::uint8_t band, std::size_t at)
    {
        switch (band)
        {
            case SELLER_BAND:
                return IncomeAt(LOW_INCOME, at);
            case BUYER_BAND:
                return IncomeAt(MIDDLE_INCOME, at);
            case RESALE_BAND:
                return CRAFTER_INCOME / INCOME_PER_RATE;
            default:
                return TOP_INCOME / INCOME_PER_RATE;
        }
    };
    for (std::size_t at = 0; at < market.bots.size(); ++at)
    {
        MarketSim::BotSetup& bot = market.bots[at];
        bot.living = LivingOf(market.bands[bot.band], grossOf(bot.band, at));
        bot.group = bot.crafts ? JOINT_MAKERS : bot.useKind ? JOINT_USERS : JOINT_LOOTERS;
        for (auto& [item, units] : bot.reagents)
            units *= JOINT_HERBS;
    }
    for (std::size_t at = 0; at < chain.bots.size(); ++at)
    {
        MarketSim::BotSetup bot = chain.bots[at];
        bot.living = LivingOf(chain.bands[bot.band], grossOf(bot.band, at));
        if (auto const crafter = std::dynamic_pointer_cast<SaleCrafter>(bot.crafts); crafter && !rules.inputs)
            crafter->BuyNoInputs();
        market.bots.push_back(std::move(bot));
    }
    market.wears = chain.wears;
    market.disenchantEach = chain.disenchantEach;

    std::unordered_map<std::uint32_t, MarketSim::Goods> known;
    for (MarketSim::Goods const& row : market.goods)
        known.emplace(row.item, row);
    for (std::vector<MarketSim::Goods> const* rows : {&sources.chain.goods, &sources.pieceGoods})
        for (MarketSim::Goods const& row : *rows)
            if (known.emplace(row.item, row).second)
                market.goods.push_back(row);
    std::unordered_map<std::uint32_t, std::uint32_t> sell;
    for (auto const& [item, row] : known)
        sell[item] = row.sellPrice;

    MarketSim::Band quiet;
    quiet.visitsPerHour = VISITS_PER_HOUR;
    for (std::uint32_t at = 0; at < BEGINNERS; ++at)
    {
        double const gross = IncomeAt(LOW_INCOME, at);
        MarketSim::BotSetup bot =
            BotOf(MarketSim::BuyerType::Plain, SELLER_BAND,
                  static_cast<std::uint64_t>(gross * WorldTravel::MINUTES_PER_HOUR * RICH_PURSE_HOURS), 0);
        bot.living = LivingOf(quiet, gross);
        bot.group = JOINT_BEGINNERS;
        bot.level = BEGINNER_LEVEL;
        bot.wearsPieces = true;
        double const age = static_cast<double>(at) / BEGINNERS;
        bot.smallestBag = BAG_SLOTS;
        bot.bagSince = -age * WorldTravel::DEFAULT_SLOT_BANDS[SELLER_BAND].BagHorizonHours;
        bot.gear = {{LINEN_PANTS, BEGINNER_LEVEL, -age * WORN_BEHIND * GearWorth::HoursPerLevel(BEGINNER_LEVEL)}};
        market.bots.push_back(bot);
    }
    market.ladder = {{LINEN_BAG, BAG_SLOTS, 0, false}};

    SkillPath::PathBot tailor;
    tailor.level = 20;
    tailor.cls = 8;
    tailor.skills = {{TAILORING, 150, 150}};
    tailor.knownRecipes = {BAG_SPELL, PANTS_SPELL};
    for (std::uint32_t at = 0; at < SALE_CRAFTERS; ++at)
    {
        MarketSim::BotSetup bot = BotOf(MarketSim::BuyerType::Plain, RESALE_BAND, FLUSH_MONEY, RESERVE);
        bot.living = LivingOf(quiet, grossOf(RESALE_BAND, at));
        bot.group = JOINT_TAILORS;
        bot.buysInputs = true;
        bot.townRun = true;
        bot.crafts = std::make_shared<SaleCrafter>(sources.chain.index, tailor, sell, market.fees, market.config,
                                                   std::unordered_map<std::uint32_t, std::uint32_t>{
                                                       {LINEN_BAG, 1}, {LINEN_PANTS, 1}, {BOLT, 20}, {THREAD, 20}},
                                                   rules.inputs);
        market.bots.push_back(bot);
    }

    std::uint32_t const richKind = 4;  // after the two use kinds and the two glyph kinds
    market.uses = std::make_shared<JoinedUses>(
        market.uses, richKind,
        std::make_shared<CraftedUseSource>(
            sources.uses,
            std::vector<UseBuyer>{{1, static_cast<std::uint8_t>(RICH_BOTS.front().level), ItemUse::Role::Melee},
                                  {1, static_cast<std::uint8_t>(RICH_BOTS.back().level), ItemUse::Role::Melee}},
            rules.uses));
    MarketSim::Band rich = quiet;
    for (std::uint32_t const item : RICH_GEAR)
        rich.mix.push_back({item, 1, 1.0});
    double mean = 0.0;
    for (RichBot const& one : RICH_BOTS)
        mean += one.income / static_cast<double>(RICH_BOTS.size());
    for (std::size_t at = 0; at < RICH_BOTS.size(); ++at)
    {
        RichBot const& one = RICH_BOTS[at];
        double const rate = one.income / INCOME_PER_RATE;
        MarketSim::BotSetup bot = BotOf(
            MarketSim::BuyerType::Plain, RICH_BAND,
            RESERVE + static_cast<std::uint64_t>(rate * WorldTravel::MINUTES_PER_HOUR * RICH_PURSE_HOURS), RESERVE);
        rich.lotsPerHour = RICH_LOTS_PER_HOUR * one.income / mean;  // who earns more also finds more
        double const outside = rate * RICH_OUTSIDE_SHARE;
        rich.incomePerHour = outside * (1.0 - RICH_SPENT_SHARE) * WorldTravel::MINUTES_PER_HOUR;
        bot.living = LivingOf(rich, outside * RICH_SPENT_SHARE);
        bot.salesStandFor = rules.salesStandFor;
        bool const newcomer = one.level == RICH_BOTS.front().level;
        bot.group = newcomer ? JOINT_NEWCOMERS : JOINT_SETTLED;
        bot.useKind = richKind + (newcomer ? 0 : 1);
        bot.level = one.level;
        bot.wearsPieces = true;
        double const life = ScrollWearers::Life(one.level);
        double const age = static_cast<double>(at) / static_cast<double>(RICH_BOTS.size());
        bot.worn = {{CHEST, -age * life}, {WRISTS, (age - 1.0) * life}};
        for (std::size_t slot = 0; slot < RICH_GEAR.size() * SLOTS_EACH; ++slot)
            bot.gear.push_back({RICH_GEAR[slot % RICH_GEAR.size()], one.level,
                                -static_cast<double>((at + slot) % WORN_BEHIND) * GearWorth::HoursPerLevel(one.level)});
        market.bots.push_back(bot);
    }
    if (hours > RUN_HOURS)  // the given materials last a longer run too
        for (MarketSim::BotSetup& bot : market.bots)
            for (auto& [item, units] : bot.reagents)
                units = static_cast<std::uint32_t>(units * hours / RUN_HOURS);
    if (rules.rateCeiling)
    {
        for (MarketSim::Band& band : market.bands)
            band.slots.EarnCeilingPercent = RAISED_CEILING_PERCENT;
        market.bands[RICH_BAND].slots.EarnCopperPerMinute = RAISED_BAND_COPPER;
    }
    std::vector<MarketSim::Goods> gear = sources.pieceGoods;
    gear.insert(gear.end(), sources.chain.goods.begin(), sources.chain.goods.end());
    market.pieces = std::make_shared<JointPieces>(gear, sources.pieces, rules.askedPieces);

    if (seesAsks)
        for (MarketSim::BotSetup const& bot : market.bots)
            if (auto const crafter = std::dynamic_pointer_cast<SaleCrafter>(bot.crafts))
                crafter->SeeAsks();
    return market;
}
}  // namespace MarketStates

#endif
