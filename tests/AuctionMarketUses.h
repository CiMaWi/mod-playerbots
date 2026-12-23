/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AUCTIONMARKETUSES_H
#define _PLAYERBOT_AUCTIONMARKETUSES_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AuctionMarketSim.h"
#include "AuctionMarketStates.h"
#include "GlyphFixtures.h"
#include "GlyphRules.h"
#include "ItemDemandRules.h"
#include "ItemMarketRules.h"
#include "UseItemFixtures.h"

// Economy EC59a (EC.26) in the market simulation: buyers who want what a player can craft, by the server's own rule
// (ItemMarketRules.h MarketWants) over the item-use dump, and the markets that show it (--preset crafted-use) and the
// funding order. The buyers' slots, stocks and use rates are demand's; every other number is an assumption [E]
namespace MarketStates
{
struct UseBuyer
{
    std::uint8_t cls{1};
    std::uint8_t level{1};
    ItemUse::Role role{ItemUse::Role::Melee};
};

// A use item of the dump with its market facts
struct UseGood
{
    ItemUse::Record record;
    std::uint32_t referenceCopper{0};
    std::uint32_t vendorCopper{0};  // a spawned vendor stocks it
    std::uint32_t sellPrice{0};
    std::uint32_t requiredLevel{0};
};

// `crafted` off is the server's rule before (PlannerUpkeep.cpp BuyListOf): demand's buy lines, which know vendors'
// offers alone. Coatings are not modelled: the dump has no stats of theirs
class CraftedUseSource : public MarketSim::UseSource
{
public:
    CraftedUseSource(std::vector<UseGood> const& goods, std::vector<UseBuyer> const& buyers, bool crafted)
        : _crafted(crafted)
    {
        for (UseBuyer const& buyer : buyers)
        {
            Kind kind;
            kind.buyer = buyer;
            std::array<std::set<std::uint32_t>, ItemUse::DEMAND_SLOT_COUNT> slots;
            for (UseGood const& good : goods)
            {
                ItemUse::DemandSlot slot = ItemUse::DemandSlot::Heal;
                ItemUse::UsableEntry const entry =
                    UseItemFixtures::EntryOf(good.record, static_cast<std::uint32_t>(kind.list.size()), 0);
                if (good.requiredLevel > buyer.level ||
                    !ItemUse::DemandSlotOf(entry, good.record, UsesMana(buyer), slot))
                    continue;
                kind.list.push_back(entry);
                kind.records.push_back(good.record);
                kind.goods.push_back(good);
                slots[static_cast<std::size_t>(slot)].insert(good.record.itemEntry);
                if (ItemUse::PaidLate(slot))
                    kind.late.insert(good.record.itemEntry);
            }
            for (std::size_t slot = 0; slot < slots.size(); ++slot)
                if (!slots[slot].empty())
                    kind.rates.push_back(
                        {{slots[slot].begin(), slots[slot].end()}, ItemUse::DEMAND_USE_PER_HOUR[slot]});
            _kinds.push_back(std::move(kind));
        }
    }

