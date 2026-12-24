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
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AuctionMarketSim.h"
#include "AuctionMarketStates.h"
#include "AuctionMarketUses.h"
#include "CraftedAsks.h"
#include "CraftedUses.h"
#include "EnchantRules.h"
#include "GoalModel.h"
#include "GreenBuyRules.h"
#include "ScrollWorthRules.h"
#include "SkillPathRules.h"
#include "SkillPathTables.h"

// Economy 2 ED2a (EC.19) in the market simulation: the chain green, dust, scroll, wearer (--preset enchant). Sellers
// loot greens; levelling enchanters break down their own, buy more for their path's dust and for the asks on it, climb
// by enchants on their gear or by scrolls, whichever their path takes, and sell scrolls; scribes make the vellum;
// wearers buy or ask for scrolls. The items, recipes and reference values are the fixtures' real ones; w7 marks a
// number read off lab30's world w7 on 2026-12-25 (1,992 bots); every other number is an assumption [E]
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
// w7's spendable gold of its crafters at the same twenty steps (sale_inputs rows, 1,586 bots)
constexpr std::array<std::uint64_t, 20> W7_PURSES = {
    0, 0, 0, 0, 0, 1, 87, 269, 646, 1493, 2325, 4023, 7181, 13052, 19392, 29178, 46306, 66794, 131394, 543833};
// The enchanters: 254 of w7's bots, so five beside thirty others and four scribes, at the 10th, 30th, 50th, 70th and
// 90th percentile of its skills and of its crafters' spendable gold. None there has passed 105
struct Leveller
{
    std::uint32_t skill{1};
    std::uint64_t spendable{0};
};
constexpr std::array<Leveller, 5> LEVELLERS = {{{1, 0}, {9, 23}, {17, 1943}, {33, 15681}, {55, 89037}}};
constexpr double ENCHANTER_GREENS_PER_HOUR = 0.17;  // w7: 1,414 own greens broken down in about 8,400 enchanter hours
constexpr std::uint32_t WAND = 11287;               // Lesser Magic Wand, w7's other way to climb (151 of 254 know it)
constexpr std::uint32_t WAND_SPELL = 14293;
constexpr std::uint32_t WAND_SKILL = 10;
constexpr std::uint32_t ROD_CATEGORY = 6;       // the copper rod's totem category
constexpr std::uint32_t FIRST_RANK = 75;        // w7: two of 254 have the next one
constexpr std::uint32_t SCRIBES = 2;            // w7: 112 of 220 scribes know the vellum, so two of four
constexpr double SKILL_VELLUM_PER_HOUR = 0.01;  // w7: 36 made (32 left, 4 used) in 3,700 hours of the 112 scribes
constexpr std::uint32_t SCRIBE_CASTS = 2000;    // [E] vellums a scribe holds ink and parchment for

enum ChainGroup : std::uint32_t
{
    CHAIN_SELLERS = 1,
    CHAIN_RICH,
    CHAIN_POOR,
    CHAIN_ENCHANTERS,
    CHAIN_SCRIBES
};

// [E] with inputsLooted: units a seller loots an hour
constexpr double LOOTED_DUST = 1.0;
constexpr double LOOTED_ESSENCE = 0.4;
constexpr double LOOTED_VELLUM = 0.3;

// The new rules, each alone switchable; off is the server's behaviour today. The last three change the market:
// the first two find the link that stops the chain
struct ChainRules
{
    bool yieldAsks{false};     // dust and essences are worth their asks; greens are bought for them
    bool share{false};         // a scroll is worth a share of the purse
    bool asksByPrice{false};   // a scroll is asked for where the price, not the worth, passes its reference value
    double shareFactor{1.0};   // times ScrollWorth::SPEND_SHARE
    bool vellumLooted{false};  // sellers bring vellum too, as much as with inputsLooted
    bool inputsLooted{false};  // sellers bring dust, essence and vellum too, so the scrolls' inputs stand on offer
    bool w7Purses{false};      // the wearers carry w7's purses, not the night's
};
constexpr ChainRules CHAIN_OFF{};
constexpr ChainRules CHAIN_ON{true, true, true, 1.0};
constexpr ChainRules CHAIN_SUPPLIED{true, true, true, 1.0, false, true};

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
        plan.committed += choice.spendCap;
        AuctionIndex::ItemEntry const* dust = snapshot.Find(DUST);
        if (choice.casts)
            plan.lines.push_back({AuctionRules::LineOf(AuctionRules::LineOwner::SaleInput, GREEN, choice.casts,
                                                       SaleInputs::LimitEach(price, choice), -1.0, 1.0f, 0),
                                  dust && !dust->unmet.Empty() ? DUST : ESSENCE});
        return plan;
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

