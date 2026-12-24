/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CraftVisit.h"

#include <algorithm>
#include <memory>
#include <vector>

#include "Bag.h"
#include "BankMailService.h"
#include "BankMailState.h"
#include "CellImpl.h"
#include "CheckMountStateAction.h"
#include "CraftRecord.h"
#include "CraftRules.h"
#include "EnchantPieces.h"
#include "EnchantRules.h"
#include "ErrandRules.h"
#include "EventLog.h"
#include "GameObject.h"
#include "GoalInterface.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "GuildOrderBoard.h"
#include "InventorySlots.h"
#include "Item.h"
#include "ItemUsageValue.h"
#include "Log.h"
#include "Map.h"
#include "MaterialRules.h"
#include "MotionMaster.h"
#include "MountRules.h"
#include "MoveSpline.h"
#include "NewRpgHelpers.h"
#include "ObjectMgr.h"
#include "PlaceFeed.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerRecipes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ProfessionConfig.h"
#include "RandomPlayerbotMgr.h"
#include "RuneRules.h"
#include "SkillPathLive.h"
#include "SkillPathTypes.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

namespace BankMail
{
namespace
{
// The walk stops this far inside the station's own range, so the cast's range test (IsWithinDistInMap) holds
constexpr float RANGE_MARGIN_YARDS = 1.0f;
constexpr float MIN_APPROACH_YARDS = 1.0f;

struct ProcessSpell
{
    char const* word;
    uint32 spell;
    Recipes::ProcessKind kind;
};
constexpr ProcessSpell PROCESS_SPELLS[] = {
    {"disenchant", Recipes::ProcessSpell(Recipes::ProcessKind::Disenchant), Recipes::ProcessKind::Disenchant},
    {"prospect", Recipes::ProcessSpell(Recipes::ProcessKind::Prospect), Recipes::ProcessKind::Prospect},
    {"mill", Recipes::ProcessSpell(Recipes::ProcessKind::Mill), Recipes::ProcessKind::Mill}};

ProcessSpell const* ProcessOfSpell(uint32 spell)
{
    for (ProcessSpell const& process : PROCESS_SPELLS)
        if (process.spell == spell)
            return &process;
    return nullptr;
}

// The index's process row the item falls under (disenchant: by the item's loot id; prospect, mill: by its entry)
Recipes::Process const* ProcessRowOf(Recipes::RecipeIndex const& index, Recipes::ProcessKind kind,
                                     ItemTemplate const* proto)
{
    uint32 const key = kind == Recipes::ProcessKind::Disenchant ? proto->DisenchantID : proto->ItemId;
    if (!key)
        return nullptr;
    for (Recipes::Process const& row : index.Processes())
        if (row.kind == kind && row.source == key)
            return &row;
    return nullptr;
}

// How many of the item the process takes per cast, or 0 when the bot may not process it (its skill, the core's
// disenchant skill)
uint32 ConsumedBy(Player* bot, Recipes::RecipeIndex const& index, Recipes::ProcessKind kind, ItemTemplate const* proto)
{
    Recipes::Process const* row = proto ? ProcessRowOf(index, kind, proto) : nullptr;
    if (!row)
        return 0;
    uint32 const skill = bot->GetSkillValue(row->skill);
    if (skill < row->rank)
        return 0;
    if (kind == Recipes::ProcessKind::Disenchant && proto->RequiredDisenchantSkill > 0 &&
        skill < static_cast<uint32>(proto->RequiredDisenchantSkill))
        return 0;
    return std::max<uint32>(row->consumed, 1);
}

// Bag reads: the bot's own map thread inside its AI update, or the world thread between the map updates. Each bag
// item, backpack first, until the visitor says stop
template <typename Visitor>
void ForEachBagItem(Player* bot, Visitor&& visit)
{
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            if (!visit(item))
                return;
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
    {
        Bag* bag = bot->GetBagByPos(bagSlot);
        if (!bag)
            continue;
        for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
            if (Item* item = bag->GetItemByPos(static_cast<uint8>(slot)))
                if (!visit(item))
                    return;
    }
}

// A stack of the entry holding at least minCount (the core checks the target stack, not the bags' total)
Item* StackOf(Player* bot, uint32 entry, uint32 minCount)
{
    Item* found = nullptr;
    ForEachBagItem(bot,
                   [&](Item* item)
                   {
                       if (item->GetEntry() != entry || item->GetCount() < minCount)
                           return true;
                       found = item;
                       return false;
                   });
    return found;
}

// WPC35b: the smallest stack of the entry, the vellum a scroll is cast on: the core takes the one vellum from it, so
// a last vellum frees its slot for the scroll as the craft rules count it
Item* SmallestStackOf(Player* bot, uint32 entry)
{
    Item* found = nullptr;
    ForEachBagItem(bot,
                   [&](Item* item)
                   {
                       if (item->GetEntry() == entry && (!found || item->GetCount() < found->GetCount()))
                           found = item;
                       return true;
                   });
    return found;
}

Recipes::Recipe const* RecipeOf(Recipes::RecipeIndex const& index, uint32 spell) { return index.RecipeOf(spell); }

using EnchantPieces::PermanentEnchantOf;

using EnchantPieces::EnchantTarget;

CraftRules::RecipeView ViewOf(Recipes::Recipe const& recipe)
{
    CraftRules::RecipeView view;
    view.spell = recipe.spell;
    view.product = recipe.product;
    view.productCount = recipe.productCount;
    view.focus = recipe.focus;
    for (Recipes::ItemCount const& reagent : recipe.reagents)
        view.reagents.push_back({reagent.item, reagent.count});
    view.tools = recipe.tools;
    view.toolCategories = recipe.toolCategories;
    return view;
}

// The bags as the craft rules see them for one recipe: the counts of its reagents, tools and product, the free
// slots, the tool categories held and the station in reach
CraftRules::BagState BagsOf(Player* bot, CraftRules::RecipeView const& view, bool stationInReach)
{
    CraftRules::BagState bags;
    auto const note = [&](uint32 item)
    {
        if (!item || bags.items.count(item))
            return;
        bags.items[item] = bot->GetItemCount(item, false);
        if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item))
            bags.maxStack[item] = proto->GetMaxStackSize();
    };
    for (CraftRules::Reagent const& reagent : view.reagents)
        note(reagent.item);
    for (uint32 tool : view.tools)
        note(tool);
    note(view.product);
    bags.capacity = WorldTravel::FreeGeneralSlots(bot) + bags.SlotsUsed();
    for (uint32 category : view.toolCategories)
        if (bot->HasItemTotemCategory(category))
            bags.categoriesHeld.insert(category);
    if (stationInReach && view.focus)
        bags.focusInReach.insert(view.focus);
    return bags;
}