    std::vector<MarketSim::UseWant> Wants(std::uint32_t kindAt, AuctionIndex::Snapshot const& snapshot,
                                          std::function<std::uint32_t(std::uint32_t)> const& held,
                                          AuctionRules::CopperWeight weight) const override
    {
        Kind const& kind = _kinds.at(kindAt);
        std::vector<ItemUse::UsableEntry> list = kind.list;
        std::vector<std::uint8_t> const canUse(list.size(), 1);
        std::vector<std::uint8_t> offered(list.size(), 1);
        std::vector<ItemUse::MarketFact> facts(list.size());
        for (std::size_t i = 0; i < list.size(); ++i)
        {
            UseGood const& good = kind.goods[i];
            list[i].count = held(good.record.itemEntry);
            AuctionIndex::ItemEntry const* entry = snapshot.Find(good.record.itemEntry);
            facts[i] = {entry ? entry->offers.cheapestUnitBuyout : 0, good.referenceCopper, good.vendorCopper};
            if (!_crafted)
                offered[i] = good.vendorCopper ? 1 : 0;
        }
        ItemUse::DemandInput input;
        input.cls = kind.buyer.cls;
        input.race = 1;
        input.level = kind.buyer.level;
        input.role = kind.buyer.role;
        input.classBit = 1u << (kind.buyer.cls - 1);
        input.raceBit = 1u;
        input.usesMana = UsesMana(kind.buyer);
        input.earnCopperPerMinute =
            static_cast<std::uint32_t>(Planner::Goals::BandEarnCopperPerMinute(kind.buyer.level));
        input.deathCopper = ItemUse::DeathCopper(input.earnCopperPerMinute, 0);
        input.persistent = true;
        input.list = list;
        input.records = kind.records;
        input.canUse = canUse;
        input.offered = offered;

        std::vector<MarketSim::UseWant> wants;
        auto const add = [&](ItemUse::DemandSlot slot, std::uint32_t item, std::uint32_t units, std::uint32_t worth)
        {
            auto const good = std::find_if(kind.goods.begin(), kind.goods.end(),
                                           [item](UseGood const& one) { return one.record.itemEntry == item; });
            wants.push_back({AuctionRules::UseLine(item, units, worth, good->vendorCopper, good->sellPrice, weight),
                             ItemUse::PaidLate(slot)});
        };
        if (_crafted)
        {
            for (ItemUse::MarketWant const& want : ItemUse::MarketWants(input, facts, AuctionRules::WorthShare(weight)))
                add(want.slot, want.entry, want.units, want.worthCopperEach);
            return wants;
        }
        ItemUse::DemandAnswer const answer = ItemUse::Demand(input);
        for (ItemUse::DemandLine const& line : answer.lines)
            if (line.buyUnits && line.buyEntry && !ItemUse::UpkeepStockSlot(line.slot))
                add(line.slot, line.buyEntry, line.buyUnits, ItemUse::WorthEachOf(answer, line.buyEntry));
        return wants;
    }

    std::vector<MarketSim::UseRate> const& Rates(std::uint32_t kind) const override { return _kinds.at(kind).rates; }

    bool Late(std::uint32_t kind, std::uint32_t item) const override { return _kinds.at(kind).late.count(item) > 0; }

private:
    struct Kind
    {
        UseBuyer buyer;
        std::vector<ItemUse::UsableEntry> list;  // the use items its level allows, none held
        std::vector<ItemUse::Record> records;
        std::vector<UseGood> goods;
        std::vector<MarketSim::UseRate> rates;
        std::set<std::uint32_t> late;
    };

    static bool UsesMana(UseBuyer const& buyer) { return buyer.cls != 1 && buyer.cls != 4 && buyer.cls != 6; }

    std::vector<Kind> _kinds;
    bool _crafted{true};
};

// ---- the glyphs (EC62a, EC.27) ----
struct GlyphBuyer
{
    GlyphFixtures::Spec main;
    std::optional<GlyphFixtures::Spec> pvp;
    std::uint8_t level{1};
};

struct GlyphMarket
{
    GlyphFixtures::Data data;
    std::vector<MarketSim::Goods> goods;  // the glyphs the buyers' lists name and their reagents
};

// The buyers of the kinds from firstKind on want glyphs by the server's rule (GlyphRules.h Wants), the others what
// `others` says. A bought glyph is kept: in a slot or for one. `forgets`, the control: a buyer does not see what it has
class GlyphUseSource : public MarketSim::UseSource
{
public:
    GlyphUseSource(std::shared_ptr<MarketSim::UseSource const> others, std::uint32_t firstKind,
                   GlyphMarket const& glyphs, std::vector<GlyphBuyer> const& buyers, bool wants, bool forgets)
        : _others(std::move(others)), _firstKind(firstKind), _wants(wants), _forgets(forgets)
    {
        for (GlyphBuyer const& buyer : buyers)
        {
            Kind kind;
            kind.bot = {buyer.level, 1u << (buyer.main.first - 1)};
            kind.slots = glyphs.data.slots;
            for (std::optional<GlyphFixtures::Spec> const& spec : {std::optional(buyer.main), buyer.pvp})
                if (spec)
                {
                    kind.lists.push_back(glyphs.data.ListOf(*spec));
                    kind.spells.push_back(glyphs.data.SpellsOf(*spec, buyer.level));
                }
            _kinds.push_back(std::move(kind));
        }
        for (MarketSim::Goods const& row : glyphs.goods)
            _goods.emplace(row.item, row);
    }