// The enchanters (economy 2 ED2a, EC.19): each levels its enchanting along the server's own skill path (SkillPath::
// Weigher over the real recipes) and sells what the path leaves. At a visit it learns at the trainer what the path
// needs, buys the path's lines and a green for them (AuctionRules::PathLines, GreenBuy::Choose, WPC.27), then as any
// sale crafter the inputs of what buyers ask for; it breaks its greens down, casts the path's queue, an enchant on its
// own gear or the same one on a vellum as the path chooses (CraftOptionAt, WPC35b), and lists the scrolls. A skill-up
// is drawn at the core's chance. A stand-in for CraftStop.cpp and CraftVisit.cpp; the town run casts all its queue
// holds
class LevellingEnchanter : public EnchanterSource
{
public:
    LevellingEnchanter(std::shared_ptr<Recipes::RecipeIndex const> index, SkillPath::PathBot bot,
                       std::unordered_map<std::uint32_t, std::uint32_t> sell, AuctionRules::Fees fees,
                       AuctionConfig config, std::unordered_map<std::uint32_t, std::uint32_t> stacks, bool greens)
        : EnchanterSource(std::move(index), std::move(bot), std::move(sell), fees, config, std::move(stacks), greens),
          _tables(std::make_shared<SkillPath::Tables const>(SkillPath::IndexTables(*_index)))
    {
        // the recipes that take goods of this market or a vendor's
        for (Recipes::Recipe const& recipe : _index->Recipes())
        {
            if (recipe.skill != ENCHANTING ||
                !std::all_of(recipe.reagents.begin(), recipe.reagents.end(), [this](Recipes::ItemCount const& reagent)
                             { return Traded(reagent.item) || VendorCopper(reagent.item); }))
                continue;
            _open.insert(Recipes::CastSpell(recipe.spell));
        }
        for (Recipes::Rung const& rung : _index->Ladder(ENCHANTING))
            _open.insert(rung.spell);
        KnowFree();
        KnowRecipes();
    }

    // A recipe learned before the run
    void Know(std::uint32_t spell)
    {
        _bot.knownRecipes.push_back(spell);
        if (_index->ScrollOf(spell))
            _bot.knownRecipes.push_back(Recipes::ScrollKey(spell));
    }

    std::shared_ptr<MarketSim::CraftSource> For(std::uint64_t drawId) const override
    {
        auto own = std::make_shared<LevellingEnchanter>(*this);
        own->_own.drawId = drawId;
        own->_rng.seed(static_cast<std::uint32_t>(drawId ^ (drawId >> 32)));
        own->KnowRecipes();
        return own;
    }

    MarketSim::PathErrand Begin(AuctionIndex::Snapshot const& snapshot, MarketSim::PathTurn const& turn) override
    {
        MarketSim::PathErrand errand;
        KnowFree();
        KnowRecipes();
        _bot.money = AuctionRules::Spendable(turn.money, turn.reserve, 0);
        _bot.rates.exchange = turn.weight.exchange;
        _bot.rates.factor = turn.weight.factor;
        _own.standing.clear();
        _own.unsold.clear();
        _products.clear();
        for (auto const& [item, units] : turn.own.standing)
            _own.standing.push_back(item);
        for (ScrollKind const& scroll : SCROLLS)
        {
            if (std::uint32_t const steps = turn.own.stepsOf(scroll.item))
                _own.unsold[scroll.item] = steps;
            if (auto const held = turn.own.stock.find(scroll.item); held != turn.own.stock.end())
                _products[scroll.item] = held->second;
        }
        std::map<std::uint32_t, std::uint32_t> held = *turn.own.reagents;
        for (bool learned = true; learned;)
        {
            learned = false;
            SkillPath::PathBot const bot = Holding(held);
            SkillPath::PathWorld const world = WorldOf(snapshot);
            SkillPath::Weigher const weigher(bot, world);
            _path = weigher.Weigh();
            for (SkillPath::Purchase const& need : _path.needs)
                if (Learn(weigher, need, errand.paid))
                    learned = true;
        }
        for (SkillPath::Material const& material : _path.materials)
        {
            std::uint32_t const copper = VendorCopper(material.item);
            std::uint32_t const units = copper ? static_cast<std::uint32_t>(std::min<std::uint64_t>(
                                                     {material.wanted, ::Market::MAX_LOT, _bot.money / copper}))
                                               : 0;
            if (!units)
                continue;
            errand.paid += static_cast<std::uint64_t>(copper) * units;
            _bot.money -= static_cast<std::uint64_t>(copper) * units;
            errand.bought.push_back({material.item, units});
        }
        _held = held;
        _weight = turn.weight;
        return errand;
    }