std::optional<VisitEnd> EndOfVerdict(CraftRules::Verdict verdict)
{
    switch (verdict)
    {
        case CraftRules::Verdict::Castable:
            return std::nullopt;
        case CraftRules::Verdict::NoMaterials:
        case CraftRules::Verdict::NoTool:
            return VisitEnd::NoMaterials;
        case CraftRules::Verdict::Cooling:
            return VisitEnd::Cooling;
        case CraftRules::Verdict::BagsFull:
            return VisitEnd::BagsFull;
        case CraftRules::Verdict::NoStation:
            return VisitEnd::NoStation;
        default:
            return VisitEnd::Done;
    }
}

// A cast the core refused (PlayerbotAI::LastPrepareResult): the visit's end for it; the raw result is logged
VisitEnd EndOfCastResult(int32 result)
{
    switch (result)
    {
        case SPELL_FAILED_REAGENTS:
        case SPELL_FAILED_TOTEMS:
        case SPELL_FAILED_TOTEM_CATEGORY:
        case SPELL_FAILED_ITEM_NOT_FOUND:
        case SPELL_FAILED_ITEM_GONE:
        case SPELL_FAILED_NEED_MORE_ITEMS:
            return VisitEnd::NoMaterials;
        case SPELL_FAILED_REQUIRES_SPELL_FOCUS:
            return VisitEnd::NoStation;
        case SPELL_FAILED_TOO_MANY_OF_ITEM:
        case SPELL_FAILED_DONT_REPORT:  // the core's create-item check sends its bag error and reports nothing
            return VisitEnd::BagsFull;
        default:
            return VisitEnd::Done;
    }
}

// What a visit stopped for its materials lacked (WR19c; economy EC2): the first reagent the bot holds too few of for
// one cast, else the first tool it holds none of (an item), else the first tool category it holds no item of (an
// enchanter's rod: the craft rules' NoTool, a visit end NoMaterials); none of them: the core refused the cast for its
// item target (SPELL_FAILED_ITEM_NOT_FOUND, ITEM_GONE)
struct Lacked
{
    uint32 item{0};
    uint32 category{0};
};

Lacked LackedOf(Player* bot, Recipes::Recipe const& recipe)
{
    for (Recipes::ItemCount const& reagent : recipe.reagents)
        if (bot->GetItemCount(reagent.item, false) < reagent.count)
            return {reagent.item, 0};
    for (uint32 const tool : recipe.tools)
        if (!bot->HasItemCount(tool, 1))
            return {tool, 0};
    for (uint32 const category : recipe.toolCategories)
        if (!bot->HasItemTotemCategory(category))
            return {0, category};
    return {};
}