    std::vector<MarketSim::UseWant> Wants(std::uint32_t kindAt, AuctionIndex::Snapshot const& snapshot,
                                          std::function<std::uint32_t(std::uint32_t)> const& held,
                                          AuctionRules::CopperWeight weight) const override
    {
        if (kindAt < _firstKind)
            return _others->Wants(kindAt, snapshot, held, weight);
        std::vector<MarketSim::UseWant> wants;
        if (!_wants)
            return wants;
        Kind const& kind = _kinds.at(kindAt - _firstKind);
        std::vector<GlyphRules::Group> groups;
        for (std::size_t at = 0; at < kind.lists.size(); ++at)
            groups.push_back({kind.lists[at], kind.slots, kind.spells[at]});
        for (GlyphRules::Want const& want : GlyphRules::Wants(
                 groups, kind.bot, Planner::Goals::BandEarnCopperPerMinute(kind.bot.level),
                 WorldTravel::DEFAULT_SLOT_BANDS[WorldTravel::LevelBand(kind.bot.level)].BagHorizonHours,
                 [&](std::uint32_t item) { return _forgets ? 0u : held(item); },
                 [this](std::uint32_t item) { return _goods.at(item).reference; }))
            wants.push_back({GlyphRules::LineOf(want, _goods.at(want.item).sellPrice, weight), true});
        return wants;
    }

    std::vector<MarketSim::UseRate> const& Rates(std::uint32_t kind) const override
    {
        return kind < _firstKind ? _others->Rates(kind) : _none;
    }

    bool Late(std::uint32_t kind, std::uint32_t item) const override
    {
        return kind >= _firstKind || _others->Late(kind, item);
    }

private:
    struct Kind
    {
        GlyphRules::Bot bot;
        GlyphRules::Slots slots{};
        std::vector<std::vector<GlyphRules::Glyph>> lists;
        std::vector<std::vector<GlyphRules::SpellMask>> spells;
    };

