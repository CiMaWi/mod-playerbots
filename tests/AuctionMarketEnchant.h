/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AUCTIONMARKETENCHANT_H
#define _PLAYERBOT_AUCTIONMARKETENCHANT_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AuctionMarketSim.h"
#include "AuctionMarketStates.h"
#include "AuctionMarketUses.h"
#include "CraftedAsks.h"
#include "CraftedUses.h"
#include "EnchantRules.h"
#include "GreenBuyRules.h"
#include "ScrollWorthRules.h"

// Economy 2 ED2a (EC.19) in the market simulation: the chain green, dust, scroll, wearer (--preset enchant). Sellers
// loot greens; enchanters buy them for the asks on their yields, break them down, sell the dust and make scrolls of
// bought dust and vellum; scribes make the vellum; two enchanters on their skill path want dust and vellum, so their
// asks start the chain (a crafter's input leaves no ask); wearers buy or ask for scrolls. The items, recipes and
// reference values are the fixtures' real ones; every other number is an assumption [E]
namespace MarketStates
{
constexpr std::uint32_t GREEN = LINEN_PANTS;
constexpr std::uint32_t GREEN_GROUP = 1;  // its DisenchantID
constexpr std::uint32_t DUST = 10940;
constexpr std::uint32_t ESSENCE = 10938;
constexpr std::uint32_t VELLUM = 38682;
constexpr std::uint32_t VELLUM_SPELL = 52739;
constexpr std::uint16_t ENCHANTING = 333;

// A scroll of the market: the enchant's stat points are its score (gear-worth-selftest's score model)
struct ScrollKind
{
    std::uint32_t item{0};
    std::uint32_t spell{0};
    std::uint8_t slot{0};
    float score{0.0f};
};
constexpr std::uint8_t CHEST = 4;
constexpr std::uint8_t WRISTS = 8;
constexpr std::array<ScrollKind, 3> SCROLLS = {{{38679, 7418, WRISTS, 0.5f},   // 5 health
                                                {38771, 7457, WRISTS, 1.0f},   // 1 stamina
                                                {38773, 7748, CHEST, 1.5f}}};  // 15 health
constexpr std::array<std::uint32_t, 4> CHAIN_MATERIALS = {GREEN, DUST, ESSENCE, VELLUM};

constexpr std::uint32_t WEARER_LEVEL = 25;
constexpr std::uint32_t WEARER_AHEAD = 2;  // [E] a new piece's item levels above the bot
constexpr float WEARER_PIECES = 14.0f;     // [E] with the next, the score of everything worn
constexpr float WEARER_STATS_PER_LEVEL = 0.45f;
constexpr std::uint64_t WEARER_RESERVE = 91330;      // night lab5-20261125-175728's median at levels 20 to 39
constexpr std::uint64_t WEARER_SPENDABLE = 5993783;  // the same night's median purse above it
// [E] the wearers' spendable gold as a share of that median: a spread around it, and five poor ones (5,000 to 600,000)
constexpr std::array<double, 20> WEARER_PURSES = {0.00083, 0.0033, 0.01, 0.03, 0.1,  0.25, 0.33, 0.5, 0.6, 0.75,
                                                  0.9,     1.0,    1.0,  1.1,  1.25, 1.5,  1.75, 2.0, 2.5, 3.0};
constexpr std::size_t POOR_WEARERS = 5;
constexpr double WEARER_INCOME = POOR_INCOME;   // [E] copper an hour left after a wearer's other spending
constexpr double GREENS_PER_SELLER_HOUR = 0.5;  // [E]
constexpr std::uint32_t PATH_ENCHANTERS = 2;
constexpr std::uint32_t ENCHANTERS = 2;
constexpr std::uint32_t SCRIBES = 2;
constexpr std::uint32_t PATH_DUST = 20;        // [E] units a path enchanter keeps on hand, a stack
constexpr double PATH_DUST_PER_HOUR = 1.0;     // [E]
constexpr std::uint32_t PATH_VELLUM = 5;       // [E]
constexpr double PATH_VELLUM_PER_HOUR = 0.25;  // [E]
constexpr std::uint32_t SCRIBE_CASTS = 2000;   // [E] vellums a scribe holds ink and parchment for

enum ChainGroup : std::uint32_t
{
    CHAIN_SELLERS = 1,
    CHAIN_RICH,
    CHAIN_POOR,
    CHAIN_PATH,
    CHAIN_ENCHANTERS,
    CHAIN_SCRIBES
};

// [E] with inputsLooted: units a seller loots an hour
constexpr double LOOTED_DUST = 1.0;
constexpr double LOOTED_ESSENCE = 0.4;
constexpr double LOOTED_VELLUM = 0.3;

// The new rules, each alone switchable; off is the server's behaviour today. The last two change the market and find
// the link that stops the chain
struct ChainRules
{
    bool yieldAsks{false};     // dust and essences are worth their asks; greens are bought for them
    bool share{false};         // a scroll is worth a share of the purse
    bool asksByPrice{false};   // a scroll is asked for where the price, not the worth, passes its reference value
    double shareFactor{1.0};   // times ScrollWorth::SPEND_SHARE
    bool dustFloor{true};      // a green's seller never lists under what its dust brings (AH.45, live)
    bool inputsLooted{false};  // sellers bring dust, essence and vellum too, so the scrolls' inputs stand on offer
    // The two remedies for the stalled chain, proposed: an enchanter asks for the inputs and greens it finds nowhere,
    // and a green's floor leaves the enchanter who breaks it down its margin
    bool inputAsks{false};
    MarketSim::GreenFloor greenFloor{MarketSim::GreenFloor::Worth};
};
constexpr ChainRules CHAIN_OFF{};
constexpr ChainRules CHAIN_ON{true, true, true, 1.0};
constexpr ChainRules CHAIN_SUPPLIED{true, true, true, 1.0, true, true};
constexpr ChainRules RemedyRules(bool inputAsks, MarketSim::GreenFloor floor)
{
    return {true, true, true, 1.0, true, false, inputAsks, floor};
}

struct ChainParts
{
    std::shared_ptr<Recipes::RecipeIndex const> index;
    std::vector<MarketSim::Goods> goods;
    std::vector<CraftedUses::Upgrade> scrolls;  // with their reference values
    std::uint64_t dustReference{0};
    std::uint64_t vellumReference{0};
};

// What a disenchant of one green brings at auction, 0 where no yield can be listed for anything
// (ItemUsageValue.cpp DisenchantYieldsOf without a path)
inline std::uint64_t DisenchantEach(Recipes::Process const& process, ::Market::View const& view, bool yieldAsks)
{
    std::vector<WorldTravel::OutletYield> yields;
    bool listed = false;
    for (Recipes::Yield const& yield : process.yields)
    {
        auto const proceeds = static_cast<std::uint32_t>(yieldAsks ? view.YieldProceedsOf(yield.item, 0)
                                                                   : view.ProceedsOf(yield.item, 0));
        listed = listed || proceeds;
        yields.push_back({yield.expected, WorldTravel::YieldWorthEach(0, 0, proceeds)});
    }
    return listed ? WorldTravel::DisenchantWorth(yields) : 0;
}

// An enchanter: the scrolls as any sale craft; then, with the share its scrolls' inputs left, greens for the asks on
// their yields (GreenBuy::DecideForAsks)
class EnchanterSource : public SaleCrafter
{
public:
    EnchanterSource(std::shared_ptr<Recipes::RecipeIndex const> index, SkillPath::PathBot bot,
                    std::unordered_map<std::uint32_t, std::uint32_t> sell, AuctionRules::Fees fees,
                    AuctionConfig config, std::unordered_map<std::uint32_t, std::uint32_t> stacks, bool greens)
        : SaleCrafter(std::move(index), std::move(bot), std::move(sell), fees, config, std::move(stacks), true),
          _relistLimit(config.RelistLimit),
          _greens(greens)
    {
    }