// The visit's profession row (WR19b's amounts, WR14b): value the products' worth in copper (what a vendor pays for the
// recipe's products made; 0 for a processing cast, whose random yields are the ItemIn craft rows), reagents the copper
// the casts used up (CopperEach per unit, the processed items for a processing cast), made the casts made. The units
// used up are one ItemOut craft row per reagent (WR19c); a visit stopped for its materials names in place of the
// source the item it lacked (missing: a reagent or a tool, LackedOf; a tool category it lacks as `category`). EC2:
// a recipe with a product names it (`product`, a scroll's recipe its scroll)
void WriteCraftRow(PlayerbotAI* botAI, Player* bot, CraftVisitData const& visit, VisitEnd end)
{
    using Professions::Choice;
    using Professions::Reason;
    Planner::GoalApply::BotGoals const* goals = botAI->planner.goals.get();
    SkillPath::Path const* path = goals ? goals->path.get() : nullptr;
    // PN9: a done end with nothing made names its cause, the core's refusal or a spell the index lacks; an interruption
    // (and a full bag, wr-craft's row) stays locked
    auto const indexLacks = [&visit]()
    {
        std::shared_ptr<Recipes::RecipeIndex const> const known = Planner::CurrentRecipeIndex();
        return !ProcessOfSpell(visit.spell) && (!known || !RecipeOf(*known, visit.spell));
    };
    // WPC34: an enchant recipe's permanent enchant; a done end of one with nothing cast found no worn piece it was
    // worth going on
    uint32 const enchant = visit.source ? 0 : PermanentEnchantOf(visit.spell);
    // a craft for sale (WA7b, EC40b) was marked as the visit began
    Reason const reason = visit.made                     ? (visit.forSale ? Reason::Sale : Reason::UseSoon)
                          : end == VisitEnd::NoMaterials ? Reason::NoSource
                          : end == VisitEnd::NoStation || end == VisitEnd::NoSpot || end == VisitEnd::Unreached
                              ? Reason::NoStation
                          : end == VisitEnd::Cooling  ? Reason::Cooling
                          : end != VisitEnd::Done     ? Reason::Locked
                          : visit.lastResult >= 0     ? Reason::NotReady
                          : enchant && !visit.refused ? Reason::NotWorthIt
                          : indexLacks()              ? Reason::NoRecipe
                                                      : Reason::Locked;
    bool const lacked = !visit.made && end == VisitEnd::NoMaterials;
    // item use WI22e (WI.16): an enchant the path queued for the bot's own gear outside the skill path, a perk
    bool const perk = enchant && path && SkillPath::ForOwnUse(*path, visit.spell);
    std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex();
    // Economy EC15b: the town run's craft (TownRun) names its origin with the units it used beyond what the bot held
    // at the plan: bought in the visit
    TownRun const& run = botAI->bankMail.townRun;
    bool const town = !visit.source && run.crafted && run.recipe == visit.spell;
    uint64 bought = 0;
    uint64 products = 0;
    uint64 reagents = 0;
    Lacked missing;
    uint32 product = 0;
    if (ProcessSpell const* process = index ? ProcessOfSpell(visit.spell) : nullptr)
    {
        uint64 const units =
            uint64(visit.made) * ConsumedBy(bot, *index, process->kind, sObjectMgr->GetItemTemplate(visit.source));
        reagents = units * Planner::MaterialCopperEach(path, visit.source);
        if (units)
        {
            EventLog::Emit(bot, EventLog::EventType::ItemOut, "craft", visit.source, static_cast<int64>(units));
            PlaceFeed::NoteSale(bot, visit.source, static_cast<uint32>(units), 0);  // economy EC36b: used, not sold
        }
        missing.item = visit.source;
    }
    else if (Recipes::Recipe const* recipe = index ? RecipeOf(*index, visit.spell) : nullptr)
    {
        product = recipe->product;
        ItemTemplate const* made = product ? sObjectMgr->GetItemTemplate(product) : nullptr;
        products = made ? uint64(visit.made) * std::max<uint32>(recipe->productCount, 1) * made->SellPrice : 0;
        for (Recipes::ItemCount const& reagent : recipe->reagents)
        {
            uint64 const units = uint64(visit.made) * reagent.count;
            reagents += units * Planner::MaterialCopperEach(path, reagent.item);
            if (units)
            {
                EventLog::Emit(bot, EventLog::EventType::ItemOut, "craft", reagent.item, static_cast<int64>(units));
                PlaceFeed::NoteSale(bot, reagent.item, static_cast<uint32>(units), 0);
            }
            auto const held =
                std::find_if(run.held.begin(), run.held.end(), [&reagent](std::pair<uint32, uint32> const& entry)
                             { return entry.first == reagent.item; });
            uint64 const before = held != run.held.end() ? held->second : 0;
            if (town && units > before)
                bought += units - before;
        }
        if (lacked)
            missing = LackedOf(bot, *recipe);
    }
    bool const category = lacked && missing.category;
    WorldLogFormat::Alternatives alternatives{{"reagents", static_cast<float>(reagents)},
                                              {"made", static_cast<float>(visit.made)},
                                              {category ? "category"
                                               : lacked ? "missing"
                                               : perk   ? "perk"
                                                        : "source",
                                               static_cast<float>(category ? missing.category
                                                                  : lacked ? missing.item
                                                                  : perk   ? 1u
                                                                           : visit.source)}};
    if (enchant)
        alternatives.Add({"enchant", static_cast<float>(enchant)});
    if (product)
        alternatives.Add({"product", static_cast<float>(product)});
    // The origin, last: a scroll's recipe (an enchant with a product) has no room left for it
    alternatives.Add({visit.guildOrder ? "order" : town ? "town" : "queue", static_cast<float>(bought)});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession,
                       Professions::ChoiceWord(visit.made ? Choice::Craft : Choice::Skip),
                       Professions::ReasonWord(reason), static_cast<float>(products), alternatives,
                       Recipes::CastSpell(visit.spell));
}