    std::vector<AuctionRules::BuyLine> PathLines(AuctionIndex::Snapshot const& snapshot) const override
    {
        SkillPath::Path path = _path;
        std::erase_if(path.materials,
                      [this](SkillPath::Material const& one) { return !Traded(one.item) || VendorCopper(one.item); });
        std::vector<AuctionRules::BuyLine> lines = AuctionRules::PathLines(
            path.materials, static_cast<std::uint8_t>(Materials::Kind::Auction), _weight,
            [this](std::uint32_t item)
            {
                auto const found = _held.find(item);
                return found == _held.end() ? 0u : found->second;
            },
            [this](std::uint32_t item) { return static_cast<std::uint32_t>(SellOf(item)); },
            [](std::uint32_t) { return 0u; });
        // AuctionVisit.cpp BuildGreenLine
        GreenBuy::Lacking lacking;
        for (AuctionRules::BuyLine const& line : lines)
            lacking[line.item] = {static_cast<double>(line.units), AuctionRules::CeilingOf(line)};
        Recipes::Process const& process = *_index->DisenchantOf(GREEN_GROUP);
        if (auto const greens = _held.find(GREEN); greens != _held.end())
            GreenBuy::Expect(process, greens->second, lacking);
        AuctionIndex::ItemEntry const* entry = snapshot.Find(GREEN);
        std::vector<GreenBuy::Candidate> candidates;
        if (double const worth = GreenBuy::Worth(process, lacking); worth > 0.0 && entry && Skill() >= process.rank)
            for (AuctionIndex::OfferLine const& lot : entry->offers.cheapest)
                candidates.push_back({GREEN, AuctionRules::RankPrice(lot), worth});
        if (std::optional<std::size_t> const chosen = GreenBuy::Choose(candidates))
            lines.push_back(AuctionRules::LineOf(AuctionRules::LineOwner::Path, GREEN, 1, candidates[*chosen].worth,
                                                 -1.0, 1.0f, 0));
        return lines;
    }

    // ItemUsageValue.cpp: a persistent enchanter's unwanted green is broken down where its materials are worth more to
    // it than the vendor pays (DisenchantYieldsOf with its kept path)
    bool BreaksLoot(AuctionIndex::Snapshot const& snapshot, std::uint32_t item) const override
    {
        Recipes::Process const& process = *_index->DisenchantOf(GREEN_GROUP);
        if (item != GREEN || Skill() < process.rank)
            return false;
        ::Market::View const view = ViewOf(snapshot);
        std::vector<WorldTravel::OutletYield> yields;
        for (Recipes::Yield const& yield : process.yields)
        {
            SkillPath::Material const* const material = SkillPath::MaterialOf(_path, yield.item);
            yields.push_back({yield.expected,
                              WorldTravel::YieldWorthEach(material ? material->copperEach : 0, 0,
                                                          static_cast<std::uint32_t>(view.ProceedsOf(yield.item, 0)))});
        }
        return WorldTravel::DisenchantPays(WorldTravel::DisenchantWorth(yields),
                                           static_cast<std::uint32_t>(SellOf(GREEN)));
    }

    std::uint32_t Keeps(std::uint32_t item) const override
    {
        SkillPath::Material const* const material = SkillPath::MaterialOf(_path, item);
        return material ? material->used : 0;
    }

    std::uint32_t Skill() const override { return _bot.skills.front().value; }

