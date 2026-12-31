/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// A craft errand's stop: which crafts it starts (the skill path's queue, then the disenchant outlet) and the disenchant
// row. A guildmate's order comes before them (guilds WGU4c). A craft for the bot itself leaves what it holds for a
// guild order (Guilds::OwnInBags). The visit itself, its casts and its record are CraftVisit.cpp's

#include <algorithm>
#include <memory>
#include <string_view>
#include <vector>

#include "BankMailState.h"
#include "CraftRecord.h"
#include "CraftRules.h"
#include "CraftVisit.h"
#include "EnchantPieces.h"
#include "ErrandRules.h"
#include "GoalInterface.h"
#include "GuildBankStore.h"
#include "GuildOrderBoard.h"
#include "GuildOrderWork.h"
#include "Item.h"
#include "ItemUsageValue.h"
#include "ItemWorthRules.h"
#include "ObjectMgr.h"
#include "PlannerBotState.h"
#include "PlannerRecipes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ProfessionConfig.h"
#include "SaleInputRules.h"
#include "SkillPathLive.h"
#include "SkillPathTypes.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldTravelConfig.h"

namespace BankMail
{
namespace
{
using EnchantPieces::EnchantTarget;

// The queue positions a craft errand's stop looks at (one craft visit each at most)
constexpr std::size_t CRAFT_STOP_QUEUE = 8;
// After the queue, the disenchant visits a stop makes at most (one item entry each, WR14c), and the casts of one
constexpr std::size_t STOP_PROCESSES = 4;
constexpr uint32 STOP_PROCESS_CASTS = 10;
constexpr uint32 DISENCHANT_SPELL = Recipes::ProcessSpell(Recipes::ProcessKind::Disenchant);

}  // namespace

bool StationFor(Player* bot, CraftOrder& order, float reach, std::optional<StationSpot>& spot)
{
    spot.reset();
    if (!order.focus)
        return true;
    char const* refusal = nullptr;
    spot = FindStationSpot(bot, order.focus, refusal);
    // Players light cooking fires only: the other foci have their spawned stations
    uint32 const fire = CraftRules::OwnStationSpell(order.focus);
    CraftRules::StationChoice const choice = CraftRules::ChooseStation(
        spot ? spot->distance : -1.0f, [&] { return fire && FireBurnsNear(bot, order.focus); },
        OwnFireOf(bot, order.focus), STATION_SEARCH_YARDS, reach);
    order.burning = choice == CraftRules::StationChoice::Burning;
    order.fire = choice == CraftRules::StationChoice::Own ? fire : 0;
    if (choice != CraftRules::StationChoice::Spawned)
        spot.reset();
    return choice != CraftRules::StationChoice::None;
}

namespace
{
// Economy 2 ED11a: at the skill cap no cast gives a point: the trip's rank was not learned
bool LacksRank(Player* bot, Recipes::Recipe const& recipe)
{
    return bot->GetPureSkillValue(recipe.skill) >= bot->GetPureMaxSkillValue(recipe.skill);
}

// Economy EC15b: the town run's craft (TownRun) as its casts and the bags allow now, with the queue's tests (the
// recipe known, no record refusing it, an enchant's worn piece). The path's queue holds only the crafts the bags
// allowed at its compute, so a craft from the run's purchases is not in it. Null: none, and why (economy EC61)
std::optional<CraftOrder> TownRunCraft(PlayerbotAI* botAI, Player* bot, TownRun const& run, char const*& why)
{
    std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex();
    Recipes::Recipe const* recipe = index ? index->RecipeOf(run.recipe) : nullptr;
    why = "no_recipe";
    if (!recipe || !bot->HasSpell(Recipes::CastSpell(run.recipe)))
        return std::nullopt;
    why = "no_rank";  // the materials stay for a later run
    if (LacksRank(bot, *recipe))
        return std::nullopt;
    uint32 casts = std::max<uint32>(run.casts, 1);
    for (Recipes::ItemCount const& reagent : recipe->reagents)
        if (reagent.count)
            casts = std::min(casts, Guilds::OwnInBags(bot, reagent.item) / reagent.count);
    why = !casts                                                                          ? "no_materials"
          : RecordRefuses(botAI, bot, run.recipe, 0, recipe)                              ? "tried"
          : recipe->effect == Recipes::Effect::Enchant && !EnchantTarget(bot, run.recipe) ? "no_piece"
                                                                                          : nullptr;
    if (why)
        return std::nullopt;
    return CraftOrder{run.recipe, 0, recipe->focus, casts};
}

// Economy ED5d: the milling the town run's craft waits for, once: the herb's casts for the run, at most what the bags
// hold. Null: nothing to mill
std::optional<CraftOrder> TownRunMill(PlayerbotAI* botAI, Player* bot, TownRun const& run)
{
    std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex();
    Recipes::Recipe const* recipe = index ? index->RecipeOf(run.recipe) : nullptr;
    uint32 const milling = Recipes::ProcessSpell(Recipes::ProcessKind::Mill);
    uint32 stacks = 0;
    if (!run.herb.Takes || run.milled || !recipe || LacksRank(bot, *recipe) || !bot->HasSpell(milling) ||
        !ProcessableItem(bot, milling, run.herb.Item, stacks) ||
        RecordRefuses(botAI, bot, milling, run.herb.Item, nullptr))
        return std::nullopt;
    uint32 const casts = WorldTravel::MillCasts(run.herb, std::max<uint32>(run.casts, 1));
    return CraftOrder{milling, run.herb.Item, 0, std::min(casts, stacks)};
}

// Economy EC40b: a sale order's craft (SaleInputs::Run) as the units it bought and its spare ones allow, at most what
// the bags hold now (the purchases came by mail), marked for sale at what the inputs cost. Null: none
std::optional<CraftOrder> SaleOrderCraft(PlayerbotAI* botAI, Player* bot, SaleInputs::Order const& order)
{
    std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex();
    Recipes::Recipe const* recipe = index ? index->RecipeOf(order.spell) : nullptr;
    if (!recipe || !bot->HasSpell(Recipes::CastSpell(order.spell)))
        return std::nullopt;
    uint32 casts = SaleInputs::CastsOf(order);
    for (SaleInputs::OrderInput const& input : order.inputs)
        casts = std::min(casts, Guilds::OwnInBags(bot, input.item) / input.perCast);
    if (!casts || Cooling(bot, *recipe) || RecordRefuses(botAI, bot, order.spell, 0, recipe))
        return std::nullopt;
    return CraftOrder{order.spell, 0, recipe->focus, casts, 0, SaleInputs::MadeCopperEach(order, casts)};
}
}  // namespace

std::vector<CraftOrder> GuildOrderCrafts(PlayerbotAI* botAI)
{
    std::vector<CraftOrder> crafts;
    std::vector<Guilds::OrderCraft> const owed = Guilds::OrderCrafts(botAI);
    std::shared_ptr<Recipes::RecipeIndex const> const index = owed.empty() ? nullptr : Planner::CurrentRecipeIndex();
    for (Guilds::OrderCraft const& each : owed)
        if (Recipes::Recipe const* recipe = index ? index->RecipeOf(each.spell) : nullptr;
            recipe && !Cooling(botAI->GetBot(), *recipe))
        {
            CraftOrder& order = crafts.emplace_back(CraftOrder{each.spell, 0, recipe->focus, each.casts});
            order.guildOrder = each.order;
        }
    return crafts;
}

bool CanCraftHere(PlayerbotAI* botAI, Recipes::Recipe const& recipe, float reach)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !bot->HasSpell(Recipes::CastSpell(recipe.spell)) ||
        !std::all_of(recipe.tools.begin(), recipe.tools.end(),
                     [bot](uint32 tool) { return bot->HasItemCount(tool, 1); }) ||
        !std::all_of(recipe.toolCategories.begin(), recipe.toolCategories.end(),
                     [bot](uint32 category) { return bot->HasItemTotemCategory(category); }))
        return false;
    CraftOrder order{recipe.spell, 0, recipe.focus, 1};
    std::optional<StationSpot> spot;
    return StationFor(bot, order, reach, spot);
}