uint32 StepBoundMs(uint32 spell)
{
    uint32 castMs = 0;
    if (SpellInfo const* info = sSpellMgr->GetSpellInfo(spell))
        if (info->CastTimeEntry && info->CastTimeEntry->CastTime > 0)
            castMs = static_cast<uint32>(info->CastTimeEntry->CastTime);
    return std::max(sPlayerbotAIConfig.Professions.VisitStepSeconds * IN_MILLISECONDS, castMs);
}

// The next cast checked with the craft rules: its end, or nothing with the item target (null for a recipe) and the
// bag counts its result is read against
std::optional<VisitEnd> CheckCast(Player* bot, CraftVisitData& visit, Item*& target)
{
    target = nullptr;
    // KD4b: a rune is no recipe: no reagent, no skill; it goes on the first weapon that lacks it
    if (RuneRules::IsRune(visit.spell))
    {
        for (EnchantPieces::DueRune const& due : EnchantPieces::DueRunes(bot))
            if (due.spell == visit.spell)
            {
                visit.runeSlot = due.slot;
                target = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, due.slot);
                return std::nullopt;
            }
        return VisitEnd::Done;
    }
    std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex();
    if (!index)
        return VisitEnd::Done;
    if (ProcessSpell const* process = ProcessOfSpell(visit.spell))
    {
        uint32 const consumed = ConsumedBy(bot, *index, process->kind, sObjectMgr->GetItemTemplate(visit.source));
        if (!consumed)
            return VisitEnd::Done;  // no longer processable by the bot
        target = StackOf(bot, visit.source, consumed);
        if (!target)
            return VisitEnd::NoMaterials;
        if (!WorldTravel::FreeGeneralSlots(bot))
            return VisitEnd::BagsFull;
        visit.productBefore = 0;
        visit.sourceBefore = bot->GetItemCount(visit.source, false);
    }
    else
    {
        Recipes::Recipe const* recipe = RecipeOf(*index, visit.spell);
        if (!recipe)
            return VisitEnd::Done;
        CraftRules::RecipeView view = ViewOf(*recipe);
        view.cooling = Cooling(bot, *recipe);
        if (std::optional<VisitEnd> const end = EndOfVerdict(CraftRules::Check(view, BagsOf(bot, view, true))))
            return end;
        // WPC34: an enchant goes on a worn piece of the bot's own; with none that takes it nothing is cast
        if (recipe->effect == Recipes::Effect::Enchant)
        {
            target = EnchantTarget(bot, visit.spell);
            if (!target)
                return VisitEnd::Done;
            LOG_DEBUG("playerbots",
                      "[Professions] {} craft visit enchants its worn item {} (slot {}): enchant {} over {}",
                      bot->GetName(), target->GetEntry(), static_cast<uint32>(target->GetSlot()),
                      PermanentEnchantOf(visit.spell),
                      target->GetEnchantmentId(EnchantmentSlot(EnchantPieces::EnchantSlotOf(visit.spell))));
        }
        // WPC35b: a scroll's recipe casts its enchant on a vellum stack of the bot's own (the core refuses another's
        // and destroys one of the stack as it creates the scroll); the craft rules above counted the vellum as a
        // reagent and the room for the scroll with it gone
        else if (recipe->vellum)
        {
            target = SmallestStackOf(bot, recipe->vellum);
            if (!target)
                return VisitEnd::NoMaterials;
        }
        visit.productBefore = recipe->product ? bot->GetItemCount(recipe->product, false) : 0;
        visit.sourceBefore = recipe->reagents.empty() ? 0 : bot->GetItemCount(recipe->reagents.front().item, false);
    }
    return std::nullopt;
}