    // The path's materials are no sale craft's inputs (AuctionVisit.cpp BuildSaleOrders, `claimed`)
    MarketSim::InputPlan Inputs(AuctionIndex::Snapshot const& snapshot, MarketSim::CrafterOwn const& own,
                                std::uint64_t spendable) const override
    {
        std::map<std::uint32_t, std::uint32_t> spare = *own.reagents;
        for (auto& [item, units] : spare)
            units -= std::min(units, Keeps(item));
        MarketSim::CrafterOwn left = own;
        left.reagents = &spare;
        return EnchanterSource::Inputs(snapshot, left, spendable);
    }

    std::vector<MarketSim::Made> Casts(AuctionIndex::Snapshot const& snapshot,
                                       std::map<std::uint32_t, std::uint32_t>& spare) override
    {
        std::vector<MarketSim::Made> made;
        for (bool cast = true; cast;)
        {
            cast = false;
            _path = SkillPath::Weigh(Holding(spare), WorldOf(snapshot));
            for (SkillPath::Craft const& craft : _path.queue)
                if (Recipes::Recipe const* const recipe = _index->RecipeOf(craft.spell); recipe && !craft.source)
                    cast = (craft.forSkill && ForSkill(*recipe, craft.casts, spare, made)) || cast;
        }
        for (SkillPath::Craft const& craft : _path.queue)
        {
            Recipes::Recipe const* const recipe = _index->RecipeOf(craft.spell);
            if (!craft.forSale || !recipe || !recipe->product)
                continue;
            Take(*recipe, craft.casts, spare);
            made.push_back({recipe->product, craft.casts * std::max<std::uint32_t>(recipe->productCount, 1),
                            craft.copperEach, StackOf(recipe->product)});
        }
        return made;
    }

    // The path's options at the skill now with these units held (the print and CheckLevelling)
    std::vector<SkillPath::Option> OptionsNow(AuctionIndex::Snapshot const& snapshot,
                                              std::map<std::uint32_t, std::uint32_t> const& held) const
    {
        SkillPath::PathBot const bot = Holding(held);
        SkillPath::PathWorld const world = WorldOf(snapshot);
        return SkillPath::Weigher(bot, world).Options(ENCHANTING, Skill());
    }

private:
    bool Traded(std::uint32_t item) const { return _sell.count(item) > 0; }

    // A unit's price at a vendor that always stocks it, 0 none
    std::uint32_t VendorCopper(std::uint32_t item) const
    {
        Recipes::VendorRow const* const vendor = _index->Vendor(item);
        return vendor && vendor->stocked ? vendor->buyCopper / std::max<std::uint32_t>(vendor->buyCount, 1) : 0;
    }

    SkillPath::PathBot Holding(std::map<std::uint32_t, std::uint32_t> const& held) const
    {
        SkillPath::PathBot bot = _bot;
        for (auto const* const units : {&held, &_products})
            for (auto const& [item, count] : *units)
                if (count)
                    bot.held.push_back({item, count});
        return bot;
    }

    SkillPath::PathWorld WorldOf(AuctionIndex::Snapshot const& snapshot) const
    {
        ::Market::View view = ViewOf(snapshot);
        view.vendorOnly = [this](std::uint32_t item) { return !Traded(item); };
        if (AuctionIndex::ItemEntry const* const green = snapshot.Find(GREEN); green && green->typical.unitPrice)
            view.greens = std::make_shared<std::unordered_map<std::uint32_t, std::uint32_t> const>(
                std::unordered_map<std::uint32_t, std::uint32_t>{{GREEN_GROUP, green->typical.unitPrice}});
        SkillPath::PathWorld world{*_index,
                                   [this](std::uint32_t spell) { return _open.count(spell) > 0; },
                                   [this](std::uint32_t item) { return SellOf(item); },
                                   {},
                                   {},
                                   {},
                                   std::move(view),
                                   {}};
        world.own = _own;
        world.tables = _tables;
        return world;
    }

    bool Learn(SkillPath::Weigher const& weigher, SkillPath::Purchase const& need, std::uint64_t& paid)
    {
        SkillPath::SkillLevel& level = _bot.skills.front();
        std::uint32_t copper = 0;
        if (need.kind == SkillPath::StepKind::Rank)
        {
            std::vector<Recipes::Rung> const ladder = _index->Ladder(ENCHANTING);
            auto const rung = std::find_if(ladder.begin(), ladder.end(),
                                           [&need](Recipes::Rung const& one) { return one.spell == need.spell; });
            if (rung == ladder.end() || rung->cap <= level.max || rung->reqRank > level.value ||
                rung->copper > _bot.money)
                return false;
            level.max = rung->cap;
            copper = rung->copper;
        }
        else
        {
            Recipes::Recipe const* const recipe =
                need.kind == SkillPath::StepKind::Learn ? _index->RecipeOf(need.spell) : nullptr;
            if (!recipe)
                return false;
            SkillPath::Learning const how = weigher.LearnOf(*recipe);
            if (!how.ok || how.known || how.skill > level.value || how.fee > _bot.money)
                return false;
            Know(need.spell);
            KnowRecipes();
            copper = how.fee;
        }
        _bot.money -= copper;
        paid += copper;
        return true;
    }