std::optional<CraftOrder> QueuedCraft(PlayerbotAI* botAI, std::size_t from, std::size_t& at, float& queueWorthCopper)
{
    at = 0;
    queueWorthCopper = 0.0f;
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    Planner::GoalApply::BotGoals const* goals = bot && botAI->KeepsPossessions() ? botAI->planner.goals.get() : nullptr;
    SkillPath::Path const* path = goals ? goals->path.get() : nullptr;
    std::shared_ptr<Recipes::RecipeIndex const> const index = path ? Planner::CurrentRecipeIndex() : nullptr;
    if (!index)
        return std::nullopt;
    if (goals->gatherRates && goals->gatherRates->exchange > 0.0f)
        queueWorthCopper = static_cast<float>(SkillPath::QueueWorth(*path) / goals->gatherRates->exchange);
    for (std::size_t i = from; i < path->queue.size() && i < CRAFT_STOP_QUEUE; ++i)
    {
        SkillPath::Craft const& craft = path->queue[i];
        // The queued casts, at most what the bags hold now (a processing yield is random, WR14e)
        uint32 casts = std::max<uint32>(craft.casts, 1);
        if (craft.source)
        {
            // Prospecting or milling the held item: the processing cast of `craft process`
            uint32 stacks = 0;
            if (!bot->HasSpell(craft.spell) || !ProcessableItem(bot, craft.spell, craft.source, stacks) ||
                RecordRefuses(botAI, bot, craft.spell, craft.source, nullptr))
                continue;
            at = i;
            return CraftOrder{craft.spell, craft.source, 0, std::min(casts, stacks)};
        }
        Recipes::Recipe const* recipe = index->RecipeOf(craft.spell);
        if (!recipe || !bot->HasSpell(Recipes::CastSpell(craft.spell)) || Cooling(bot, *recipe))
            continue;
        for (Recipes::ItemCount const& reagent : recipe->reagents)
            if (reagent.count)
                casts = std::min(casts, Guilds::OwnInBags(bot, reagent.item) / reagent.count);
        if (!casts || RecordRefuses(botAI, bot, craft.spell, 0, recipe))
            continue;
        // WPC34: an enchant goes on a worn piece of the bot's own that takes it (the bags first: the worn read and
        // its scores come last); with none it is not offered. Its scroll is a recipe of its own, cast on a vellum the
        // reagents above counted (WPC35b)
        if (recipe->effect == Recipes::Effect::Enchant && !EnchantTarget(bot, craft.spell))
            continue;
        at = i;
        return CraftOrder{craft.spell, 0, recipe->focus, casts};
    }
    return std::nullopt;
}