    MarketSim::InputPlan Inputs(AuctionIndex::Snapshot const& snapshot, MarketSim::CrafterOwn const& own,
                                std::uint64_t spendable) const override
    {
        MarketSim::InputPlan plan = SaleCrafter::Inputs(snapshot, own, spendable);
        Recipes::Process const* process = _greens ? _index->DisenchantOf(GREEN_GROUP) : nullptr;
        if (!process)
            return plan;
        auto const unitsOf = [](std::map<std::uint32_t, std::uint32_t> const& units, std::uint32_t item)
        {
            auto const found = units.find(item);
            return found == units.end() ? 0u : found->second;
        };
        std::vector<GreenBuy::AskedYield> yields;
        for (Recipes::Yield const& yield : process->yields)
            yields.push_back({yield.item,
                              static_cast<std::uint32_t>(SellOf(yield.item)),
                              {unitsOf(own.standing, yield.item), unitsOf(own.stock, yield.item)},
                              !own.stepsOf || own.stepsOf(yield.item) <= _relistLimit});
        GreenBuy::Asked asked = GreenBuy::AskedFor(ViewOf(snapshot), yields);
        GreenBuy::Expect(*process, own.reagents ? unitsOf(*own.reagents, GREEN) : 0, asked.lacking);
        AuctionIndex::ItemEntry const* entry = snapshot.Find(GREEN);
        std::uint32_t const price = entry ? entry->offers.cheapestUnitBuyout : 0;
        SaleInputs::Choice const choice = GreenBuy::DecideForAsks(*process, asked, price, spendable, plan.committed);
        plan.decisions.emplace_back(GREEN, choice.reason);
        if (choice.reason == SaleInputs::Reason::NoOffer)
            plan.unoffered.push_back(GREEN);
        if (_asksInputs && choice.reason == SaleInputs::Reason::NoOffer)
            for (SaleInputs::InputAsk const& ask :
                 GreenBuy::AskForGreens(*process, asked, GREEN, KnownPrice(snapshot, GREEN), spendable, plan.committed)
                     .asks)
                SaleInputs::AddAsk(plan.asks, ask);
        if (_asksInputs &&
            (choice.reason == SaleInputs::Reason::NoAsks || choice.reason == SaleInputs::Reason::Answered ||
             choice.reason == SaleInputs::Reason::GivenUp))
            plan.settled.push_back(GREEN);
        plan.committed += choice.spendCap;
        AuctionIndex::ItemEntry const* dust = snapshot.Find(DUST);
        if (choice.casts)
            plan.lines.push_back({AuctionRules::LineOf(AuctionRules::LineOwner::SaleInput, GREEN, choice.casts,
                                                       SaleInputs::LimitEach(price, choice), -1.0, 1.0f, 0),
                                  dust && !dust->unmet.Empty() ? DUST : ESSENCE});
        return plan;
    }

