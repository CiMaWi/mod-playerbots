/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_SKILLPATHBRIDGE_H
#define _PLAYERBOT_SKILLPATHBRIDGE_H

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <vector>

#include "MoneyNeedRules.h"
#include "PlannerSnapshot.h"
#include "ProfessionRules.h"
#include "QuestBill.h"
#include "QuestExecRules.h"
#include "QuestFields.h"
#include "QuestIndex.h"
#include "SkillPathRules.h"
#include "SkillPathTypes.h"
#include "UpkeepNeedRules.h"

// The skill path live (professions plan WR11, PLAN 3.3, 3.8): the path's inputs from a bot's snapshot and the needs
// list, and its recipes and ranks back into the needs. Pure: the planner worker and the bot's thread (the `professions
// path` command, the errand's needs) compute the same path from the same snapshot. Include it only in a .cpp.
namespace SkillPathBridge
{
using Planner::Snapshot;

// A zone the bot could gather in: its level bracket, its continent and whether the bot's side may play there
struct ZoneBracket
{
    std::uint32_t zone{0};
    std::uint32_t low{0};
    std::uint32_t high{0};
    std::uint32_t map{0};
    bool open{true};
};

constexpr std::uint32_t ZONE_LEVELS_ABOVE = 5;  // [E] a zone whose bracket starts higher is not yet played in
constexpr std::uint32_t MAP_OUTLAND = 530;
constexpr std::uint32_t MAP_NORTHREND = 571;
constexpr std::uint32_t OUTLAND_LEVEL = 58;  // the Dark Portal's level
// The starting zones on map 530 (Eversong Woods, Ghostlands, Azuremyst Isle, Bloodmyst Isle): they play by their own
// brackets, not by the Dark Portal's level
constexpr std::array<std::uint32_t, 4> BLOOD_AND_DRAENEI_ZONES = {3430, 3433, 3524, 3525};
constexpr std::uint32_t NORTHREND_LEVEL = 68;

// Whether a bot of this level plays in the zone: a known bracket that starts at most ZONE_LEVELS_ABOVE above it, on
// a continent its level reaches, its side's or contested
inline bool Plays(ZoneBracket const& zone, std::uint32_t level)
{
    if (!zone.open || !zone.high || zone.low > level + ZONE_LEVELS_ABOVE)
        return false;
    if (zone.map == MAP_OUTLAND && std::find(BLOOD_AND_DRAENEI_ZONES.begin(), BLOOD_AND_DRAENEI_ZONES.end(),
                                             zone.zone) == BLOOD_AND_DRAENEI_ZONES.end())
        return level >= OUTLAND_LEVEL;
    if (zone.map == MAP_NORTHREND)
        return level >= NORTHREND_LEVEL;
    return true;
}

// The zones a bot of this level plays in, lower ones too
inline std::vector<std::uint32_t> PlayedZones(std::vector<ZoneBracket> const& zones, std::uint32_t level)
{
    std::vector<std::uint32_t> played;
    for (ZoneBracket const& zone : zones)
        if (Plays(zone, level))
            played.push_back(zone.zone);
    return played;
}

// Until a zone's danger is measured (WR13b) its bracket stands for it: the levels its low end lies above the bot
inline Materials::PlaceRisk BracketRisk(ZoneBracket const& zone, std::uint32_t level)
{
    Materials::PlaceRisk risk;
    risk.levelsAbove = zone.low > level ? static_cast<float>(zone.low - level) : 0.0f;
    return risk;
}

// The reserve before the professions: what the bot keeps back for repair, stock, training and riding. The path spends
// the gold above it, so it never reads its own needs' funding
inline std::uint64_t ReserveBeforeProfession(UpkeepNeeds::NeedList const& list)
{
    return UpkeepNeeds::ReserveFor(list,
                                   list.reserveRepair + list.reserveStock + list.reserveTraining + list.reserveRiding);
}

// The planner's own measures for the path: the need factor against that reserve at the bot's e (its NeedRates'), a
// minute at the band's rate
inline Materials::Rates RatesOf(Snapshot const& snapshot, std::uint64_t reserve, float earnCopperPerMinute)
{
    Planner::Goals::Weights const weights = Planner::Goals::FromTraits(snapshot);
    Planner::Goals::Need const need = Planner::Goals::NeedFor(snapshot, weights, reserve, earnCopperPerMinute);
    Materials::Rates rates;
    rates.exchange = need.exchange;
    rates.factor = need.factor;
    rates.minuteValue = Planner::Goals::BAND_XP_PER_MINUTE[WorldTravel::LevelBand(snapshot.level)];
    rates.cautionWeight = Planner::Goals::CautionWeight(weights);
    return rates;
}

inline bool IsProfession(std::uint16_t skill)
{
    return std::any_of(std::begin(ProfessionRules::PROFESSIONS), std::end(ProfessionRules::PROFESSIONS),
                       [skill](ProfessionRules::ProfessionInfo const& info)
                       { return static_cast<std::uint16_t>(info.Which) == skill; });
}

// The path's bot from its snapshot. categories: the totem categories its tools cover (the caller reads the store)
inline SkillPath::PathBot BotOf(Snapshot const& snapshot, SkillPath::PathInputs const& inputs,
                                UpkeepNeeds::NeedList const& base, std::vector<ZoneBracket> const& zones,
                                std::vector<std::uint32_t> const& categories, float earnCopperPerMinute)
{
    SkillPath::PathBot bot;
    bot.level = snapshot.level;
    bot.side = Materials::SideBit(snapshot.team);
    bot.cls = snapshot.cls;
    std::uint64_t const reserve = ReserveBeforeProfession(base);
    bot.money = snapshot.money > reserve ? snapshot.money - reserve : 0;
    bot.rates = RatesOf(snapshot, reserve, earnCopperPerMinute);
    for (ZoneBracket const& zone : zones)
        if (Plays(zone, snapshot.level))
        {
            bot.zones.push_back(zone.zone);
            bot.risks[zone.zone] = BracketRisk(zone, snapshot.level);
        }
    for (Planner::Skill const& skill : snapshot.skills)
        if (skill.value > 0 && IsProfession(skill.id))
            bot.skills.push_back({skill.id, skill.value, skill.max});
    bot.knownRecipes = snapshot.knownRecipes;
    bot.standings = snapshot.standings;
    bot.cooling = snapshot.coolingRecipes;
    bot.toolsHeld = snapshot.toolsHeld;
    bot.categoriesHeld = categories;
    for (Planner::MaterialHeld const& held : snapshot.materials)
    {
        bot.held.push_back({held.item, held.bags + held.bank});
        if (held.bank)
            bot.banked.push_back({held.item, held.bank});
        bot.recipeItems.push_back(held.item);  // the path matches them against recipe items only
    }
    bot.consumables = inputs.consumables;
    bot.uses = inputs.uses;
    bot.anyStretch = inputs.anyStretch;
    bot.quests.race = snapshot.race;
    bot.quests.at = {true, snapshot.position.map, snapshot.position.x, snapshot.position.y};
    bot.quests.rewarded = snapshot.rewardedQuests;
    for (Planner::QuestSlot const& slot : snapshot.quests)
        if (slot.quest)
            bot.quests.active.push_back(slot.quest);
    std::sort(bot.quests.active.begin(), bot.quests.active.end());
    bot.quests.givenUp = inputs.givenUpQuests;
    bot.quests.noWay = inputs.noWayQuests;
    bot.keptQuest = inputs.keptQuest;
    return bot;
}

// WPC7b: what the quest index says of a quest for a bot of the team: the executor's own estimate of its objectives and
// hand-in in minutes, and its giver and ender nearest to `at` that serve the team. The items it asks for are apart:
// the bill prices them as hand-ins, or at the executor's estimate where the executor gets them itself
inline QuestBill::Work QuestWorkOf(Planner::QuestIndex const& index, std::uint32_t quest, std::uint8_t team,
                                   Planner::Place const& at)
{
    QuestBill::Work work;
    Planner::QuestRecord const* const record = index.Find(quest);
    if (!record)
        return work;
    work.known = true;
    bool const itemsOnly = Planner::QuestExec::AsksItemsOnly(*record);
    bool const refused = Planner::RefusedFor(*record, team);
    work.listed = Planner::Listed(*record) && !(itemsOnly && record->impossible == Planner::ITEMS_CAUSE);
    work.refused = refused && !itemsOnly;
    float seconds = Planner::QuestPlan::TURNIN_SECONDS;
    for (std::uint32_t i = 0; i < Planner::QuestExec::ObjectiveCount(*record); ++i)
    {
        if (!Planner::QuestFields::Detail::Worked(*record, i))
            continue;
        Planner::QuestObjective const& objective = Planner::QuestExec::ObjectiveAt(*record, i);
        float const each = Planner::QuestFields::Detail::SecondsOf(objective);
        if (objective.kind == Planner::ObjectiveKind::Item && objective.poiIndex >= Planner::POI_FIRST_ITEM &&
            objective.poiIndex < Planner::POI_FIRST_ITEM + Planner::POI_ITEM_SLOTS)
        {
            // One the executor buys at a vendor costs gold: the bill knows the vendor's price
            if (!refused && !Planner::Listed(*record) && objective.bring.how != Planner::BringHow::Buy)
                work.itemMinutes = each / QuestBill::SECONDS_PER_MINUTE;
            continue;
        }
        seconds += each * static_cast<float>(Planner::QuestFields::Detail::LeftOf(objective, {}));
    }
    work.minutes = seconds / QuestBill::SECONDS_PER_MINUTE;
    QuestBill::Spot const from{true, at.map, at.x, at.y};
    auto const nearest = [&](std::vector<std::uint32_t> const& places)
    {
        QuestBill::Spot best;
        double least = 0.0;
        for (std::uint32_t const id : places)
        {
            Planner::QuestPlace const& place = index.places[id];
            if (place.otherPhase || (place.hostileTo & (1u << team)))
                continue;
            QuestBill::Spot const spot{true, place.mapId, place.x, place.y};
            double const way = QuestBill::WayMinutes(from, spot, Planner::QuestPlan::DEFAULT_RUN_SPEED);
            if (!best.known || way < least)
            {
                best = spot;
                least = way;
            }
        }
        return best;
    };
    work.giver = nearest(record->givers);
    work.ender = nearest(record->enders);
    return work;
}

// The path's recipes and ranks for the needs; a path without a chosen stretch may still buy a research spell (EC63).
// Not a recipe a quest teaches (WPC7b): no trainer has it at its bill's price
inline std::vector<UpkeepNeeds::PathPurchase> PurchasesOf(SkillPath::Path const& path)
{
    std::vector<UpkeepNeeds::PathPurchase> purchases;
    for (SkillPath::Purchase const& purchase : path.needs)
        if (purchase.kind != SkillPath::StepKind::Tool && !purchase.quest)  // a tool is the profession's own need
            purchases.push_back({purchase.spell, purchase.skill, purchase.copper,
                                 purchase.kind == SkillPath::StepKind::Rank, purchase.item});
    return purchases;
}

// WPC41: the recipe items `path` buys that `other` does not (null: every one), one purchase per item
inline std::vector<SkillPath::Purchase> RecipesNotIn(SkillPath::Path const& path, SkillPath::Path const* other)
{
    auto const names = [](std::vector<SkillPath::Purchase> const& list, std::uint32_t item)
    {
        return std::any_of(list.begin(), list.end(),
                           [item](SkillPath::Purchase const& purchase) { return purchase.item == item; });
    };
    std::vector<SkillPath::Purchase> found;
    for (SkillPath::Purchase const& purchase : path.needs)
        if (purchase.item && !names(found, purchase.item) && !(other && names(other->needs, purchase.item)))
            found.push_back(purchase);
    return found;
}

// The tools the recipes ask for, from the professions' table (ProfessionRules::TOOLS): a vendor's at its price, a made
// one at 0 (the path makes it). price: what a vendor asks for the item, in copper (live: its item template's)
template <class Price>
std::vector<SkillPath::ToolSource> ToolSourcesOf(Price const& price)
{
    std::vector<SkillPath::ToolSource> sources;
    for (ProfessionRules::ToolRow const& row : ProfessionRules::TOOLS)
        if (std::none_of(sources.begin(), sources.end(),
                         [&row](SkillPath::ToolSource const& source) { return source.item == row.Item; }))
            sources.push_back({row.Item, row.Category, row.Vendor ? static_cast<std::uint32_t>(price(row.Item)) : 0u});
    return sources;
}

inline UpkeepNeeds::NeedRates WithoutPath(UpkeepNeeds::NeedRates rates)
{
    rates.pathKnown = false;
    rates.pathPurchases.clear();
    rates.secondWaits = 0;
    rates.pathFood = 0;
    return rates;
}

// A path that chose no stretch says nothing of the ranks: a capped skill's rank stays due as without a path (WRL3: a
// path kept from before the skill reached its cap held the rank back). The food its queue cooks counts as carried,
// with or without a stretch (WR15)
inline UpkeepNeeds::NeedRates WithPath(UpkeepNeeds::NeedRates rates, SkillPath::Path const& path)
{
    rates.pathKnown = path.chosen != SkillPath::NONE;
    rates.pathPurchases = PurchasesOf(path);
    SkillPath::SecondChoice const& second = path.second;
    rates.secondWaits = second.craft && second.take != second.craft ? second.craft : 0;
    rates.pathFood = path.foodUnits;
    return rates;
}

// WPC49: the upkeep index's vendor offers ask no side. A recipe item no vendor of the bot's side sells is the auction
// line's alone: a vendor's need would hold gold for a buy that never happens
inline UpkeepNeeds::NeedRates WithPath(UpkeepNeeds::NeedRates rates, SkillPath::Path const& path,
                                       Recipes::RecipeIndex const& index, std::uint8_t side)
{
    rates = WithPath(rates, path);
    std::erase_if(rates.pathPurchases, [&index, side](UpkeepNeeds::PathPurchase const& purchase)
                  { return purchase.item && !index.ShopsToSide(purchase.item, side); });
    return rates;
}

constexpr std::uint32_t FIRST_CAP = 75;  // a new profession's cap before its first rank

// A profession weighed from its first point, as if the bot had just learned it, beside the skills it holds (their
// materials count: a herbalist's herbs, a miner's ore)
struct Fresh
{
    bool weighed{false};    // a stretch with a net worth: open, not worth it or short of gold
    bool open{false};       // a stretch worth it that the bot can pay
    bool waitsGold{false};  // a stretch worth it that the bot cannot pay yet
    double worth{0.0};      // the net worth of the open stretch the path would take, else the best one weighed
    SkillPath::Brings brings;
};

inline Fresh FreshOf(SkillPath::Path const& path, std::uint16_t skill)
{
    Fresh fresh;
    double perMinute = 0.0;
    for (SkillPath::Stretch const& stretch : path.weighed)
    {
        bool const open = stretch.reason == SkillPath::Reason::Open || stretch.reason == SkillPath::Reason::Chosen;
        if (stretch.skill != skill || (!open && stretch.reason != SkillPath::Reason::GoldShort &&
                                       stretch.reason != SkillPath::Reason::NotWorthIt))
            continue;
        fresh.waitsGold = fresh.waitsGold || (stretch.reason == SkillPath::Reason::GoldShort && stretch.netWorth > 0.0);
        if (open && (!fresh.open || stretch.perMinute > perMinute))
        {
            fresh.open = true;
            perMinute = stretch.perMinute;
            fresh.worth = stretch.netWorth;
            fresh.brings = stretch.brings;
        }
        else if (!fresh.open && (!fresh.weighed || stretch.netWorth > fresh.worth))
        {
            fresh.worth = stretch.netWorth;
            fresh.brings = stretch.brings;
        }
        fresh.weighed = true;
    }
    return fresh;
}

inline bool HoldsSkill(Snapshot const& snapshot, ProfessionRules::Skill skill)
{
    return std::any_of(snapshot.skills.begin(), snapshot.skills.end(), [skill](Planner::Skill const& held)
                       { return held.id == static_cast<std::uint16_t>(skill) && held.value > 0; });
}

// A gatherer's yields fetch more at the auction than at a vendor (auction house WA7a, PLAN 3.7): some node of its
// skill, or for skinning some skin, gives an item the world's market prices above the vendor's (Market::View::
// ProceedsOf). False without a market: only vendors buy, and the second gatherer's hold of WR11 stands
inline bool MarketPays(SkillPath::PathWorld const& world, ProfessionRules::Skill gatherer)
{
    if (world.market.Empty())
        return false;
    auto const pays = [&world](std::uint32_t item)
    {
        double const vendor = world.sellCopper ? world.sellCopper(item) : 0.0;
        return world.market.ProceedsOf(item, static_cast<std::uint32_t>(std::max(vendor, 0.0))) > 0.0;
    };
    std::uint16_t const skill = static_cast<std::uint16_t>(gatherer);
    if (gatherer == ProfessionRules::Skill::Skinning)
        return std::any_of(world.index.Drops().begin(), world.index.Drops().end(), [&](Recipes::DropRow const& row)
                           { return row.kind == Recipes::DropKind::Skin && row.skill == skill && pays(row.item); });
    return std::any_of(world.index.Nodes().begin(), world.index.Nodes().end(),
                       [&](Recipes::NodeRow const& row) { return row.skill == skill && pays(row.item); });
}

// The second main (PLAN 3.2, 3.3; WR.7: only a bot whose second slot is unlearned). Due once the bot holds its first
// main and has the gatherer's level, with the person's craft in the second slot and no second main held. The craft is
// taken when a stretch of it from its first point is worth it and paid for; else its learn waits. A bot short of gold
// weighs the gatherers whose yields the market buys above the vendors (MarketPays) and takes the one that brings the
// most instead when that is worth more than the craft
inline SkillPath::SecondChoice SecondOf(Snapshot const& snapshot, SkillPath::PathBot const& bot, bool shortOfGold,
                                        std::uint32_t gathererLevel, SkillPath::PathWorld const& world)
{
    using ProfessionRules::Skill;
    SkillPath::SecondChoice choice;
    if (!snapshot.person || snapshot.level < gathererLevel)
        return choice;
    Skill const first = snapshot.person->Mains[0];
    Skill const craft = snapshot.person->Mains[1];
    std::size_t const mainsHeld = static_cast<std::size_t>(
        std::count_if(snapshot.skills.begin(), snapshot.skills.end(), [](Planner::Skill const& held)
                      { return held.value > 0 && ProfessionRules::IsMain(static_cast<Skill>(held.id)); }));
    if (first == Skill::None || !ProfessionRules::Is(craft, ProfessionRules::Kind::Craft) ||
        !HoldsSkill(snapshot, first) || HoldsSkill(snapshot, craft) || mainsHeld >= ProfessionRules::MAX_MAINS)
        return choice;
    choice.craft = static_cast<std::uint16_t>(craft);
    choice.money = bot.money;
    // One weigh of the craft and, for a bot short of gold, the gatherers it could take instead, at their first point
    std::vector<Skill> insteadOf;
    for (Skill const gatherer : ProfessionRules::GATHERERS)
        if (shortOfGold && gatherer != first && !HoldsSkill(snapshot, gatherer) && MarketPays(world, gatherer))
            insteadOf.push_back(gatherer);
    SkillPath::PathBot fresh = bot;
    fresh.skills.push_back({choice.craft, 1, FIRST_CAP});
    for (Skill const gatherer : insteadOf)
        fresh.skills.push_back({static_cast<std::uint16_t>(gatherer), 1, FIRST_CAP});
    // Only the craft's and the gatherers' stretches are read below (FreshOf); the other held skills' stretches, the
    // chosen one and the claims are left out (LG21), the bot's full skill set kept for the materials
    std::vector<std::uint16_t> read{choice.craft};
    for (Skill const gatherer : insteadOf)
        read.push_back(static_cast<std::uint16_t>(gatherer));
    SkillPath::Path weighed;
    if (world.second == SkillPath::SecondWay::All)
        weighed = SkillPath::Weigh(fresh, world);
    else if (world.second == SkillPath::SecondWay::Narrow)
    {
        SkillPath::PathBot narrow = fresh;
        narrow.skills.erase(
            std::remove_if(narrow.skills.begin(), narrow.skills.end(), [&read](SkillPath::SkillLevel const& level)
                           { return std::find(read.begin(), read.end(), level.skill) == read.end(); }),
            narrow.skills.end());
        weighed = SkillPath::WeighOnly(narrow, world, read);
    }
    else
        weighed = SkillPath::WeighOnly(fresh, world, read);
    Fresh const crafted = FreshOf(weighed, choice.craft);
    choice.craftWorth = crafted.worth;
    if (crafted.open)
    {
        choice.take = choice.craft;
        choice.reason = SkillPath::Reason::Chosen;
        choice.brings = crafted.brings;
        return choice;
    }
    Fresh gathered;
    for (Skill const gatherer : insteadOf)
    {
        Fresh const candidate = FreshOf(weighed, static_cast<std::uint16_t>(gatherer));
        if (candidate.weighed && (!choice.gatherer || candidate.worth > gathered.worth))
        {
            choice.gatherer = static_cast<std::uint16_t>(gatherer);
            gathered = candidate;
        }
    }
    choice.gathererWorth = gathered.worth;
    if (choice.gatherer && gathered.worth > 0.0 && (!crafted.weighed || gathered.worth > crafted.worth))
    {
        choice.take = choice.gatherer;
        choice.reason = SkillPath::Reason::GoldShort;
        choice.brings = gathered.brings;
        return choice;
    }
    choice.reason = crafted.waitsGold ? SkillPath::Reason::GoldShort : SkillPath::Reason::NotWorthIt;
    choice.brings = crafted.brings;
    return choice;
}

// Short of gold: money below the reserve before the professions (the need factor's own test, NeedFor)
inline bool ShortOfGold(Snapshot const& snapshot, UpkeepNeeds::NeedList const& base, float earnCopperPerMinute)
{
    return Planner::Goals::NeedFor(snapshot, Planner::Goals::FromTraits(snapshot), ReserveBeforeProfession(base),
                                   earnCopperPerMinute)
        .shortOfReserve;
}

// Profession coverage WPC29 (WPC.21): each profession's reference from the bot's own situation (bot.references), and
// the held ones' session states. A gatherer's: the lower median of what the nodes (by their count) or the skinnable
// creatures of the zones it plays in and of the zone it stands in ask; a fisher's: of those zones' waters; a
// crafter's (cooking and first aid too): the lowest orange of its products from five levels below the bot's up to it
// (SessionRules.h). The zones it plays in (its level's bracket) stand for its quest route's: the route is built after
// the path, and its quests lie in them. A crafter's product gap: the levels between the bot and the nearest product a
// known recipe at its skill makes
constexpr std::uint32_t NO_PRODUCT_GAP = 99;

inline bool GathersBySkill(std::uint16_t skill)
{
    using ProfessionRules::Skill;
    return skill == static_cast<std::uint16_t>(Skill::Mining) ||
           skill == static_cast<std::uint16_t>(Skill::Herbalism) ||
           skill == static_cast<std::uint16_t>(Skill::Skinning) || skill == static_cast<std::uint16_t>(Skill::Fishing);
}

// The tables of a published recipe index (logic cost LG21): what the weigher groups and the references read of the
// index alone, and, with an item level function, the crafting recipes whose product has a level (FillReferences' rows),
// marked when `requiresLevel` says their product has no required level.
// Built once per index; immutable, so the planner's workers share it
inline std::shared_ptr<SkillPath::Tables const> BuildTables(
    Recipes::RecipeIndex const& index, std::function<std::uint32_t(std::uint32_t)> const& itemLevel,
    std::function<bool(std::uint32_t)> const& requiresLevel = {})
{
    auto tables = std::make_shared<SkillPath::Tables>(SkillPath::IndexTables(index));
    if (!itemLevel)
        return tables;
    tables->hasProducts = true;
    for (Recipes::Recipe const& recipe : index.Recipes())
    {
        if (!recipe.product || GathersBySkill(recipe.skill) || !IsProfession(recipe.skill))
            continue;
        std::uint32_t const level = itemLevel(recipe.product);
        if (!level)
            continue;
        std::optional<std::uint32_t> const orange = SkillPath::FirstSkill(recipe);
        if (!orange)
            continue;
        bool const unrequired = requiresLevel && !requiresLevel(recipe.product);
        tables->products.push_back({recipe.skill, recipe.minRank, recipe.spell, level, *orange, unrequired});
    }
    return tables;
}

// The same reference of one crafting skill, for a reader on the bot's own thread (SkillPathUpgrades.h); 0: none
inline std::uint32_t CraftReferenceOf(SkillPath::Tables const& tables, std::uint16_t skill, std::uint32_t level)
{
    std::vector<SessionRules::Product> products;
    for (SkillPath::Tables::Product const& row : tables.products)
        if (row.skill == skill)
            products.push_back({row.level, row.orange, row.unrequired});
    return SessionRules::CraftReference(products, level);
}

inline std::vector<SessionRules::SkillState> FillReferences(SkillPath::PathBot& bot, SkillPath::PathWorld const& world,
                                                            std::uint32_t zone)
{
    std::vector<std::uint32_t> zones = bot.zones;
    if (std::find(zones.begin(), zones.end(), zone) == zones.end())
        zones.push_back(zone);
    auto const inZones = [&zones](std::uint32_t at)
    { return std::find(zones.begin(), zones.end(), at) != zones.end(); };
    std::map<std::uint16_t, std::vector<SessionRules::Ask>> asks;
    for (Recipes::NodeRow const& row : world.index.Nodes())
        if (row.nodes && inZones(row.zone))
            asks[row.skill].push_back({row.reqSkill, row.nodes});
    auto const skinning = static_cast<std::uint16_t>(ProfessionRules::Skill::Skinning);
    for (SkillPath::Skinnable const& creature : world.skinnables)
        if (inZones(creature.zone))
            asks[skinning].push_back({Materials::SkinRequirement(creature.level), 1});
    if (world.fishSkill)
        for (std::uint32_t const at : zones)
            if (std::optional<std::int32_t> const asked = world.fishSkill(at))
                asks[static_cast<std::uint16_t>(ProfessionRules::Skill::Fishing)].push_back(
                    {static_cast<std::uint32_t>(std::max<std::int32_t>(*asked, 0)), 1});
    std::vector<std::uint32_t> known = bot.knownRecipes;
    std::sort(known.begin(), known.end());
    std::map<std::uint16_t, std::vector<SessionRules::Product>> products;
    std::map<std::uint16_t, std::uint32_t> gaps;
    auto const take = [&](std::uint16_t skill, std::uint32_t minRank, std::uint32_t spell, std::uint32_t level,
                          std::uint32_t orange, bool unrequired)
    {
        products[skill].push_back({level, orange, unrequired});
        auto const held = std::find_if(bot.skills.begin(), bot.skills.end(),
                                       [skill](SkillPath::SkillLevel const& s) { return s.skill == skill; });
        if (held == bot.skills.end() || held->value < minRank || !std::binary_search(known.begin(), known.end(), spell))
            return;
        std::uint32_t const gap = level > bot.level ? level - bot.level : bot.level - level;
        auto const [at, added] = gaps.try_emplace(skill, gap);
        if (!added)
            at->second = std::min(at->second, gap);
    };
    if (world.itemLevel && world.tables && world.tables->hasProducts)
        // LG21: the rows the index's tables hold, in the index's order (built with the item levels the world reads)
        for (SkillPath::Tables::Product const& row : world.tables->products)
            take(row.skill, row.minRank, row.spell, row.level, row.orange, row.unrequired);
    else if (world.itemLevel)
        for (Recipes::Recipe const& recipe : world.index.Recipes())
        {
            if (!recipe.product || GathersBySkill(recipe.skill) || !IsProfession(recipe.skill))
                continue;
            std::uint32_t const level = world.itemLevel(recipe.product);
            if (!level)
                continue;
            // its orange: the skill it is first learned at (WPC29d: the index's minRank is 1 for nearly every recipe)
            std::optional<std::uint32_t> const orange = SkillPath::FirstSkill(recipe);
            if (!orange)
                continue;
            take(recipe.skill, recipe.minRank, recipe.spell, level, *orange,
                 world.requiresLevel && !world.requiresLevel(recipe.product));
        }
    bot.references.clear();
    std::vector<SessionRules::SkillState> states;
    for (ProfessionRules::ProfessionInfo const& info : ProfessionRules::PROFESSIONS)
    {
        auto const skill = static_cast<std::uint16_t>(info.Which);
        bool const crafter = !GathersBySkill(skill);
        auto const asked = asks.find(skill);
        auto const made = products.find(skill);
        std::uint32_t const reference =
            crafter ? (made != products.end() ? SessionRules::CraftReference(made->second, bot.level) : 0)
                    : (asked != asks.end() ? SessionRules::AskedReference(asked->second) : 0);
        if (reference)
            bot.references.emplace_back(skill, reference);
        auto const held = std::find_if(bot.skills.begin(), bot.skills.end(),
                                       [skill](SkillPath::SkillLevel const& level) { return level.skill == skill; });
        if (held == bot.skills.end())
            continue;
        SessionRules::SkillState state;
        state.skill = skill;
        state.value = held->value;
        state.max = held->max;
        state.reference = reference;
        state.crafter = crafter;
        if (!crafter && asked != asks.end())
            state.nodesAboveShare = SessionRules::AboveShare(asked->second, held->value);
        auto const gap = gaps.find(skill);
        state.productLevelGap = gap != gaps.end() ? gap->second : NO_PRODUCT_GAP;
        states.push_back(state);
    }
    return states;
}

// WPC29f: the professions the path climbs (PathBot::climbs, anypath's rule for them alone): each held crafter (cooking
// and first aid too) that lags its reference (SessionRules::Lags), at every plan. The climb is the path a lagging
// line's town run reads (CraftLine), and the run's own worth decides the trip (EC.12). Economy EC17: before, the climb
// stood only in a session checkpoint's plan (WPC.26), so the newest plan's path held no stretch for a line whose low
// recipes bring nothing at the bot's level (alchemy, engineering) and its town run never started (ec-start run 2)
inline std::vector<std::uint16_t> LagClimbs(std::vector<SessionRules::SkillState> const& states)
{
    std::vector<std::uint16_t> climbs;
    for (SessionRules::SkillState const& state : states)
        if (state.crafter && SessionRules::Lags(state))
            climbs.push_back(state.skill);
    return climbs;
}

// The worker's order (WR11): the needs without the path, the path and the second choice from them, the needs with the
// path's recipes and ranks and the second choice (the reserve and the shortfall see them)
struct Computed
{
    UpkeepNeeds::NeedList needs;
    SkillPath::Path path;
    // The parts' microseconds, for their PerfMonitor rows: both needs lists, and the weigh with the second choice
    std::uint64_t needsMicros{0};
    std::uint64_t weighMicros{0};
};

inline Computed Compute(Snapshot const& snapshot, Planner::UpkeepIndex const& upkeep,
                        UpkeepNeeds::NeedRates const& rates, SkillPath::PathInputs const& inputs,
                        SkillPath::PathWorld const& world, std::vector<ZoneBracket> const& zones,
                        std::vector<std::uint32_t> const& categories)
{
    using Clock = std::chrono::steady_clock;
    auto const micros = [](Clock::time_point from, Clock::time_point to)
    { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(to - from).count()); };
    UpkeepNeeds::NeedRates const base = WithoutPath(rates);
    Computed computed;
    Clock::time_point const started = Clock::now();
    computed.needs = UpkeepNeeds::ComputeNeeds(snapshot, upkeep, base);
    Clock::time_point const needed = Clock::now();
    SkillPath::PathBot bot = BotOf(snapshot, inputs, computed.needs, zones, categories, rates.earnCopperPerMinute);
    std::vector<SessionRules::SkillState> session = FillReferences(bot, world, snapshot.zone);  // WPC29
    bot.climbs = LagClimbs(session);                                                            // WPC29f, EC17
    computed.path = SkillPath::Weigh(bot, world);
    computed.path.session = std::move(session);
    computed.path.second = SecondOf(snapshot, bot, ShortOfGold(snapshot, computed.needs, rates.earnCopperPerMinute),
                                    rates.gathererLevel, world);
    Clock::time_point const weighed = Clock::now();
    computed.needs = UpkeepNeeds::ComputeNeeds(snapshot, upkeep, WithPath(base, computed.path, world.index, bot.side));
    computed.needsMicros = micros(started, needed) + micros(weighed, Clock::now());
    computed.weighMicros = micros(needed, weighed);
    return computed;
}