std::optional<CraftOrder> QueuedStationCraft(PlayerbotAI* botAI, float& queueWorthCopper)
{
    // Economy EC60: no trip for a craft at the bot's own fire while its spell cools
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    for (CraftOrder const& order : GuildOrderCrafts(botAI))
        if (order.focus && OwnFireOf(bot, order.focus) != CraftRules::OwnFire::Cooling)
        {
            queueWorthCopper = WorldTravel::FavourWorth(WorldTravel::CurrentRates(
                botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet(),
                sPlayerbotAIConfig.WorldTravel.SlotBands[WorldTravel::LevelBand(bot->GetLevel())]));
            return order;
        }
    std::size_t at = 0;
    std::optional<CraftOrder> order = QueuedCraft(botAI, 0, at, queueWorthCopper);
    while (order && (!order->focus || OwnFireOf(bot, order->focus) == CraftRules::OwnFire::Cooling))
        order = QueuedCraft(botAI, at + 1, at, queueWorthCopper);
    return order;
}

CraftBegins BeginQueuedCraft(PlayerbotAI* botAI, uint8& tried, float reach)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot)
        return CraftBegins::None;
    // The stop's visit runs: the stop holds until it ends
    if (VisitRunsOf(botAI->bankMail.visit, VisitKind::Craft))
        return CraftBegins::Visit;

    bool const first = !tried;
    char const* reason = "no_craft";
    TownRun& run = botAI->bankMail.townRun;
    std::optional<StationSpot> spot;
    for (CraftOrder& order : GuildOrderCrafts(botAI))
    {
        if (std::find(run.orders.begin(), run.orders.end(), order.guildOrder) != run.orders.end() ||
            !StationFor(bot, order, reach, spot) || !BeginCraftVisit(botAI, order, spot ? &*spot : nullptr))
            continue;
        run.orders.push_back(order.guildOrder);
        return CraftBegins::Visit;
    }
    // Economy EC15b: then the town run's own craft, once; ED5d: after its milling, whose visit the stop waits for
    char const* runRefusal = nullptr;
    if (first && run.recipe && !run.crafted)
    {
        std::optional<CraftOrder> order = TownRunMill(botAI, bot, run);
        bool const mill = order.has_value();
        if (!mill)
            order = TownRunCraft(botAI, bot, run, runRefusal);
        if (order && !StationFor(bot, *order, reach, spot))
            runRefusal = OwnFireOf(bot, order->focus) == CraftRules::OwnFire::Cooling ? "fire_cooling" : "no_station";
        else if (order && BeginCraftVisit(botAI, *order, spot ? &*spot : nullptr))
        {
            if (mill)
            {
                run.milled = true;
                return CraftBegins::Visit;
            }
            run.crafted = run.open = true;
            // Economy 3 EF2: what it makes now is no longer left, and it takes over what its last run kept
            run.left = std::max<uint32>(run.casts, 1);
            if (run.kept.Recipe == run.recipe)
                run.kept = {};
            return CraftBegins::TownRun;
        }
        else if (order)
            runRefusal = "busy";
        // Economy EC61: the run made nothing. A running visit and the own fire's cooldown are no answers: they pass
        // without a change of the line, which a record would then hold back for good
        std::string_view const answer = runRefusal;
        if (answer != "busy" && answer != "fire_cooling")
            WorldTravel::NoteRunEnd(botAI->bankMail.triedRun, run.planned, false, false, run.cut);
    }
    // Economy EC40b: then the products the trip bought inputs for, each once
    for (SaleInputs::Order& sale : botAI->bankMail.saleRun.crafts)
    {
        std::optional<CraftOrder> order = sale.crafted ? std::nullopt : SaleOrderCraft(botAI, bot, sale);
        if (order && StationFor(bot, *order, reach, spot) && BeginCraftVisit(botAI, *order, spot ? &*spot : nullptr))
        {
            sale.crafted = true;
            return CraftBegins::Visit;
        }
    }
    while (tried < CRAFT_STOP_QUEUE)
    {
        std::size_t at = 0;
        float worth = 0.0f;
        std::optional<CraftOrder> order = QueuedCraft(botAI, tried, at, worth);
        if (!order)
            break;
        tried = static_cast<uint8>(at + 1);
        if (!StationFor(bot, *order, reach, spot))
        {
            reason = "no_station";
            continue;
        }
        if (BeginCraftVisit(botAI, *order, spot ? &*spot : nullptr))
        {
            return CraftBegins::Visit;
        }
        reason = "busy";
    }
    // Then what the item rules give to the disenchant outlet (WR14c): one processing visit per item entry, bounded
    tried = static_cast<uint8>(std::max<std::size_t>(tried, CRAFT_STOP_QUEUE));
    while (tried < CRAFT_STOP_QUEUE + STOP_PROCESSES)
    {
        ++tried;
        std::optional<CraftOrder> const order = DisenchantOrder(botAI);
        if (!order)
            break;
        if (BeginCraftVisit(botAI, *order, nullptr))
        {
            NoteDisenchant(botAI, bot, order->source, order->casts);
            return CraftBegins::Visit;
        }
        reason = "busy";
        break;
    }
    tried = static_cast<uint8>(CRAFT_STOP_QUEUE + STOP_PROCESSES);
    // Only the stop's first look writes its row: a later one ends the crafts the stop did (the town run's too)
    if (first && !run.crafted && run.orders.empty())
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "craft", runRefusal ? runRefusal : reason, 0.0f);
    return CraftBegins::None;
}