    double GivenAway(AuctionIndex::Snapshot const& snapshot, SaleInputs::InputAsk const& ask) const override
    {
        if (ask.item != GREEN)
            return SaleCrafter::GivenAway(snapshot, ask);
        double offered = 0.0;
        for (Recipes::Yield const& yield : _index->DisenchantOf(GREEN_GROUP)->yields)
            if (AuctionIndex::ItemEntry const* entry = snapshot.Find(yield.item))
                offered += yield.expected * ::Market::AskedEach(entry->unmet);
        return offered > 0.0 ? static_cast<double>(ask.limitEach) / offered : 1.0;
    }

    std::vector<std::pair<std::uint32_t, double>> Breaks(std::uint32_t item) const override
    {
        std::vector<std::pair<std::uint32_t, double>> yields;
        Recipes::Process const* process = item == GREEN ? _index->DisenchantOf(GREEN_GROUP) : nullptr;
        if (process)
            for (Recipes::Yield const& yield : process->yields)
                yields.emplace_back(yield.item, yield.expected);
        return yields;
    }

private:
    std::uint32_t _relistLimit;
    bool _greens;
};

// The level 25 wearers. A visit's scroll line mirrors EnchantPieces.cpp ScrollLineAt (a listed scroll by
// ScrollWorth::Choose) and AskAt (else the ask of CraftedAsks::UpgradeAsk). A piece starts WEARER_AHEAD item levels
// above the bot and falls behind by one each level's hours; at none left (GearWorth::HoursWorn) a bare one replaces it
class ScrollWearers : public MarketSim::WearSource
{
public:
    ScrollWearers(std::vector<CraftedUses::Upgrade> scrolls, ChainRules rules)
        : _scrolls(std::move(scrolls)), _rules(rules)
    {
    }