    // The recipes that come with the skill or with its value (Weigher::LearnDirect: ok without a step)
    void KnowFree()
    {
        for (Recipes::Recipe const& recipe : _index->Recipes())
            if (recipe.skill == ENCHANTING && !Recipes::IsScrollKey(recipe.spell) && _open.count(recipe.spell) &&
                recipe.minRank <= Skill() &&
                (recipe.acquire == Recipes::ACQUIRE_ON_SKILL_LEARN ||
                 (recipe.acquire == Recipes::ACQUIRE_ON_SKILL_VALUE && !recipe.trainers && recipe.items.empty())) &&
                std::find(_bot.knownRecipes.begin(), _bot.knownRecipes.end(), recipe.spell) == _bot.knownRecipes.end())
                Know(recipe.spell);
    }

    static std::uint32_t Take(Recipes::Recipe const& recipe, std::uint32_t casts,
                              std::map<std::uint32_t, std::uint32_t>& spare)
    {
        for (Recipes::ItemCount const& reagent : recipe.reagents)
            if (reagent.count)
                casts = std::min(casts, spare[reagent.item] / reagent.count);
        for (Recipes::ItemCount const& reagent : recipe.reagents)
            spare[reagent.item] -= reagent.count * casts;
        return casts;
    }

    // The casts of one queued skill craft; a cast's cost as SkillPathLive.cpp RememberMade counts it
    bool ForSkill(Recipes::Recipe const& recipe, std::uint32_t casts, std::map<std::uint32_t, std::uint32_t>& spare,
                  std::vector<MarketSim::Made>& made)
    {
        casts = Take(recipe, casts, spare);
        std::uint64_t cost = 0;
        for (Recipes::ItemCount const& reagent : recipe.reagents)
            if (SkillPath::Material const* const material = SkillPath::MaterialOf(_path, reagent.item))
                cost += static_cast<std::uint64_t>(std::max(material->copperEach, material->paidCopperEach)) *
                        reagent.count;
        SkillPath::SkillLevel& level = _bot.skills.front();
        for (std::uint32_t cast = 0; cast < casts; ++cast)
            if (static_cast<int>(_rng() % SkillPath::PER_MILLE) <
                SkillPath::CraftChancePerMille(level.value, recipe.grey, recipe.yellow, _index->Rates()))
                level.value = std::min(level.value + _index->Rates().Step(true), level.max);
        std::uint32_t const each = std::max<std::uint32_t>(recipe.productCount, 1);
        if (casts)
            made.push_back({recipe.product, recipe.product ? casts * each : casts,
                            recipe.product ? (cost + each - 1) / each : cost, StackOf(recipe.product), true});
        return casts > 0;
    }

