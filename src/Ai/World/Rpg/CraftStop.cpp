/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// A craft errand's stop: which crafts it starts (the skill path's queue, then the disenchant outlet) and the disenchant
// row. The visit itself, its casts and its record are CraftVisit.cpp's

#include <algorithm>
#include <memory>
#include <vector>

#include "BankMailState.h"
#include "CraftRecord.h"
#include "CraftRules.h"
#include "CraftVisit.h"
#include "EnchantPieces.h"
#include "GoalInterface.h"
#include "Item.h"
#include "ItemUsageValue.h"
#include "ObjectMgr.h"
#include "PlannerBotState.h"
#include "PlannerRecipes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ProfessionConfig.h"
#include "SessionRules.h"
#include "SkillPathLive.h"
#include "SkillPathTypes.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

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

std::optional<CraftOrder> QueuedCraft(PlayerbotAI* botAI, std::size_t from, std::size_t& at, float& queueWorthCopper,
                                      SessionRules::Cause* skipped)
{
    using SessionRules::Cause;
    // EC2: the first craft passed over names why (a log field; the choice below is unchanged)
    auto const skip = [skipped](Cause cause)
    {
        if (skipped && *skipped == Cause::None)
            *skipped = cause;
    };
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
            if (!bot->HasSpell(craft.spell))
            {
                skip(Cause::NoRecipe);
                continue;
            }
            if (!ProcessableItem(bot, craft.spell, craft.source, stacks))
            {
                skip(Cause::NoMaterial);
                continue;
            }
            if (RecordRefuses(botAI, bot, craft.spell, craft.source, nullptr))
            {
                skip(Cause::Refused);
                continue;
            }
            at = i;
            return CraftOrder{craft.spell, craft.source, 0, std::min(casts, stacks)};
        }
        Recipes::Recipe const* recipe = index->RecipeOf(craft.spell);
        if (!recipe || !bot->HasSpell(Recipes::CastSpell(craft.spell)))
        {
            skip(Cause::NoRecipe);
            continue;
        }
        uint32 lacked = 0;
        for (Recipes::ItemCount const& reagent : recipe->reagents)
            if (reagent.count)
            {
                uint32 const held = bot->GetItemCount(reagent.item, false) / reagent.count;
                if (!held && !lacked)
                    lacked = reagent.item;
                casts = std::min(casts, held);
            }
        if (!casts)
        {
            // a material the path has a source for (SkillPath::Material::source, 0: blocked) is planned
            SkillPath::Material const* material = lacked ? SkillPath::MaterialOf(*path, lacked) : nullptr;
            skip(material && material->source ? Cause::MaterialPlanned : Cause::NoMaterial);
            continue;
        }
        if (RecordRefuses(botAI, bot, craft.spell, 0, recipe))
        {
            skip(Cause::Refused);
            continue;
        }
        // WPC34: an enchant goes on a worn piece of the bot's own that takes it (the bags first: the worn read and
        // its scores come last); with none it is not offered. Its scroll is a recipe of its own, cast on a vellum the
        // reagents above counted (WPC35b)
        if (recipe->effect == Recipes::Effect::Enchant && !EnchantTarget(bot, craft.spell))
        {
            skip(Cause::NoTarget);
            continue;
        }
        at = i;
        return CraftOrder{craft.spell, 0, recipe->focus, casts};
    }
    return std::nullopt;
}

std::optional<CraftOrder> QueuedStationCraft(PlayerbotAI* botAI, float& queueWorthCopper)
{
    std::size_t at = 0;
    std::optional<CraftOrder> order = QueuedCraft(botAI, 0, at, queueWorthCopper);
    while (order && !order->focus)
        order = QueuedCraft(botAI, at + 1, at, queueWorthCopper);
    return order;
}

bool BeginQueuedCraft(PlayerbotAI* botAI, uint8& tried, float reach)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot)
        return false;
    // The stop's visit runs: the stop holds until it ends
    if (VisitRunsOf(botAI->bankMail.visit, VisitKind::Craft))
        return true;

    bool const first = !tried;
    char const* reason = "no_craft";
    while (tried < CRAFT_STOP_QUEUE)
    {
        std::size_t at = 0;
        float worth = 0.0f;
        std::optional<CraftOrder> order = QueuedCraft(botAI, tried, at, worth);
        if (!order)
            break;
        tried = static_cast<uint8>(at + 1);
        std::optional<StationSpot> spot;
        if (order->focus)
        {
            char const* refusal = nullptr;
            spot = FindStationSpot(bot, order->focus, refusal);
            uint32 const fire = CraftRules::OwnStationSpell(order->focus);
            if (CanLightOwnStation(bot, fire) && (!spot || spot->distance > STATION_SEARCH_YARDS))
            {
                spot.reset();  // WR15: no fire this close, the cook lights its own where it stands
                order->fire = fire;
            }
            else if (!spot || spot->distance > reach)
            {
                reason = "no_station";
                continue;
            }
        }
        if (BeginCraftVisit(botAI, *order, spot ? &*spot : nullptr))
            return true;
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
            return true;
        }
        reason = "busy";
        break;
    }
    tried = static_cast<uint8>(CRAFT_STOP_QUEUE + STOP_PROCESSES);
    // Only the stop's first look writes its row: a later one ends the crafts the stop did
    if (first)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "craft", reason, 0.0f);
    return false;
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
        uint32 casts = 0;
        if (uint32 const entry = ProcessableItem(bot, DISENCHANT_SPELL, item->GetEntry(), casts))
            return CraftOrder{DISENCHANT_SPELL, entry, 0, std::clamp<uint32>(casts, 1, STOP_PROCESS_CASTS)};
    }
    return std::nullopt;
}

void NoteDisenchant(PlayerbotAI* botAI, Player* bot, uint32 entry, uint32 count)
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
    if (!botAI || !bot || !proto || !botAI->KeepsPossessions())
        return;
    // WPC18: a green bought to disenchant; the mark goes once the visit takes every unit the bags hold
    bool const bought = BoughtToDisenchant(botAI->bankMail, entry);
    if (bought && count >= bot->GetItemCount(entry, false))
        std::erase(botAI->bankMail.disenchantBought, entry);
    if (!WorldLog::Active())
        return;
    ItemUsageValue::DisenchantOutlet const outlet = ItemUsageValue::DisenchantOutletOf(botAI, proto);
    float const sellNow = static_cast<float>(proto->SellPrice);  // plain copper, as the outlet weighs it (WR14d)
    Professions::Reason const reason = bought              ? Professions::Reason::Bought
                                       : outlet.usedByPath ? Professions::Reason::UseSoon
                                                           : Professions::Reason::Income;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession,
                       Professions::ChoiceWord(Professions::Choice::Disenchant), Professions::ReasonWord(reason),
                       static_cast<float>(outlet.worthEach),
                       {{"sell_now", sellNow}, {"count", static_cast<float>(count)}}, entry);
}
}  // namespace BankMail