std::vector<EnchantPieces::DueRune> RunesToCast(PlayerbotAI* botAI, Player* bot)
{
    if (!botAI || !bot || bot->getClass() != CLASS_DEATH_KNIGHT || !botAI->KeepsPossessions())
        return {};
    std::vector<EnchantPieces::DueRune> due = EnchantPieces::DueRunes(bot);
    std::erase_if(
        due, [&](EnchantPieces::DueRune const& rune) { return RecordRefuses(botAI, bot, rune.spell, 0, nullptr); });
    return due;
}

void RuneStop(PlayerbotAI* botAI, uint8& tried, float reach, bool& rune, bool& visited)
{
    // Two hands, each with one more try after an interruption
    constexpr uint8 RUNE_STOP_CASTS = 4;
    Player* bot = botAI->GetBot();
    if (VisitRunsOf(botAI->bankMail.visit, VisitKind::Craft))
        return;
    char const* reason = "no_rune";
    std::vector<EnchantPieces::DueRune> const due = RunesToCast(botAI, bot);
    if (!due.empty() && tried < RUNE_STOP_CASTS)
    {
        ++tried;
        CraftOrder const order{due.front().spell, 0, CraftRules::Focus::RUNEFORGE, 1};
        char const* refusal = nullptr;
        std::optional<StationSpot> const spot = FindStationSpot(bot, order.focus, refusal);
        if (!spot || spot->distance > reach)
            reason = "no_station";
        else if (BeginCraftVisit(botAI, order, &*spot))
        {
            visited = true;
            return;
        }
        else
            reason = "busy";
    }
    rune = false;
    // A stop that cast nothing says why; the casts' own rows tell the rest
    if (!visited)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "rune", reason, 0.0f);
}