    std::shared_ptr<SkillPath::Tables const> _tables;
    std::set<std::uint32_t> _open;  // the spells whose reagents this market or a vendor has, and the ranks
    std::mt19937 _rng;
    SkillPath::OwnSales _own;
    SkillPath::Path _path;  // the last weigh's
    std::map<std::uint32_t, std::uint32_t> _held;
    std::map<std::uint32_t, std::uint32_t> _products;  // scrolls carried unlisted
    AuctionRules::CopperWeight _weight;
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

inline std::shared_ptr<LevellingEnchanter> LevellerOf(ChainParts const& parts, Leveller const& leveller,
                                                      AuctionRules::Fees const& fees, AuctionConfig const& config,
                                                      bool greens)
{
    std::unordered_map<std::uint32_t, std::uint32_t> sell;
    for (MarketSim::Goods const& goods : parts.goods)
        sell[goods.item] = goods.sellPrice;
    SkillPath::PathBot bot;
    bot.level = WEARER_LEVEL;
    bot.cls = 8;
    bot.skills = {{ENCHANTING, leveller.skill, FIRST_RANK}};
    bot.climbs = {ENCHANTING};
    bot.categoriesHeld = {ROD_CATEGORY};
    bot.rates.minuteValue = Planner::Goals::BAND_XP_PER_MINUTE[BUYER_BAND];
    auto enchanter = std::make_shared<LevellingEnchanter>(
        parts.index, bot, sell, fees, config,
        std::unordered_map<std::uint32_t, std::uint32_t>{
            {DUST, 20}, {ESSENCE, 10}, {VELLUM, 20}, {SCROLLS[0].item, 5}, {SCROLLS[1].item, 5}, {SCROLLS[2].item, 5}},
        greens);
    if (leveller.skill > WAND_SKILL)
        enchanter->Know(WAND_SPELL);
    return enchanter;
}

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
    else if (rules.vellumLooted)
        market.bands[SELLER_BAND].mix.push_back({VELLUM, 1, LOOTED_VELLUM});
    for (MarketSim::Arrival const& arrival : market.bands[SELLER_BAND].mix)
        market.bands[SELLER_BAND].lotsPerHour += arrival.weight;
    market.bands[BUYER_BAND].incomePerHour = WEARER_INCOME;
    market.bands[BUYER_BAND].mix = {{GREEN, 1, 1.0}};
    market.bands[BUYER_BAND].lotsPerHour = ENCHANTER_GREENS_PER_HOUR;
    // the vellum its scribes make for their own skill comes by as a lot: without one no vellum ever has a price, no
    // enchanter's path counts a scroll and nobody asks for vellum
    market.bands[RESALE_BAND].mix = {{VELLUM, 1, 1.0}};
    market.bands[RESALE_BAND].lotsPerHour = SKILL_VELLUM_PER_HOUR;

    std::unordered_map<std::uint32_t, std::uint32_t> sell;
    for (MarketSim::Goods const& goods : parts.goods)
        sell[goods.item] = goods.sellPrice;
    std::unordered_map<std::uint32_t, std::uint32_t> const stacks = {{VELLUM, 20}};
    SkillPath::PathBot scribe;
    scribe.level = 40;
    scribe.cls = 8;
    scribe.skills = {{INSCRIPTION, 225, 225}};
    scribe.knownRecipes = {VELLUM_SPELL};
    MarketSim::BotSetup maker = BotOf(MarketSim::BuyerType::Plain, RESALE_BAND, FLUSH_MONEY, RESERVE);
    for (Recipes::Recipe const& recipe : parts.index->Recipes())
        if (recipe.spell == VELLUM_SPELL)
        {
            scribe.categoriesHeld.insert(scribe.categoriesHeld.end(), recipe.toolCategories.begin(),
                                         recipe.toolCategories.end());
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
        auto const night = static_cast<std::uint64_t>(WEARER_PURSES[at] * static_cast<double>(WEARER_SPENDABLE));
        MarketSim::BotSetup bot = BotOf(MarketSim::BuyerType::Plain, BUYER_BAND,
                                        WEARER_RESERVE + (rules.w7Purses ? W7_PURSES[at] : night), WEARER_RESERVE);
        bot.lootShare = 0.0;
        double const age = ScrollWearers::Life() * static_cast<double>(at) / static_cast<double>(WEARER_PURSES.size());
        bot.worn = {{CHEST, -age}, {WRISTS, age - ScrollWearers::Life()}};
        bot.group = at < POOR_WEARERS ? CHAIN_POOR : CHAIN_RICH;
        market.bots.push_back(bot);
    }
    for (Leveller const& leveller : LEVELLERS)
    {
        MarketSim::BotSetup bot = BotOf(MarketSim::BuyerType::Plain, BUYER_BAND, RESERVE + leveller.spendable, RESERVE);
        bot.buysInputs = true;
        bot.townRun = true;
        bot.crafts = LevellerOf(parts, leveller, market.fees, market.config, rules.yieldAsks);
        bot.group = CHAIN_ENCHANTERS;
        market.bots.push_back(bot);
    }
    maker.crafts = std::make_shared<SaleCrafter>(parts.index, scribe, sell, market.fees, market.config, stacks);
    maker.group = CHAIN_SCRIBES;
    for (std::uint32_t at = 0; at < SCRIBES; ++at)
        market.bots.push_back(maker);

    market.wears = std::make_shared<ScrollWearers>(parts.scrolls, rules);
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