    static double Life()
    {
        return static_cast<double>(WEARER_AHEAD + GearWorth::OUTGROWN_LEVELS) * GearWorth::HoursPerLevel(WEARER_LEVEL);
    }

    void Renew(std::vector<MarketSim::WornPiece>& worn, double hours) const override
    {
        for (MarketSim::WornPiece& piece : worn)
            while (hours - piece.since >= Life())
                piece = {piece.slot, piece.since + Life(), 0, 0.0f};
    }

    std::optional<MarketSim::ScrollWant> Want(AuctionIndex::Snapshot const& snapshot,
                                              MarketSim::Wearer const& wearer) const override
    {
        ScrollWorth::Bot const bot = BotOf(wearer, wearer.spendable);
        std::vector<GearWorth::Offer> offers;
        for (ScrollKind const& scroll : SCROLLS)
        {
            AuctionIndex::ItemEntry const* entry = snapshot.Find(scroll.item);
            ScrollWorth::Target const target = ScrollWorth::Best(PiecesOf(wearer, scroll), EnchantOf(scroll), bot);
            if (!entry || !target.worth)
                continue;
            for (AuctionIndex::OfferLine const& lot : entry->offers.cheapest)
            {
                if (lot.houseId != wearer.houseId || lot.endTime < wearer.now || lot.bidder == wearer.guid)
                    continue;
                auto const price = static_cast<std::uint32_t>(
                    std::min<std::uint64_t>(AuctionRules::RankPrice(lot), std::numeric_limits<std::uint32_t>::max()));
                offers.push_back(
                    ScrollWorth::OfferOf(scroll.item, scroll.slot, target.worth, price, wearer.weight, target.bound));
            }
        }
        std::uint32_t item = 0;
        if (!offers.empty())
            item = offers[ScrollWorth::Choose(offers, wearer.spendable)].item;
        else if (std::optional<CraftedAsks::Ask> const ask = CraftedAsks::UpgradeAsk(
                     _scrolls, {WEARER_LEVEL, wearer.spendable, wearer.weight, _rules.asksByPrice}, false,
                     [&](CraftedUses::Upgrade const& one)
                     {
                         ScrollKind const& scroll = KindOf(one.item);
                         ScrollWorth::Target const target =
                             ScrollWorth::Best(PiecesOf(wearer, scroll), EnchantOf(scroll), bot);
                         return CraftedAsks::Read{target.worth, scroll.slot, 0, target.bound};
                     }))
            item = ask->item;
        if (!item)
            return std::nullopt;

        ScrollKind const& scroll = KindOf(item);
        std::vector<ScrollWorth::Piece> const pieces = PiecesOf(wearer, scroll);
        ScrollWorth::Target const target = ScrollWorth::Best(pieces, EnchantOf(scroll), bot);
        ScrollWorth::Bot timeOnly = bot;
        timeOnly.spendable = 0;
        MarketSim::ScrollWant want;
        want.line = GearWorth::GearLine(item, target.worth, target.bound, wearer.weight);
        want.worth = target.worth;
        want.byShare = target.bound > 0;
        want.timeWorth = ScrollWorth::WorthOn(pieces[target.piece], EnchantOf(scroll), timeOnly);
        // the plan's words, apart from the rule
        double const added = scroll.score - pieces[target.piece].piece.presentScore;
        double const gain = added / (bot.summedScore + added);
        if (_rules.share)
            want.share = ScrollWorth::SPEND_SHARE * _rules.shareFactor * static_cast<double>(wearer.spendable) *
                         std::min(gain / ScrollWorth::FULL_GAIN, 1.0);
        return want;
    }