std::optional<CraftOrder> DisenchantOrder(PlayerbotAI* botAI)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !botAI->KeepsPossessions() || !bot->HasSpell(DISENCHANT_SPELL))
        return std::nullopt;
    AiObjectContext* context = botAI->GetAiObjectContext();
    for (Item* item : AI_VALUE2(std::vector<Item*>, "inventory items",
                                "usage " + std::to_string(static_cast<uint32>(ITEM_USAGE_DISENCHANT))))
    {
        // Not what came from the guild bank (guilds WGU2b): of its entry only the units beyond the marked ones
        uint32 const free = GuildBankStore::FreeInBags(bot, item->GetEntry());
        uint32 casts = 0;
        uint32 const entry = free ? ProcessableItem(bot, DISENCHANT_SPELL, item->GetEntry(), casts) : 0;
        // Not one a failed visit refuses (full bags): the stop would repeat that visit
        if (entry && !RecordRefuses(botAI, bot, DISENCHANT_SPELL, entry, nullptr))
            return CraftOrder{DISENCHANT_SPELL, entry, 0,
                              std::clamp<uint32>(std::min(casts, free), 1, STOP_PROCESS_CASTS)};
    }
    return std::nullopt;
}

void NoteDisenchant(PlayerbotAI* botAI, Player* bot, uint32 entry, uint32 count)
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
    if (!botAI || !bot || !proto || !botAI->KeepsPossessions())
        return;
    if (!WorldLog::Active())
        return;
    ItemUsageValue::DisenchantOutlet const outlet = ItemUsageValue::DisenchantOutletOf(botAI, proto);
    float const sellNow = static_cast<float>(proto->SellPrice);  // plain copper, as the outlet weighs it (WR14d)
    // WPC18: a green bought to disenchant; its mark stays until the visit's end (WriteCraftEnd)
    bool const bought = BoughtToDisenchant(botAI->bankMail, entry);
    Professions::Reason const reason = bought              ? Professions::Reason::Bought
                                       : outlet.usedByPath ? Professions::Reason::UseSoon
                                                           : Professions::Reason::Income;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession,
                       Professions::ChoiceWord(Professions::Choice::Disenchant), Professions::ReasonWord(reason),
                       static_cast<float>(outlet.worthEach),
                       {{"sell_now", sellNow}, {"count", static_cast<float>(count)}}, entry);
}
}  // namespace BankMail