    std::shared_ptr<MarketSim::UseSource const> _others;
    std::uint32_t _firstKind{0};
    std::vector<Kind> _kinds;
    std::map<std::uint32_t, MarketSim::Goods> _goods;
    std::vector<MarketSim::UseRate> _none;
    bool _wants{true};
    bool _forgets{false};
};

// ---- the preset crafted-use ----
// Two alchemists with herbs know three elixirs, a flask and two potions; warriors of two level bands want what
// saves them more than it costs; the sellers loot both potions in plenty; a seller's flasks stand at a price above
// their use. Nobody else lists an elixir. Real items, their prices the reference table's
constexpr std::uint32_t LOW_BATTLE_ELIXIR = 45621;     // Elixir of Minor Accuracy, level 15
constexpr std::uint32_t LOW_GUARDIAN_ELIXIR = 3825;    // Elixir of Fortitude, level 25
constexpr std::uint32_t HIGH_GUARDIAN_ELIXIR = 13445;  // Elixir of Superior Defense, level 43
constexpr std::uint32_t LOOTED_POTION = 6372;          // Swim Speed Potion, level 10: worth 600 to a level 80
constexpr std::uint32_t LOOTED_HEALING = 1710;         // Greater Healing Potion, level 21: a vendor pays about its use
constexpr std::uint32_t DEAR_FLASK = 46379;            // Flask of Stoneblood, level 75
constexpr std::array<std::uint32_t, 6> USE_ITEMS = {LOW_BATTLE_ELIXIR, LOW_GUARDIAN_ELIXIR, HIGH_GUARDIAN_ELIXIR,
                                                    LOOTED_POTION,     LOOTED_HEALING,      DEAR_FLASK};
constexpr std::uint16_t ALCHEMY = 171;
constexpr std::uint32_t USE_BUYERS_EACH = 10;  // [E] of each level band
constexpr std::uint8_t LOW_BUYER_LEVEL = 39;   // a melee warrior
constexpr std::uint8_t HIGH_BUYER_LEVEL = 80;  // a warrior tank
constexpr std::uint8_t LOW_BUYER_BAND = 1;     // of WorldTravel::LEVEL_BAND_TOP
constexpr std::uint8_t HIGH_BUYER_BAND = 4;
constexpr std::uint32_t USE_CASTS = 300;      // [E] casts of each product an alchemist holds herbs for
constexpr std::uint32_t USE_STACK = 20;       // the stack of an elixir or a potion
constexpr double LOOTED_LOTS_PER_HOUR = 0.5;  // [E] lots of five potions a seller loots
constexpr std::uint32_t LOOTED_LOT = 5;
constexpr std::uint32_t FLASK_LOTS = 10;            // [E]
constexpr std::uint32_t DEAR_FLASK_COPPER = 24000;  // [E] four times what it saves a level 80
constexpr std::uint32_t CHEAP_FLASK_COPPER = 3000;  // [E] the control's: half of it
// EC62a: arms warriors of both levels want glyphs, the high ones for a PvP group too; two scribes with ink and
// parchment know every glyph of both lists
constexpr std::uint16_t INSCRIPTION = 773;
constexpr std::uint32_t INKING_TOOLS = 121;  // the totem category of the Virtuoso Inking Set
constexpr GlyphFixtures::Spec GLYPH_MAIN{1, 0};
constexpr GlyphFixtures::Spec GLYPH_PVP{1, 3};

struct GlyphPart  // of a crafted-use market
{
    GlyphMarket const* market{nullptr};  // none: no scribes and no glyph buyers
    bool forgets{false};
};

inline MarketSim::Market CraftedUseMarket(std::vector<UseGood> const& uses, std::vector<MarketSim::Goods> const& goods,
                                          std::shared_ptr<Recipes::RecipeIndex const> index, double clockRate,
                                          std::uint32_t seed, bool crafted, bool cheapFlask = false,
                                          GlyphPart glyphs = {})
{
    MarketSim::Market market;
    market.seed = seed;
    market.hours = RUN_HOURS;
    market.config = LiveAuctionConfig();  // the bots' habits as on the server
    market.fees.rates.time = static_cast<float>(clockRate);
    market.fees.rates.deposit = static_cast<float>(clockRate);
    market.goods = goods;
    for (std::size_t band = 0; band < market.bands.size(); ++band)
    {
        market.bands[band].slots = WorldTravel::DEFAULT_SLOT_BANDS[band];
        market.bands[band].visitsPerHour = VISITS_PER_HOUR;
    }
    market.bands[LOW_BUYER_BAND].incomePerHour = FLUSH_INCOME;
    market.bands[HIGH_BUYER_BAND].incomePerHour = FLUSH_INCOME;
    market.bands[SELLER_BAND].mix = {{LOOTED_POTION, LOOTED_LOT, 1.0}, {LOOTED_HEALING, LOOTED_LOT, 1.0}};
    market.bands[SELLER_BAND].lotsPerHour = LOOTED_LOTS_PER_HOUR;
    for (std::uint32_t seller = 0; seller < SELLERS; ++seller)
        market.bots.push_back(BotOf(MarketSim::BuyerType::Plain, SELLER_BAND, SELLER_MONEY, 0));
    for (std::uint32_t lot = 0; lot < FLASK_LOTS; ++lot)
        market.planted.push_back({0, {DEAR_FLASK, 1}, cheapFlask ? CHEAP_FLASK_COPPER : DEAR_FLASK_COPPER, 48});
    for (std::uint32_t kind = 0; kind < 2; ++kind)
        for (std::uint32_t buyer = 0; buyer < USE_BUYERS_EACH; ++buyer)
        {
            MarketSim::BotSetup bot =
                BotOf(MarketSim::BuyerType::Plain, kind ? HIGH_BUYER_BAND : LOW_BUYER_BAND, FLUSH_MONEY, RESERVE);
            bot.useKind = kind;
            market.bots.push_back(bot);
        }
    market.uses = std::make_shared<CraftedUseSource>(
        uses,
        std::vector<UseBuyer>{{1, LOW_BUYER_LEVEL, ItemUse::Role::Melee}, {1, HIGH_BUYER_LEVEL, ItemUse::Role::Tank}},
        crafted);

    SkillPath::PathBot alchemist;
    alchemist.level = 80;
    alchemist.cls = 8;
    alchemist.skills = {{ALCHEMY, 450, 450}};
    MarketSim::BotSetup maker = BotOf(MarketSim::BuyerType::Plain, RESALE_BAND, FLUSH_MONEY, RESERVE);
    for (Recipes::Recipe const& recipe : index->Recipes())
        if (recipe.skill == ALCHEMY && std::find(USE_ITEMS.begin(), USE_ITEMS.end(), recipe.product) != USE_ITEMS.end())
        {
            alchemist.knownRecipes.push_back(recipe.spell);
            for (Recipes::ItemCount const& reagent : recipe.reagents)
                maker.reagents[reagent.item] += reagent.count * USE_CASTS;
        }
    for (std::uint32_t at = 0; at < SALE_CRAFTERS; ++at)
        market.bots.push_back(maker);
    std::unordered_map<std::uint32_t, std::uint32_t> stacks;
    if (glyphs.market)
    {
        std::vector<GlyphBuyer> const buyers = {{GLYPH_MAIN, std::nullopt, LOW_BUYER_LEVEL},
                                                {GLYPH_MAIN, GLYPH_PVP, HIGH_BUYER_LEVEL}};
        constexpr std::uint32_t FIRST_KIND = 2;
        for (std::uint32_t kind = 0; kind < buyers.size(); ++kind)
            for (std::uint32_t buyer = 0; buyer < USE_BUYERS_EACH; ++buyer)
            {
                MarketSim::BotSetup bot =
                    BotOf(MarketSim::BuyerType::Plain, kind ? HIGH_BUYER_BAND : LOW_BUYER_BAND, FLUSH_MONEY, RESERVE);
                bot.useKind = FIRST_KIND + kind;
                market.bots.push_back(bot);
            }
        market.uses =
            std::make_shared<GlyphUseSource>(market.uses, FIRST_KIND, *glyphs.market, buyers, crafted, glyphs.forgets);
        market.goods.insert(market.goods.end(), glyphs.market->goods.begin(), glyphs.market->goods.end());
        alchemist.skills.push_back({INSCRIPTION, 450, 450});
        alchemist.categoriesHeld.push_back(INKING_TOOLS);
        MarketSim::BotSetup scribe = BotOf(MarketSim::BuyerType::Plain, RESALE_BAND, FLUSH_MONEY, RESERVE);
        for (Recipes::Recipe const& recipe : index->Recipes())
            for (GlyphFixtures::Spec const& spec : {GLYPH_MAIN, GLYPH_PVP})
            {
                std::vector<std::uint32_t> const& list = glyphs.market->data.lists.at(spec);
                if (recipe.skill != INSCRIPTION || stacks.count(recipe.product) ||
                    std::find(list.begin(), list.end(), recipe.product) == list.end())
                    continue;
                alchemist.knownRecipes.push_back(recipe.spell);
                stacks[recipe.product] = glyphs.market->data.items.at(recipe.product).stack;
                for (Recipes::ItemCount const& reagent : recipe.reagents)
                    scribe.reagents[reagent.item] += reagent.count * USE_CASTS;
            }
        for (std::uint32_t at = 0; at < SALE_CRAFTERS; ++at)
            market.bots.push_back(scribe);
    }
    std::unordered_map<std::uint32_t, std::uint32_t> sell;
    for (MarketSim::Goods const& row : market.goods)
        sell[row.item] = row.sellPrice;
    for (std::uint32_t const item : USE_ITEMS)
        stacks[item] = USE_STACK;
    market.crafts = std::make_shared<SaleCrafter>(std::move(index), alchemist, sell, market.fees, market.config,
                                                  SkillPath::Fault::None, stacks);
    return market;
}

// ---- the funding order (EC.26) ----
// Fixed wants of invented goods, so a purse can be set to what a part of them costs (every number [E])
constexpr std::uint32_t ORDER_POTION = 3006;  // a fight item, 300 copper
constexpr std::uint32_t ORDER_ELIXIR = 3007;  // a buff, 400 copper
constexpr std::uint32_t ORDER_POTION_COPPER = 300;
constexpr std::uint32_t ORDER_ELIXIR_COPPER = 400;
constexpr std::uint32_t ORDER_GEAR_COPPER = 500;
constexpr std::uint32_t ORDER_WORTH = 4000;

class FixedUses : public MarketSim::UseSource
{
public:
    FixedUses(bool potion, double elixirsPerHour) : _potion(potion), _rates{{{ORDER_ELIXIR}, elixirsPerHour}} {}