// A player stops, gets off the mount and out of a travel form before a craft: the core refuses a cast while mounted
// (WR8 run 1: SPELL_FAILED_NOT_MOUNTED) and PlayerbotAI::CastSpell one with a cast time while moving (the walk into the
// station's range). The mount policy keeps a visiting bot on foot (CheckMountStateAction::AskMountPolicy; run 2: the
// mount action remounted it after each dismount), so one update settles it. False while the bot still settles
bool SettledForCast(PlayerbotAI* botAI, Player* bot)
{
    if (NewRpgHelpers::RealShapeshift(bot))
        botAI->RemoveShapeshift();
    if (!bot->IsMounted() && !bot->isMoving())
        return true;
    // The one dismount request (it stops the bot too); Plain until MountRules::How has a craft word
    CheckMountStateAction::Dismount(bot, MountRules::How::Plain);
    return false;
}

// In reach: the next cast checked and started (its result awaited), or the bot still settles; or an end
VisitTurn StartCast(PlayerbotAI* botAI, Player* bot, CraftVisitData& visit)
{
    Item* target = nullptr;
    if (std::optional<VisitEnd> const end = CheckCast(bot, visit, target))
        return VisitTurn{VisitNext::End, *end};
    if (!SettledForCast(botAI, bot))
    {
        // The settle runs on the cast's clock (castBoundMs 0: none runs) for one step at most; then the cast goes
        // ahead and the core's result names what kept the bot
        uint32 const nowMs = getMSTime();
        if (!visit.castBoundMs)
        {
            visit.castMs = nowMs;
            visit.castBoundMs = sPlayerbotAIConfig.Professions.VisitStepSeconds * IN_MILLISECONDS;
        }
        if (getMSTimeDiff(visit.castMs, nowMs) < visit.castBoundMs)
            return VisitTurn{VisitNext::Pending};
        LOG_INFO("playerbots",
                 "[Professions] {} craft visit settle bound: mounted {}, moving {}, spline done {}, motion {}",
                 bot->GetName(), bot->IsMounted(), bot->isMoving(), bot->movespline->Finalized(),
                 static_cast<uint32>(bot->GetMotionMaster()->GetCurrentMovementGeneratorType()));
    }

    // The real spell, as a player casts it; a nocast test bot starts none (TestConstraints::CastsOnItsOwn). An own
    // fire is lit first (WR15), once the recipe's own checks pass; a scroll's recipe casts its enchant spell (WPC35b)
    uint32 const spell = visit.fire ? visit.fire : Recipes::CastSpell(visit.spell);
    if (!botAI->CastSpell(spell, bot, visit.fire ? nullptr : target))
    {
        ++visit.refused;
        visit.lastResult = botAI->LastPrepareResult();
        return VisitTurn{VisitNext::End, visit.fire ? VisitEnd::NoStation : EndOfCastResult(visit.lastResult)};
    }
    visit.castMs = getMSTime();
    visit.castBoundMs = StepBoundMs(spell);
    return VisitTurn{VisitNext::Await};
}

// The fire the bot's own spell summoned: no owner list holds it. Basic Campfire's effect is SPELL_EFFECT_TRANS_DOOR
// (Spell.dbc, WR15 run 5), whose object Spell::EffectTransmitted puts at the effect's radius before the caster and adds
// to no list (only fishing, ritual and duel objects); a wild summon joins none either. So it is the nearest object of
// the spell's summon entry within that radius and a step
GameObject const* OwnFire(Player* bot, uint32 spell)
{
    if (GameObject const* owned = bot->GetGameObject(spell))
        return owned;
    SpellInfo const* info = sSpellMgr->GetSpellInfo(spell);
    if (!info)
        return nullptr;
    for (SpellEffectInfo const& effect : info->Effects)
        if ((effect.Effect == SPELL_EFFECT_TRANS_DOOR || effect.Effect == SPELL_EFFECT_SUMMON_OBJECT_WILD) &&
            effect.MiscValue > 0)
            if (GameObject const* placed = bot->FindNearestGameObject(static_cast<uint32>(effect.MiscValue),
                                                                      effect.CalcRadius(bot) + INTERACTION_DISTANCE))
                return placed;
    return nullptr;
}

// The own fire's cast (WR15): lit once the bot owns the fire it summons (a CraftVisit fire row: the spell, the
// fire's gameobject entry), then the recipe's casts; none by the cast's bound ends the visit no_station
VisitTurn AwaitFire(Player* bot, CraftVisitData& visit)
{
    if (GameObject const* lit = OwnFire(bot, visit.fire))
    {
        EventLog::Emit(bot, EventLog::EventType::CraftVisit, "fire", visit.fire, lit->GetEntry());
        LOG_DEBUG("playerbots", "[Professions] {} craft visit lit its own fire: spell {}, object {}", bot->GetName(),
                  visit.fire, lit->GetEntry());
        visit.fire = 0;
        visit.castBoundMs = 0;
        return VisitTurn{VisitNext::Continue};
    }
    if (getMSTimeDiff(visit.castMs, getMSTime()) >= visit.castBoundMs)
    {
        ++visit.refused;
        return VisitTurn{VisitNext::End, VisitEnd::NoStation};
    }
    return VisitTurn{VisitNext::Pending};
}