    // The server's rule for a held scroll (EnchantPieces::ScrollUsesOf, ScrollWorth::Applies), its worth read with the
    // scroll's typical price back in the purse it was paid from
    std::optional<MarketSim::PutOn> PieceFor(AuctionIndex::Snapshot const& snapshot, std::uint32_t item,
                                             MarketSim::Wearer const& wearer) const override
    {
        ScrollKind const& scroll = KindOf(item);
        AuctionIndex::ItemEntry const* entry = snapshot.Find(item);
        std::uint32_t const typical = entry ? entry->typical.unitPrice : 0;
        ScrollWorth::Target const target =
            ScrollWorth::Best(PiecesOf(wearer, scroll), EnchantOf(scroll), BotOf(wearer, wearer.spendable + typical));
        if (target.piece == ScrollWorth::NO_PIECE || !ScrollWorth::Applies(target.worth, typical, wearer.weight))
            return std::nullopt;
        return MarketSim::PutOn{target.piece, scroll.spell, scroll.score};
    }

private:
    static ScrollKind const& KindOf(std::uint32_t item)
    {
        return *std::find_if(SCROLLS.begin(), SCROLLS.end(),
                             [item](ScrollKind const& scroll) { return scroll.item == item; });
    }

    static EnchantRules::Enchant EnchantOf(ScrollKind const& scroll) { return {scroll.spell, 0, true}; }

    ScrollWorth::Bot BotOf(MarketSim::Wearer const& wearer, std::uint64_t spendable) const
    {
        ScrollWorth::Bot bot;
        bot.summedScore = WEARER_PIECES * WEARER_STATS_PER_LEVEL * static_cast<float>(WEARER_LEVEL);
        for (MarketSim::WornPiece const& piece : wearer.worn)
            bot.summedScore += piece.score;
        bot.level = WEARER_LEVEL;
        bot.earnCopperPerMinute = static_cast<float>(WorldTravel::DEFAULT_SLOT_BANDS[BUYER_BAND].EarnCopperPerMinute);
        bot.hoursPerLevel = GearWorth::HoursPerLevel(WEARER_LEVEL);
        bot.spendable =
            _rules.share ? static_cast<std::uint64_t>(std::llround(static_cast<double>(spendable) * _rules.shareFactor))
                         : 0;
        bot.priceShare = AuctionRules::PriceShare(wearer.weight);
        return bot;
    }

    static std::vector<ScrollWorth::Piece> PiecesOf(MarketSim::Wearer const& wearer, ScrollKind const& scroll)
    {
        std::vector<ScrollWorth::Piece> pieces;
        for (MarketSim::WornPiece const& worn : wearer.worn)
        {
            ScrollWorth::Piece piece;
            piece.itemLevel = WEARER_LEVEL + WEARER_AHEAD -
                              static_cast<std::uint32_t>(std::max(wearer.hours - worn.since, 0.0) /
                                                         GearWorth::HoursPerLevel(WEARER_LEVEL));
            piece.piece.slot = worn.slot;
            piece.piece.fits = worn.slot == scroll.slot;
            piece.piece.level = piece.itemLevel;
            piece.piece.present = wearer.forgetsPresent ? 0 : worn.enchant;
            piece.piece.presentScore = wearer.forgetsPresent ? 0.0f : worn.score;
            piece.piece.score = scroll.score;
            pieces.push_back(piece);
        }
        return pieces;
    }