    std::vector<MarketSim::UseWant> Wants(std::uint32_t /*kind*/, AuctionIndex::Snapshot const& /*snapshot*/,
                                          std::function<std::uint32_t(std::uint32_t)> const& held,
                                          AuctionRules::CopperWeight weight) const override
    {
        std::vector<MarketSim::UseWant> wants;
        if (!held(ORDER_ELIXIR))
            wants.push_back({AuctionRules::UseLine(ORDER_ELIXIR, 1, ORDER_WORTH, 0, 0, weight), true});
        if (_potion && !held(ORDER_POTION))
            wants.push_back({AuctionRules::UseLine(ORDER_POTION, 1, ORDER_WORTH, 0, 0, weight), false});
        return wants;
    }

    std::vector<MarketSim::UseRate> const& Rates(std::uint32_t /*kind*/) const override { return _rates; }

    bool Late(std::uint32_t /*kind*/, std::uint32_t item) const override { return item == ORDER_ELIXIR; }

private:
    bool _potion{false};
    std::vector<MarketSim::UseRate> _rates;
};

// One buyer whose purse pays for the potion and the gear, or the potion and the elixir, not for all three
inline MarketSim::Market FundingMarket(std::uint32_t seed)
{
    MarketSim::Market market;
    market.seed = seed;
    market.hours = 24.0;
    market.fees.rates.time = 0.5f;
    market.goods = {{ORDER_POTION, 0, 1, 0, 2 * ORDER_POTION_COPPER, 0, 15},
                    {ORDER_ELIXIR, 0, 1, 0, 2 * ORDER_ELIXIR_COPPER, 0, 15},
                    {GEAR_ITEM, 4, 2, 0, 2 * ORDER_GEAR_COPPER, 0, 15}};
    for (std::size_t band = 0; band < market.bands.size(); ++band)
    {
        market.bands[band].slots = WorldTravel::DEFAULT_SLOT_BANDS[band];
        market.bands[band].visitsPerHour = 1.0;
    }
    market.bots.push_back(BotOf(MarketSim::BuyerType::Plain, SELLER_BAND, SELLER_MONEY, 0));
    market.planted = {{0, {ORDER_POTION, 1}, ORDER_POTION_COPPER, 48},
                      {0, {ORDER_ELIXIR, 1}, ORDER_ELIXIR_COPPER, 48},
                      {0, {GEAR_ITEM, 1}, ORDER_GEAR_COPPER, 48}};
    MarketSim::BotSetup buyer = BotOf(MarketSim::BuyerType::Plain, BUYER_BAND,
                                      ORDER_POTION_COPPER + ORDER_GEAR_COPPER + ORDER_POTION_COPPER / 2, 0);
    buyer.useKind = 0;
    buyer.lines.push_back(
        AuctionRules::LineOf(AuctionRules::LineOwner::Gear, GEAR_ITEM, 1, ORDER_WORTH, -1.0, 1.0f, 0));
    market.bots.push_back(buyer);
    market.uses = std::make_shared<FixedUses>(true, 0.0);
    return market;
}

// EC40a's tailor, who buys bolts and thread for the bags asked for, drinks an elixir an hour a seller lists
inline MarketSim::Market FundedCrafterMarket(std::shared_ptr<Recipes::RecipeIndex const> index, std::uint32_t seed)
{
    MarketSim::Market market = AskedBagMarket(std::move(index), SkillPath::Fault::None, seed, SaleInputs::Fault::None);
    market.goods.push_back({ORDER_ELIXIR, 0, 1, 0, 2 * ORDER_ELIXIR_COPPER, 0, 15});
    for (std::uint32_t lot = 0; lot < static_cast<std::uint32_t>(ASK_HOURS); ++lot)
        market.planted.push_back({0, {ORDER_ELIXIR, 1}, ORDER_ELIXIR_COPPER, 48});
    market.bots.back().useKind = 0;
    market.uses = std::make_shared<FixedUses>(false, 1.0);
    return market;
}
}  // namespace MarketStates

#endif