// The awaited cast's result from the bags: made (the product came, or the reagent or the processed item went; a rune:
// the weapon wears it) or not; nullopt while it waits
std::optional<bool> CastResult(Player* bot, CraftVisitData const& visit)
{
    if (bot->IsNonMeleeSpellCast(false))
        return std::nullopt;
    if (RuneRules::IsRune(visit.spell))
    {
        Item const* weapon = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, visit.runeSlot);
        return weapon && weapon->GetEnchantmentId(PERM_ENCHANTMENT_SLOT) == PermanentEnchantOf(visit.spell);
    }
    if (visit.source)
        return bot->GetItemCount(visit.source, false) < visit.sourceBefore;
    std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex();
    Recipes::Recipe const* recipe = index ? RecipeOf(*index, visit.spell) : nullptr;
    if (!recipe)
        return false;
    if (recipe->product)
        return bot->GetItemCount(recipe->product, false) > visit.productBefore;
    return !recipe->reagents.empty() && bot->GetItemCount(recipe->reagents.front().item, false) < visit.sourceBefore;
}

uint32 LimitSeconds() { return sPlayerbotAIConfig.Professions.CraftVisitDeadlineSeconds; }

// Once per visit: a grid search for the indexed station's template near its spawn
ObjectGuid FindStation(Player* bot, VisitState const& visit)
{
    GameObject const* found = bot->FindNearestGameObject(visit.entry, STATION_SEARCH_YARDS, true);
    return found ? found->GetGUID() : ObjectGuid::Empty;
}

// The core's own test (Spell::CheckSpellFocus): spawned, and the caster within the object's own range
WorldObject const* ResolveStation(Player* bot, ObjectGuid station)
{
    GameObject const* found = bot->GetMap()->GetGameObject(station);
    return found && found->isSpawned() ? found : nullptr;
}

bool StationInReach(Player* bot, WorldObject const& station, float& range)
{
    float const focus = static_cast<float>(static_cast<GameObject const&>(station).GetGOInfo()->spellFocus.dist);
    // The distance the core's test allows, both sizes added: what the approach may stop short of
    range = focus + bot->GetObjectSize() + station.GetObjectSize();
    return station.IsWithinDistInMap(bot, focus);
}

// The last yards into the station's range (WT68): a little inside it, at least MIN_APPROACH_YARDS (a station of range
// 0 is approached to that)
float StationApproach(float range) { return std::max(range - RANGE_MARGIN_YARDS, MIN_APPROACH_YARDS); }

// The awaited cast's result: a made one leads to the next cast; one ended without its product ends the visit with
// the cause the rules name now, or done (never cast again blind); one still current past its bound times it out
VisitTurn AwaitCast(PlayerbotAI* botAI, Player* bot)
{
    CraftVisitData& visit = botAI->bankMail.craftData;
    if (visit.fire)
        return AwaitFire(bot, visit);
    std::optional<bool> const made = CastResult(bot, visit);
    if (!made)
    {
        if (getMSTimeDiff(visit.castMs, getMSTime()) >= visit.castBoundMs)
            return VisitTurn{VisitNext::End, VisitEnd::Timeout};
        return VisitTurn{VisitNext::Pending};
    }
    visit.castBoundMs = 0;
    if (!*made)
    {
        ++visit.refused;
        Item* target = nullptr;
        return VisitTurn{VisitNext::End, CheckCast(bot, visit, target).value_or(VisitEnd::Done)};
    }
    ++visit.made;
    return VisitTurn{VisitNext::Continue};
}

VisitTurn CastNext(PlayerbotAI* botAI, Player* bot)
{
    CraftVisitData& visit = botAI->bankMail.craftData;
    if (visit.made >= visit.wanted)
        return VisitTurn{VisitNext::End, VisitEnd::Done};
    return StartCast(botAI, bot, visit);
}