// The consumables item use wants, from its answer's keeps (by entry), the lines' strongest offered entries and what
// the bot makes (WR15): each made entry up to its slot's wanted stock, the slot's entries one group, so the claims
// share the stock; the food slot's are upkeep's food
template <class Answer>
std::vector<SkillPath::ConsumableWant> ConsumablesOf(Answer const& answer)
{
    std::vector<SkillPath::ConsumableWant> wants;
    for (auto const& keep : answer.keeps)
        if (keep.keepUnits > 0 && keep.worthCopperEach > 0)
            wants.push_back({keep.entry, keep.keepUnits, keep.held, static_cast<float>(keep.worthCopperEach)});
    for (auto const& line : answer.lines)
        if (line.buyEntry && line.wantedStock > line.held && line.worthCopperEach > 0 &&
            std::none_of(wants.begin(), wants.end(),
                         [&line](SkillPath::ConsumableWant const& want) { return want.item == line.buyEntry; }))
            wants.push_back({line.buyEntry, line.wantedStock, line.held, static_cast<float>(line.worthCopperEach)});
    for (auto const& make : answer.makes)
    {
        std::size_t const slot = static_cast<std::size_t>(make.slot);
        if (slot >= answer.lines.size() || answer.lines[slot].wantedStock <= answer.lines[slot].held)
            continue;
        auto const& line = answer.lines[slot];
        SkillPath::ConsumableWant want{make.entry,
                                       line.wantedStock,
                                       line.held,
                                       static_cast<float>(make.worthCopperEach),
                                       static_cast<std::uint32_t>(slot + 1),
                                       make.slot == decltype(make.slot)::Food};
        auto const same = std::find_if(wants.begin(), wants.end(), [&make](SkillPath::ConsumableWant const& known)
                                       { return known.item == make.entry; });
        if (same != wants.end())
            *same = want;  // a held or offered entry the bot makes: the slot's stock, with the slot's others
        else
            wants.push_back(want);
    }
    std::sort(wants.begin(), wants.end(),
              [](SkillPath::ConsumableWant const& a, SkillPath::ConsumableWant const& b) { return a.item < b.item; });
    return wants;
}
}  // namespace SkillPathBridge

#endif