    std::vector<CraftedUses::Upgrade> _scrolls;
    ChainRules _rules;
};

inline MarketSim::Market EnchantMarket(ChainParts const& parts, ChainRules const& rules, double clockRate,
                                       std::uint32_t seed, double hours = RUN_HOURS)
{
    MarketSim::Market market;
    market.seed = seed;
    market.hours = hours;
    market.fees.rates.time = static_cast<float>(clockRate);
    market.fees.rates.deposit = static_cast<float>(clockRate);
    market.goods = parts.goods;
    for (std::size_t band = 0; band < market.bands.size(); ++band)
    {
        market.bands[band].slots = WorldTravel::DEFAULT_SLOT_BANDS[band];
        market.bands[band].visitsPerHour = VISITS_PER_HOUR;
    }
    market.bands[SELLER_BAND].mix = {{GREEN, 1, GREENS_PER_SELLER_HOUR}};
    if (rules.inputsLooted)
    {
        double const greens = GREENS_PER_SELLER_HOUR;
        market.bands[SELLER_BAND].mix = {
            {GREEN, 1, greens}, {DUST, 2, LOOTED_DUST / 2.0}, {ESSENCE, 1, LOOTED_ESSENCE}, {VELLUM, 1, LOOTED_VELLUM}};
    }
    for (MarketSim::Arrival const& arrival : market.bands[SELLER_BAND].mix)
        market.bands[SELLER_BAND].lotsPerHour += arrival.weight;
    market.bands[BUYER_BAND].incomePerHour = WEARER_INCOME;

    std::unordered_map<std::uint32_t, std::uint32_t> sell;
    for (MarketSim::Goods const& goods : parts.goods)
        sell[goods.item] = goods.sellPrice;
    std::unordered_map<std::uint32_t, std::uint32_t> stacks = {{DUST, 20}, {ESSENCE, 10}, {VELLUM, 20}};
    SkillPath::PathBot enchanter;
    enchanter.level = 40;
    enchanter.cls = 8;
    enchanter.skills = {{ENCHANTING, 225, 225}};
    SkillPath::PathBot scribe = enchanter;
    scribe.skills = {{INSCRIPTION, 225, 225}};
    for (ScrollKind const& scroll : SCROLLS)
    {
        enchanter.knownRecipes.push_back(Recipes::ScrollKey(scroll.spell));
        stacks[scroll.item] = 5;
    }
    scribe.knownRecipes = {VELLUM_SPELL};
    MarketSim::BotSetup maker = BotOf(MarketSim::BuyerType::Plain, RESALE_BAND, FLUSH_MONEY, RESERVE);
    for (Recipes::Recipe const& recipe : parts.index->Recipes())
        for (SkillPath::PathBot* const bot : {&enchanter, &scribe})
        {
            if (std::find(bot->knownRecipes.begin(), bot->knownRecipes.end(), recipe.spell) == bot->knownRecipes.end())
                continue;
            bot->categoriesHeld.insert(bot->categoriesHeld.end(), recipe.toolCategories.begin(),
                                       recipe.toolCategories.end());
            if (recipe.spell == VELLUM_SPELL)
                for (Recipes::ItemCount const& reagent : recipe.reagents)
                    maker.reagents[reagent.item] = reagent.count * SCRIBE_CASTS;
        }

    for (std::uint32_t seller = 0; seller < SELLERS; ++seller)
    {
        market.bots.push_back(BotOf(MarketSim::BuyerType::Plain, SELLER_BAND, SELLER_MONEY, 0));
        market.bots.back().group = CHAIN_SELLERS;
    }
    for (std::size_t at = 0; at < WEARER_PURSES.size(); ++at)
    {
        MarketSim::BotSetup bot = BotOf(
            MarketSim::BuyerType::Plain, BUYER_BAND,
            WEARER_RESERVE + static_cast<std::uint64_t>(WEARER_PURSES[at] * static_cast<double>(WEARER_SPENDABLE)),
            WEARER_RESERVE);
        double const age = ScrollWearers::Life() * static_cast<double>(at) / static_cast<double>(WEARER_PURSES.size());
        bot.worn = {{CHEST, -age}, {WRISTS, age - ScrollWearers::Life()}};
        bot.group = at < POOR_WEARERS ? CHAIN_POOR : CHAIN_RICH;
        market.bots.push_back(bot);
    }
    for (std::uint32_t at = 0; at < PATH_ENCHANTERS; ++at)
    {
        MarketSim::BotSetup bot =
            BotOf(MarketSim::BuyerType::Plain, BUYER_BAND, WEARER_RESERVE + WEARER_SPENDABLE, WEARER_RESERVE);
        auto const path = [](std::uint32_t item, std::uint32_t units, std::uint64_t reference)
        {
            auto const each = static_cast<std::uint32_t>(reference);
            return AuctionRules::PathLine(item, units, each, each, {1.0f, 1.0f}, 0, 0);
        };
        bot.renewals = {RenewalOf(path(DUST, PATH_DUST, parts.dustReference), PATH_DUST_PER_HOUR),
                        RenewalOf(path(VELLUM, PATH_VELLUM, parts.vellumReference), PATH_VELLUM_PER_HOUR)};
        bot.townRun = true;
        bot.group = CHAIN_PATH;
        market.bots.push_back(bot);
    }
    auto const enchants = std::make_shared<EnchanterSource>(parts.index, enchanter, sell, market.fees, market.config,
                                                            stacks, rules.yieldAsks);
    if (rules.inputAsks)
    {
        std::unordered_map<std::uint32_t, std::uint32_t> references;
        for (MarketSim::Goods const& goods : parts.goods)
            references[goods.item] = static_cast<std::uint32_t>(goods.reference);
        enchants->AskForInputs(std::move(references));
    }
    for (std::uint32_t at = 0; at < ENCHANTERS; ++at)
    {
        MarketSim::BotSetup bot = BotOf(MarketSim::BuyerType::Plain, RESALE_BAND, FLUSH_MONEY, RESERVE);
        bot.buysInputs = true;
        bot.townRun = true;
        bot.crafts = enchants;
        bot.group = CHAIN_ENCHANTERS;
        market.bots.push_back(bot);
    }
    maker.crafts = std::make_shared<SaleCrafter>(parts.index, scribe, sell, market.fees, market.config, stacks);
    maker.group = CHAIN_SCRIBES;
    for (std::uint32_t at = 0; at < SCRIBES; ++at)
        market.bots.push_back(maker);

    market.wears = std::make_shared<ScrollWearers>(parts.scrolls, rules);
    market.greenFloor = rules.greenFloor;
    if (!rules.dustFloor)
        return market;
    market.disenchantEach = [index = parts.index, fees = market.fees, config = market.config,
                             yieldAsks = rules.yieldAsks,
                             cached = std::make_shared<std::pair<std::uint64_t, std::uint64_t>>()](
                                AuctionIndex::Snapshot const& snapshot, std::uint32_t item) -> std::uint64_t
    {
        if (item != GREEN)
            return 0;
        if (cached->first != snapshot.sequence || !snapshot.sequence)
        {
            ::Market::View const view{std::make_shared<AuctionIndex::Snapshot const>(snapshot), fees, config, {}};
            *cached = {snapshot.sequence, DisenchantEach(*index->DisenchantOf(GREEN_GROUP), view, yieldAsks)};
        }
        return cached->second;
    };
    return market;
}

// A shelf of planted scrolls and nothing else, for the wearers' invariants over ten hours: bracer scrolls that pay and
// chest scrolls a little over the median purse's share. Ten wearers of that purse carry the weaker bracer enchant;
// four with a bare bracer have less to spend than its scroll costs
constexpr std::uint32_t SHELF_BRACER = 900;
constexpr std::uint32_t SHELF_CHEST = 56700;

inline MarketSim::Market ScrollShelfMarket(ChainParts const& parts, std::uint32_t seed)
{
    MarketSim::Market market;
    market.seed = seed;
    market.hours = 10.0;
    market.goods = parts.goods;
    for (std::size_t band = 0; band < market.bands.size(); ++band)
    {
        market.bands[band].slots = WorldTravel::DEFAULT_SLOT_BANDS[band];
        market.bands[band].visitsPerHour = 1.0;
    }
    market.bots.push_back(BotOf(MarketSim::BuyerType::Plain, SELLER_BAND, SELLER_MONEY, 0));
    for (std::uint32_t lot = 0; lot < 20; ++lot)
    {
        market.planted.push_back({0, {SCROLLS[1].item, 1}, SHELF_BRACER, 48});
        market.planted.push_back({0, {SCROLLS[2].item, 1}, SHELF_CHEST, 48});
    }
    for (std::uint32_t at = 0; at < 14; ++at)
    {
        bool const poor = at >= 10;
        MarketSim::BotSetup bot = BotOf(MarketSim::BuyerType::Plain, BUYER_BAND,
                                        WEARER_RESERVE + (poor ? SHELF_BRACER / 2 : WEARER_SPENDABLE), WEARER_RESERVE);
        bot.greed = -1.0;  // a generous buyer's draw lifts its worth, so a line without its bound shows
        bot.worn = {{CHEST, 0.0}, {WRISTS, 0.0}};
        if (poor)
            bot.worn[0] = {CHEST, 0.0, SCROLLS[2].spell, SCROLLS[2].score};
        else
            bot.worn[1] = {WRISTS, 0.0, SCROLLS[0].spell, SCROLLS[0].score};
        market.bots.push_back(bot);
    }
    market.wears = std::make_shared<ScrollWearers>(parts.scrolls, CHAIN_ON);
    return market;
}
}  // namespace MarketStates

#endif