bool WriteCraftEnd(PlayerbotAI* botAI, Player* bot, VisitState const& state, VisitEnd end)
{
    CraftVisitData& visit = botAI->bankMail.craftData;
    char const* how = VisitEndWord(VisitKind::Craft, end);
    // The visit's own cast does not outlive it (death, a teleport and a logout cancel it in the core already)
    if (state.phase == VisitPhase::Await && bot->IsNonMeleeSpellCast(false))
        bot->InterruptNonMeleeSpells(false);
    // Bag read: the bot's own map thread inside its AI update, or the world thread between the map updates
    uint32 const freeAfter = WorldTravel::FreeGeneralSlots(bot);
    if (WorldLog::Active())
        WriteCraftRow(botAI, bot, visit, end);
    bool const rune = RuneRules::IsRune(visit.spell);
    if (visit.made > 0 && !rune && !visit.guildOrder && !ProcessOfSpell(visit.spell))
        Planner::RememberMade(botAI, bot, visit.spell, visit.forSale ? visit.copperEach : 0);
    // Planner PN9: nothing made for the station's or the core's own answer: the queue skips the craft until the bot's
    // state differs from this one (an interruption leaves no record: its craft is offered again)
    if (visit.spell && CraftRules::LeavesRecord(end, visit.made))
    {
        std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex();
        Recipes::Recipe const* recipe = index && !visit.source ? RecipeOf(*index, visit.spell) : nullptr;
        CraftRules::FailedCraft attempt = CraftStateOf(bot, visit.spell, visit.source, recipe);
        attempt.bagsFull = end == VisitEnd::BagsFull;
        CraftRules::Remember(botAI->bankMail.failedCrafts, std::move(attempt));
    }
    // KD4b: the trip got what it went for once no weapon waits for a rune (one refused for good waits for none)
    if (rune && visit.made > 0 && RunesToCast(botAI, bot).empty())
        Planner::NoteOwnStopDone(botAI);
    // Economy EC61: the town run's own visit ends it
    TownRun& run = botAI->bankMail.townRun;
    if (run.open && !visit.source && run.recipe == visit.spell)
    {
        run.open = false;
        if (visit.made > 0 || CraftRules::LeavesRecord(end, visit.made))
            WorldTravel::NoteRunEnd(botAI->bankMail.triedRun, run.planned, visit.made > 0, end == VisitEnd::BagsFull,
                                    run.cut);
    }
    EventLog::Emit(bot, EventLog::EventType::CraftVisit, how,
                   WorldLogFormat::PackVisitCounts(visit.made, visit.refused), freeAfter);
    LOG_DEBUG("playerbots",
              "[Professions] {} craft visit {}: spell {}{} source {}, {} of {} made, {} refused, cast result "
              "{}, {} free, {} s",
              bot->GetName(), how, Recipes::CastSpell(visit.spell),
              Recipes::IsScrollKey(visit.spell) ? " (scroll)" : "", visit.source, visit.made, visit.wanted,
              visit.refused, visit.lastResult, freeAfter,
              getMSTimeDiff(state.startedMs, getMSTime()) / IN_MILLISECONDS);

    // A made upgrade is put on now (the one way to use an item); what it replaces stays for the vendor errand. Not a
    // guildmate's
    bool const made = visit.made > 0 && !visit.guildOrder;
    visit = CraftVisitData{};
    return made;
}

constexpr VisitKindRow CRAFT_VISIT{.startWord = "craft",
                                   .searchYards = STATION_SEARCH_YARDS,
                                   .missing = VisitEnd::NoStation,
                                   .limitSeconds = &LimitSeconds,
                                   .find = &FindStation,
                                   .resolve = &ResolveStation,
                                   .reach = &StationInReach,
                                   .approach = &StationApproach,
                                   .awaited = &AwaitCast,
                                   .act = &CastNext,
                                   .end = &WriteCraftEnd};
}  // namespace

CraftRules::OwnFire OwnFireOf(Player* bot, uint32 focus)
{
    using CraftRules::OwnFire;
    uint32 const spell = CraftRules::OwnStationSpell(focus);
    SpellInfo const* info = spell && bot->HasSpell(spell) ? sSpellMgr->GetSpellInfo(spell) : nullptr;
    if (!info)
        return OwnFire::None;
    // The cast's own item tests (Spell::CheckItems): the reagents unless the bot casts without them, then the tools
    // (Basic Campfire: Simple Wood and Flint and Tinder, WR15 run 4: no tool, LastPrepareResult -1)
    if (!bot->CanNoReagentCast(info))
        for (uint32 i = 0; i < MAX_SPELL_REAGENTS; ++i)
            if (info->Reagent[i] > 0 &&
                !bot->HasItemCount(static_cast<uint32>(info->Reagent[i]), info->ReagentCount[i]))
                return OwnFire::None;
    for (uint32 const tool : info->Totem)
        if (tool && !bot->HasItemCount(tool))
            return OwnFire::None;
    for (uint32 const category : info->TotemCategory)
        if (category && !bot->HasItemTotemCategory(category))
            return OwnFire::None;
    return bot->GetSpellHistory()->HasCooldown(info) ? OwnFire::Cooling : OwnFire::Ready;
}

bool Cooling(Player* bot, Recipes::Recipe const& recipe)
{
    SpellInfo const* info =
        Recipes::Waits(recipe) ? sSpellMgr->GetSpellInfo(Recipes::CastSpell(recipe.spell)) : nullptr;
    return info && bot->GetSpellHistory()->HasCooldown(info);
}

bool FireBurnsNear(Player* bot, uint32 focus)
{
    // The core's own check (Spell::CheckCast), so a fire found here serves the cast
    GameObject* fire = nullptr;
    Acore::GameObjectFocusCheck check(bot, focus);
    Acore::GameObjectSearcher<Acore::GameObjectFocusCheck> searcher(bot, fire, check);
    Cell::VisitObjects(bot, searcher, STATION_SEARCH_YARDS);
    return fire != nullptr;
}

std::optional<StationSpot> FindStationSpot(Player* bot, uint32 focus, char const*& refusal)
{
    refusal = nullptr;
    std::shared_ptr<Planner::PlannerIndexes const> const indexes =
        Planner::IndexesReady() ? Planner::Indexes() : nullptr;
    if (!bot || !indexes)
    {
        refusal = "the planner's indexes are not ready";
        return std::nullopt;
    }
    std::vector<Planner::Nearby> const nearest = indexes->StationNearest(focus, bot->GetMapId(), bot->GetPositionX(),
                                                                         bot->GetPositionY(), bot->GetPositionZ(), 1);
    if (nearest.empty())
    {
        refusal = "no_spot (no station of the focus on the map)";
        return std::nullopt;
    }
    Planner::Service const& service = indexes->services[nearest.front().index];
    return StationSpot{service.mapId, service.x, service.y, service.z, service.entry, nearest.front().distance};
}

VisitKindRow const& CraftVisitRow() { return CRAFT_VISIT; }

bool BeginCraftVisit(PlayerbotAI* botAI, CraftOrder const& order, StationSpot const* spot)
{
    if (!order.spell || (order.focus && !spot && !order.fire && !order.burning) ||
        !BeginVisit(botAI, VisitKind::Craft, spot))
        return false;

    CraftVisitData& visit = botAI->bankMail.craftData;
    visit = CraftVisitData{};
    visit.spell = order.spell;
    visit.source = order.source;
    visit.wanted = std::max<uint32>(order.casts, 1);
    visit.fire = spot ? 0 : order.fire;
    // The mark for sale and its cost are set here, not read from the path at the visit's end (EC40b): a plan in between
    // or an input bought since may have changed the path
    visit.guildOrder = order.guildOrder;
    visit.copperEach = order.saleCopperEach || order.source || order.guildOrder
                           ? order.saleCopperEach
                           : Planner::PathSaleCopperEach(botAI, order.spell);
    visit.forSale = visit.copperEach > 0;
    return true;
}

std::string CraftVisitCounters() { return VisitCounters(VisitKind::Craft); }

std::optional<CraftOrder> RecipeOrder(Player* bot, uint32 spell, uint32 casts, char const*& refusal)
{
    refusal = nullptr;
    std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex();
    if (!bot || !index)
    {
        refusal = "the recipe index is not ready";
        return std::nullopt;
    }
    Recipes::Recipe const* recipe = RecipeOf(*index, spell);
    if (!recipe)
    {
        refusal = "the spell is no recipe of the recipe index";
        return std::nullopt;
    }
    if (!bot->HasSpell(Recipes::CastSpell(spell)))
    {
        refusal = "no recipe known (the bot has not learned the spell)";
        return std::nullopt;
    }
    if (!casts)
    {
        CraftRules::RecipeView const view = ViewOf(*recipe);
        casts = CraftRules::CastsAllowed(view, BagsOf(bot, view, true));
    }
    return CraftOrder{spell, 0, recipe->focus, std::max<uint32>(casts, 1)};
}

uint32 ProcessSpellOf(std::string_view word)
{
    for (ProcessSpell const& process : PROCESS_SPELLS)
        if (word == process.word)
            return process.spell;
    return 0;
}

uint32 ProcessableItem(Player* bot, uint32 spell, uint32 entry, uint32& casts)
{
    casts = 0;
    ProcessSpell const* process = ProcessOfSpell(spell);
    std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex();
    if (!bot || !process || !index)
        return 0;
    uint32 found = 0;
    uint32 consumed = 0;
    ForEachBagItem(bot,
                   [&](Item* item)
                   {
                       if (entry && item->GetEntry() != entry)
                           return true;
                       uint32 const takes = ConsumedBy(bot, *index, process->kind, item->GetTemplate());
                       if (!takes || item->GetCount() < takes)
                           return true;
                       found = item->GetEntry();
                       consumed = takes;
                       return false;
                   });
    if (found)
        casts = Guilds::OwnInBags(bot, found) / consumed;  // not what it holds for a guild order
    return casts ? found : 0;
}
}  // namespace BankMail
