/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "SkillPathLive.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

#include "AuctionIndex.h"
#include "AuctionReference.h"
#include "AuctionRules.h"
#include "AuctionSeller.h"
#include "AuctionVisit.h"
#include "BotProfessionMgr.h"
#include "Chat.h"
#include "DBCStores.h"
#include "EnchantPieces.h"
#include "GameTime.h"
#include "GatherLive.h"
#include "GearWorthInput.h"
#include "GlyphReader.h"
#include "GoalInterface.h"
#include "ItemDemand.h"
#include "ItemUsageValue.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "PlannerBotState.h"
#include "PlannerFishing.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerRecipes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ProfessionConfig.h"
#include "QuestFailRecord.h"
#include "QuestIndex.h"
#include "SkillPathBridge.h"
#include "SkillPathUpgrades.h"
#include "StringFormat.h"
#include "TestConstraints.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldSession.h"

namespace Planner
{
namespace
{
constexpr std::uint8_t TEAM_ALLIANCE_SNAPSHOT = 0;  // Snapshot::team

std::vector<SkillPathBridge::ZoneBracket> BracketsOf(PlannerIndexes const* indexes, std::uint8_t team)
{
    std::vector<SkillPathBridge::ZoneBracket> zones;
    if (!indexes)
        return zones;
    zones.reserve(indexes->zones.size());
    for (ZoneRecord const& zone : indexes->zones)
    {
        bool const alliance = team == TEAM_ALLIANCE_SNAPSHOT;
        bool const open = zone.side == ZoneSide::Contested || zone.side == ZoneSide::Sanctuary ||
                          (zone.side == ZoneSide::Alliance) == alliance;
        zones.push_back({zone.zoneId, zone.low, zone.high, zone.mapId, open});
    }
    return zones;
}

// The totem categories the held tools cover: the core's test without its skill check (Player::
// IsTotemCategoryCompatiableWith). Item templates and the store are static data, read only
std::vector<std::uint32_t> CategoriesOf(std::vector<std::uint32_t> const& tools)
{
    std::vector<std::uint32_t> categories;
    for (std::uint32_t const tool : tools)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(tool);
        TotemCategoryEntry const* held =
            proto && proto->TotemCategory ? sTotemCategoryStore.LookupEntry(proto->TotemCategory) : nullptr;
        if (!held)
            continue;
        for (std::uint32_t id = 0; id < sTotemCategoryStore.GetNumRows(); ++id)
            if (TotemCategoryEntry const* entry = sTotemCategoryStore.LookupEntry(id))
                if (entry->categoryType == held->categoryType &&
                    (held->categoryMask & entry->categoryMask) == entry->categoryMask)
                    categories.push_back(id);
    }
    std::sort(categories.begin(), categories.end());
    categories.erase(std::unique(categories.begin(), categories.end()), categories.end());
    return categories;
}

// What one unit fetches at a vendor: the item template's sell price (static data)
double SellCopper(std::uint32_t item)
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
    return proto ? static_cast<double>(proto->SellPrice) : 0.0;
}

// The tools the recipes ask for, at the item templates' prices (static data, built once)
std::vector<SkillPath::ToolSource> const& ToolSources()
{
    static std::vector<SkillPath::ToolSource> const sources = SkillPathBridge::ToolSourcesOf(
        [](std::uint32_t item)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
            return proto ? static_cast<std::uint32_t>(std::max<int32>(proto->BuyPrice, 0)) : 0u;
        });
    return sources;
}

// The decision row's reason for a profession taken: the largest part of what its stretch brings
Professions::Reason BringsReason(SkillPath::Brings const& brings)
{
    Professions::Reason reason = Professions::Reason::UseSoon;
    double best = brings.useSoon;
    for (auto const& [part, value] :
         {std::pair{Professions::Reason::HeldRecipe, brings.recipesHeld},
          std::pair{Professions::Reason::Access, brings.access}, std::pair{Professions::Reason::Income, brings.income}})
        if (value > best)
        {
            best = value;
            reason = part;
        }
    return reason;
}

std::string SkillName(std::uint16_t skill)
{
    std::string_view const name = ProfessionRules::Name(static_cast<ProfessionRules::Skill>(skill));
    return name.empty() ? std::to_string(skill) : std::string(name);
}

char const* StepWord(SkillPath::StepKind kind)
{
    switch (kind)
    {
        case SkillPath::StepKind::Learn:
            return "learn";
        case SkillPath::StepKind::Rank:
            return "rank";
        case SkillPath::StepKind::Gather:
            return "gather";
        case SkillPath::StepKind::Skin:
            return "skin";
        case SkillPath::StepKind::Fish:
            return "fish";
        case SkillPath::StepKind::Tool:
            return "tool";
        default:
            return "craft";
    }
}

std::string StretchText(SkillPath::Stretch const& stretch)
{
    return Acore::StringFormat(
        "{} {}->{} ({} {}): worth {:.1f} = brings {:.1f} (use {:.1f}, recipes {:.1f}, access {:.1f}, income {:.1f}) "
        "- costs {:.1f} (materials {:.1f}, time {:.1f}, fees {:.1f}); {:.0f} c, {:.1f} min, {:.2f}/min, {}{}",
        SkillName(stretch.skill), stretch.from, stretch.to, SkillPath::MilestoneWord(stretch.milestone),
        stretch.milestoneId, stretch.netWorth, stretch.brings.Total(), stretch.brings.useSoon,
        stretch.brings.recipesHeld, stretch.brings.access, stretch.brings.income, stretch.cost.Total(),
        stretch.cost.materials, stretch.cost.time, stretch.cost.fees, stretch.copper, stretch.minutes,
        stretch.perMinute, SkillPath::ReasonWord(stretch.reason),
        stretch.blockedAt ? Acore::StringFormat(" at {}", stretch.blockedAt) : std::string());
}

std::string SecondText(SkillPath::SecondChoice const& second)
{
    if (!second.craft)
        return "not due";
    return Acore::StringFormat(
        "{} for {} (craft {} worth {:.1f}, second gatherer {} worth {:.1f}, {} c above the "
        "reserve)",
        second.take ? "learn " + SkillName(second.take) : std::string("wait"), SkillPath::ReasonWord(second.reason),
        SkillName(second.craft), second.craftWorth, second.gatherer ? SkillName(second.gatherer) : std::string("none"),
        second.gathererWorth, second.money);
}

constexpr std::size_t PATH_STEPS_SHOWN = 8;  // the chosen stretch's first steps the command prints

uint64 MicrosSince(std::chrono::steady_clock::time_point started)
{
    return static_cast<uint64>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count());
}

void RecordMicros(char const* name, uint64 micros)
{
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, name))
        row->Record(micros);
}

using GreenPriceMap = std::unordered_map<std::uint32_t, std::uint32_t>;

// Profession coverage WPC18: per disenchant group, the lowest typical unit price of a green of the group that the
// snapshot prices (an uncommon weapon or armour piece a player may trade: not bound on pickup), the bought green's
// price in the material rules (Market::View::greens). One pass over the snapshot's items per published snapshot,
// shared by every path computed on it; any thread (the item templates are read only)
std::shared_ptr<GreenPriceMap const> GreenPrices(std::shared_ptr<AuctionIndex::Snapshot const> const& snapshot)
{
    static std::mutex lock;
    static std::weak_ptr<AuctionIndex::Snapshot const> cachedFor;
    static std::shared_ptr<GreenPriceMap const> cached;
    if (!snapshot)
        return nullptr;
    std::lock_guard<std::mutex> guard(lock);
    if (cached && cachedFor.lock() == snapshot)
        return cached;
    auto prices = std::make_shared<GreenPriceMap>();
    for (auto const& [item, entry] : snapshot->items)
    {
        if (!entry.typical.unitPrice)
            continue;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
        if (!proto || proto->Quality != ITEM_QUALITY_UNCOMMON || !proto->DisenchantID ||
            (proto->Class != ITEM_CLASS_WEAPON && proto->Class != ITEM_CLASS_ARMOR) ||
            proto->Bonding == BIND_WHEN_PICKED_UP)
            continue;
        auto const [at, added] = prices->try_emplace(proto->DisenchantID, entry.typical.unitPrice);
        if (!added)
            at->second = std::min(at->second, entry.typical.unitPrice);
    }
    cachedFor = snapshot;
    cached = std::move(prices);
    return cached;
}
}  // namespace

std::vector<std::uint32_t> PlayedZonesOf(PlannerIndexes const* indexes, std::uint8_t team, std::uint32_t level)
{
    return SkillPathBridge::PlayedZones(BracketsOf(indexes, team), level);
}

Market::View MarketView()
{
    AuctionRules::Fees const fees = AuctionReference::HouseFees(AuctionRules::HOUSE_NEUTRAL);
    return {AuctionIndex::Current(), fees, AuctionRules::AtClock(sPlayerbotAIConfig.Auction, fees),
            [](std::uint32_t item)
            {
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
                return proto ? proto->GetMaxStackSize() : 1u;
            },
            // never listed (AuctionRules::NeverListed, MayBeStock's negation: white gear, a poor or bound-on-pickup
            // good, one no vendor pays for that the table does not value), so a first lot is never counted for what no
            // bot posts (WPC35b, EC26)
            [reference = AuctionReference::Current()](std::uint32_t item)
            {
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
                return proto &&
                       AuctionRules::NeverListed(proto->Class, proto->Quality, proto->InventoryType, proto->SellPrice,
                                                 proto->Bonding, reference && reference->Values(item));
            }};
}

std::uint32_t MarketProceeds(Market::View const& market, std::uint32_t item)
{
    if (market.Empty())
        return 0;
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
    return static_cast<std::uint32_t>(market.ProceedsOf(item, proto ? proto->SellPrice : 0u));
}

PathData PathDataNow()
{
    PathData data;
    // asked first: the recipe index read after it is then the one with the drop rows and without the dungeon quests
    if (DropRowsReady())
        data.quests = Quests();
    if (RecipeIndexReady())
        data.recipes = CurrentRecipeIndex();
    if (IndexesReady())
        data.indexes = Indexes();
    data.gatherRates = GatherRatesNow();
    return data;
}

// WPC29 (the references' world, SkillPathBridge::FillReferences): a product's level, the level it is worn or used
// from, else its item level; the item store is read only after the server's start, as the path's prices read it
static std::uint32_t ProductLevel(std::uint32_t item)
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
    return proto ? (proto->RequiredLevel ? proto->RequiredLevel : proto->ItemLevel) : 0;
}

// Whether an item is worn or used from a level: a crafter's reference reads the other products only when its window
// has no such one (SessionRules::CraftReference)
static bool RequiresLevel(std::uint32_t item)
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
    return proto && proto->RequiredLevel;
}

// The weigher's tables of the published recipe index (logic cost LG21), built by the first job that sees an index and
// kept for it: a republished index (the drop rows) has another pointer and gets its own. They are immutable, so every
// worker reads the same object; a job in flight keeps the one it took. ProductLevel reads the item store, as above
static std::shared_ptr<SkillPath::Tables const> TablesFor(std::shared_ptr<Recipes::RecipeIndex const> const& index)
{
    static std::mutex lock;
    static std::shared_ptr<Recipes::RecipeIndex const> builtFor;
    static std::shared_ptr<SkillPath::Tables const> built;
    std::lock_guard<std::mutex> const guard(lock);
    if (builtFor != index || !built)
    {
        built = SkillPathBridge::BuildTables(*index, ProductLevel, RequiresLevel);
        builtFor = index;
    }
    return built;
}

namespace
{
// Item use WI22e (WI.16, PLAN 3.18.5): each worn piece's best perk the bot knows, by the scroll chain's worth (the
// gain over the present enchant times the hours the piece is worn, or a share of the spendable gold where that is more,
// ScrollReader::TargetOf; an added socket's by the best gem's gain), as a use of its own craft; none where the piece
// holds an enchant as good, so a perk cast drops its want. The perks are the known enchant recipes, over a hundred for
// an enchanter at 450: one read of the worn gear each (TargetOf: a CalculateEnchant per fitting piece), unmeasured (a
// PerfMonitor row would show it). A bot under the test constraint `nouse` upgrades nothing of its own, so it wants no
// perk either (a seller's one scroll's reagents stay for the sale, wpc-scroll)
void PerkUsesOf(PlayerbotAI* botAI, std::vector<std::uint32_t> const& perks, std::vector<SkillPath::UseWant>& uses)
{
    if (perks.empty() || !TestConstraints::UsesItemsOnItsOwn(botAI->testConstraints))
        return;
    EnchantPieces::ScrollReader const reader(botAI);
    std::uint32_t const level = botAI->GetBot()->GetLevel();
    std::map<ObjectGuid::LowType, SkillPath::UseWant> best;  // by the piece's guid: the order of the uses is fixed
    for (std::uint32_t const spell : perks)
    {
        EnchantPieces::ScrollReader::Target const target = reader.TargetOf(spell);
        if (!target.piece || !target.worth)
            continue;
        SkillPath::UseWant const want{0, spell, static_cast<float>(target.worth), level};
        auto const [at, fresh] = best.try_emplace(target.piece->GetGUID().GetCounter(), want);
        if (!fresh && want.worthCopperEach > at->second.worthCopperEach)
            at->second = want;
    }
    for (auto const& [piece, want] : best)
        uses.push_back(want);
}

// Professions WR12: the products of the bot's professions it would wear as upgrades are uses for the path, each worth
// what the same piece is worth to it at the auction (economy EC55a: GearWorth::Worth). Which ones are asked:
// SkillPathUpgrades.h; one behind an open specialisation as if the bot had it
std::vector<SkillPath::UseWant> UpgradeUsesOf(PlayerbotAI* botAI)
{
    std::vector<SkillPath::UseWant> uses;
    if (!botAI->KeepsPossessions() || !RecipeIndexReady())
        return uses;
    std::shared_ptr<Recipes::RecipeIndex const> const index = CurrentRecipeIndex();
    if (!index)
        return uses;

    Player* bot = botAI->GetBot();
    std::uint32_t const level = bot->GetLevel();
    std::vector<std::uint32_t> perks;
    // item use WI22e (WI.16): an enchant the bot knows, cast on its own gear (a scroll's key makes an item)
    for (Recipes::Recipe const& recipe : index->Recipes())
        if (recipe.effect == Recipes::Effect::Enchant && !Recipes::IsScrollKey(recipe.spell) && !recipe.product &&
            bot->HasSpell(recipe.spell))
            perks.push_back(recipe.spell);
    SkillPath::UpgradeBot const crafter{
        level, [bot](std::uint16_t skill) { return static_cast<std::uint32_t>(bot->GetPureSkillValue(skill)); },
        [bot](std::uint32_t spell) { return bot->HasSpell(spell); }, [&index, level](std::uint16_t skill)
        { return SkillPathBridge::CraftReferenceOf(*TablesFor(index), skill, level); },
        Materials::SideBit(bot->GetTeamId())};

    std::optional<GearWorth::InputReader> reader;  // set up at the first upgrade
    for (SkillPath::UpgradeCandidate const& candidate : SkillPath::UpgradeCandidates(*index, crafter))
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(candidate.item);
        if (!proto)
            continue;
        ItemUpgradeValue check(botAI);  // the upgrade check as it is, for an item the bot does not hold
        check.Qualify(std::to_string(candidate.item));
        check.asKnown = candidate.specialisation;
        ItemUsage const usage = check.Calculate();
        if (usage != ITEM_USAGE_EQUIP && usage != ITEM_USAGE_REPLACE)
            continue;
        if (!reader)
            reader.emplace(botAI);
        std::optional<GearWorth::LiveInput> const input = reader->Read(proto, 0);
        std::uint32_t const worth = input ? GearWorth::Worth(input->worth) : 0;
        if (worth)
            uses.push_back({candidate.item, 0, static_cast<float>(worth), proto->RequiredLevel, input->slots,
                            candidate.specialisation});
    }
    PerkUsesOf(botAI, perks, uses);
    return uses;
}

// The bot's own listings and unsold steps its crafts for sale read (AH11g): its seller memory copied under the lock on
// the bot's thread, so the goals job reads no shared state
SkillPath::OwnSales OwnSalesOf(Player const* bot)
{
    SkillPath::OwnSales own;
    own.drawId = AuctionSeller::DrawIdOf(bot);
    AuctionMemory::SellerMemory const memory = AuctionMemory::MemoryOf(bot->GetGUID().GetCounter());
    std::int64_t const now = static_cast<std::int64_t>(GameTime::GetGameTime().count());
    for (AuctionMemory::Listing const& listing : memory.listings)
        own.standing.push_back(listing.entry);
    for (AuctionMemory::ItemMemory const& item : memory.items)
        if (uint32 const steps = AuctionRules::StepsOf(item, now, own.drawId).all)
            own.unsold[item.entry] = steps;
    return own;
}
}  // namespace

SkillPath::PathInputs PathInputsOf(PlayerbotAI* botAI)
{
    SkillPath::PathInputs inputs;
    if (!botAI)
        return inputs;
    inputs.anyStretch = TestConstraints::TakesAnyPath(botAI->testConstraints);
    if (ItemUse::DemandAnswers(botAI))
        inputs.consumables = SkillPathBridge::ConsumablesOf(ItemUse::DemandOf(botAI));
    // Economy EC62c: a glyph the bot lacks is one unit of own use, so a scribe makes its own before any for sale
    for (GlyphRules::Want const& want : GlyphReader::WantsOf(botAI))
        inputs.consumables.push_back({want.item, 1, 0, static_cast<float>(want.worthCopper)});
    inputs.uses = UpgradeUsesOf(botAI);
    inputs.own = OwnSalesOf(botAI->GetBot());
    inputs.givenUpQuests =
        QuestFailRecord::GivenUpQuests(botAI->GetBot()->GetGUID().GetCounter(), ClassQuests::GIVE_UP_LIMIT);
    if (SkillPath::Path const* const kept = KeptPath(botAI))
        inputs.keptQuest = kept->quest.id;
    if (GoalApply::BotGoals const* const goals = botAI->planner.goals.get())
        inputs.noWayQuests = GoalApply::CraftNoWay(goals->craftTrips, getMSTime());
    return inputs;
}

SkillPath::Path const* KeptPath(PlayerbotAI* botAI)
{
    GoalApply::BotGoals const* goals = botAI ? botAI->planner.goals.get() : nullptr;
    return goals ? goals->path.get() : nullptr;
}

std::uint32_t SaleCraftUnits(SkillPath::Path const* path, std::uint32_t item, std::uint32_t except)
{
    if (!path)
        return 0;
    std::shared_ptr<Recipes::RecipeIndex const> index;
    uint32 units = 0;
    for (SkillPath::Craft const& craft : path->queue)
    {
        if (!craft.forSale || craft.source || craft.spell == except)
            continue;
        if (!index && !(index = CurrentRecipeIndex()))
            return 0;
        if (Recipes::Recipe const* const recipe = index->RecipeOf(craft.spell))
            for (Recipes::ItemCount const& reagent : recipe->reagents)
                if (reagent.item == item)
                    units += reagent.count * craft.casts;
    }
    return units;
}

std::uint32_t MaterialCopperEach(SkillPath::Path const* path, std::uint32_t item)
{
    // WPC35: the path counts a unit at the neutral exchange, a bought one at the bot's need factor, so a flush bot's
    // 40 copper vellum is 4 there; a made lot's cost (AH.17) is the copper the bot paid, its minutes where more
    if (SkillPath::Material const* material = path ? SkillPath::MaterialOf(*path, item) : nullptr)
        return std::max(material->copperEach, material->paidCopperEach);
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
    return proto ? proto->SellPrice : 0;
}

void RememberMade(PlayerbotAI* botAI, Player* bot, std::uint32_t spell, std::uint64_t saleCopperEach)
{
    std::shared_ptr<Recipes::RecipeIndex const> const index = CurrentRecipeIndex();
    Recipes::Recipe const* recipe = index ? index->RecipeOf(spell) : nullptr;
    if (!recipe || !recipe->product)
        return;
    uint64 copperEach = saleCopperEach;
    if (!saleCopperEach)
    {
        SkillPath::Path const* path = KeptPath(botAI);
        uint64 perCast = 0;
        for (Recipes::ItemCount const& reagent : recipe->reagents)
            perCast += uint64(reagent.count) * MaterialCopperEach(path, reagent.item);
        uint32 const products = std::max<uint32>(recipe->productCount, 1);
        copperEach = (perCast + products - 1) / products;
    }
    if (copperEach)
        AuctionMemory::Made(bot->GetGUID().GetCounter(), recipe->product, copperEach, saleCopperEach > 0);
}

std::uint64_t PathSaleCopperEach(PlayerbotAI* botAI, std::uint32_t spell)
{
    if (SkillPath::Path const* path = KeptPath(botAI))
        for (SkillPath::Craft const& queued : path->queue)
            if (queued.spell == spell && !queued.source)
                return queued.forSale ? queued.copperEach : 0;
    return 0;
}

namespace
{
// A weigher of one bot's sales alone: no recipes, nodes or bot state, which SaleProceeds does not read
struct SaleWeigher
{
    SaleWeigher(std::shared_ptr<Recipes::RecipeIndex const> recipes, SkillPath::OwnSales own)
        : index(std::move(recipes)),
          world{*index,
                {},
                SellCopper,
                {},
                {},
                {},
                MarketView(),
                {},
                std::move(own),
                {},
                {},
                SkillPath::ClimbWay::Shared,
                std::make_shared<SkillPath::Tables const>()},
          weigher(bot, world)
    {
    }

    std::shared_ptr<Recipes::RecipeIndex const> index;
    SkillPath::PathBot bot;
    SkillPath::PathWorld world;
    SkillPath::Weigher weigher;
};
}  // namespace

std::function<double(Recipes::Recipe const&, double)> SaleProceedsNow(Player* bot)
{
    std::shared_ptr<Recipes::RecipeIndex const> index = CurrentRecipeIndex();
    if (!index)
        return [](Recipes::Recipe const&, double) { return 0.0; };
    auto const sales = std::make_shared<SaleWeigher const>(std::move(index), OwnSalesOf(bot));
    return [sales](Recipes::Recipe const& recipe, double inputs)
    { return sales->weigher.SaleProceeds(recipe, inputs); };
}

// The fishing skill a zone's waters ask (skill_fishing_base_level), none where the zone has no pool spot
static std::function<std::optional<std::int32_t>(std::uint32_t)> FishSkillOf(std::shared_ptr<Fish::Index const> index)
{
    if (!index)
        return {};
    return [index = std::move(index)](std::uint32_t zone) -> std::optional<std::int32_t>
    {
        Fish::Water const* water = index->Find(zone);
        if (!water || water->spots.empty())
            return std::nullopt;
        return water->baseSkill;
    };
}

std::shared_ptr<SkillPath::Path const> NeedsWithPath(Snapshot const& snapshot, UpkeepIndex const& upkeep,
                                                     UpkeepNeeds::NeedRates const& rates,
                                                     SkillPath::PathInputs const& inputs, PathData const& data,
                                                     UpkeepNeeds::NeedList& needs)
{
    if (!data.recipes || !snapshot.person)
    {
        needs = UpkeepNeeds::ComputeNeeds(snapshot, upkeep, SkillPathBridge::WithoutPath(rates));
        return nullptr;
    }
    auto const started = std::chrono::steady_clock::now();
    // The creatures a skinner meets (WR20a), from the drop rows; read only for skinning: a skinner's stretches, or the
    // second gatherer a bot short of gold may take where the market buys skins (SkillPathBridge::MarketPays)
    Market::View market = MarketView();
    market.greens = GreenPrices(market.snapshot);
    std::vector<SkillPath::Skinnable> skinnables;
    bool const skins =
        !market.Empty() ||
        std::any_of(
            snapshot.skills.begin(), snapshot.skills.end(), [](Planner::Skill const& skill)
            { return skill.value > 0 && skill.id == static_cast<std::uint16_t>(ProfessionRules::Skill::Skinning); });
    if (skins)
    {
        Materials::Bot killer;
        killer.level = snapshot.level;
        killer.side = Materials::SideBit(snapshot.team);
        skinnables = SkillPath::SkinnablesOf(
            *data.recipes, killer, [&market](std::uint32_t item) { return market.SaleOf(item, SellCopper(item)); });
    }
    uint64 const skinnablesMicros = MicrosSince(started);
    std::function<QuestBill::Work(std::uint32_t)> questWork;
    if (data.quests)
        questWork = [quests = data.quests, team = snapshot.team, at = snapshot.position](std::uint32_t quest)
        { return SkillPathBridge::QuestWorkOf(*quests, quest, team, at); };
    SkillPath::PathWorld const world{*data.recipes,
                                     [](std::uint32_t spell) { return UpkeepNeeds::MayLearn(spell); },
                                     SellCopper,
                                     std::move(skinnables),
                                     {},
                                     ToolSources(),
                                     std::move(market),
                                     data.gatherRates,
                                     inputs.own,
                                     ProductLevel,
                                     FishSkillOf(CurrentFishIndex()),
                                     SkillPath::ClimbWay::Shared,
                                     TablesFor(data.recipes),
                                     SkillPath::SecondWay::Subset,
                                     std::move(questWork),
                                     SkillPath::PartsWay::Learned,
                                     SkillPath::WorthWay::Net,
                                     RequiresLevel};
    SkillPathBridge::Computed computed =
        SkillPathBridge::Compute(snapshot, upkeep, rates, inputs, world, BracketsOf(data.indexes.get(), snapshot.team),
                                 CategoriesOf(snapshot.toolsHeld));
    needs = std::move(computed.needs);
    auto path = std::make_shared<SkillPath::Path const>(std::move(computed.path));
    RecordMicros("profession path computed", MicrosSince(started));
    // Its parts: the skinnables with the market view, both needs lists, the weigh with the second choice
    RecordMicros("profession path computed: skinnables", skinnablesMicros);
    RecordMicros("profession path computed: needs", computed.needsMicros);
    RecordMicros("profession path computed: weigh", computed.weighMicros);
    return path;
}

void AddKeptPath(PlayerbotAI* botAI, UpkeepNeeds::NeedRates& rates)
{
    GoalApply::BotGoals const* goals = botAI ? botAI->planner.goals.get() : nullptr;
    std::shared_ptr<Recipes::RecipeIndex const> const recipes = CurrentRecipeIndex();
    if (goals && goals->path && recipes)
        rates =
            SkillPathBridge::WithPath(rates, *goals->path, *recipes, Materials::SideBit(botAI->GetBot()->GetTeamId()));
}

void TakeSecondChoice(PlayerbotAI* botAI, Player* bot, SkillPath::Path const* before, SkillPath::Path const& path)
{
    SkillPath::SecondChoice const& second = path.second;
    if (!second.craft || !botAI || !botAI->KeepsPossessions())
        return;
    bool const gatherer = second.take && second.take != second.craft;
    if (gatherer && !BotProfessionMgr::instance().ChooseSecond(bot, static_cast<ProfessionRules::Skill>(second.craft),
                                                               static_cast<ProfessionRules::Skill>(second.take)))
        return;
    SkillPath::SecondChoice const* last = before ? &before->second : nullptr;
    if (last && last->craft == second.craft && last->take == second.take && last->reason == second.reason)
        return;  // the plan before chose the same
    if (!WorldLog::Active())
        return;
    using Professions::Choice;
    using Professions::Reason;
    Reason const reason = gatherer                                        ? Reason::GoldShort
                          : second.take                                   ? BringsReason(second.brings)
                          : second.reason == SkillPath::Reason::GoldShort ? Reason::GoldShort
                                                                          : Reason::NotWorthIt;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession,
                       Professions::ChoiceWord(second.take ? Choice::Learn : Choice::Skip),
                       Professions::ReasonWord(reason),
                       static_cast<float>(gatherer ? second.gathererWorth : second.craftWorth),
                       {{"craft", static_cast<float>(second.craftWorth)},
                        {"gatherer", static_cast<float>(second.gathererWorth)},
                        {"gold", static_cast<float>(second.money)}},
                       second.take ? second.take : second.craft);
}

void NoteWantedRecipes(Player* bot, SkillPath::Path const* before, SkillPath::Path const& path)
{
    if (!WorldLog::Active())
        return;
    auto const row = [bot](SkillPath::Purchase const& purchase, Professions::Reason reason)
    {
        WorldLog::Decision(
            bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(Professions::Choice::Recipe),
            Professions::ReasonWord(reason), static_cast<float>(purchase.copper),
            {{"spell", static_cast<float>(purchase.spell)}, {"cause", static_cast<float>(purchase.cause)}},
            purchase.item);
    };
    for (SkillPath::Purchase const& purchase : SkillPathBridge::RecipesNotIn(path, before))
        row(purchase, Professions::Reason::Wanted);
    if (before)
        for (SkillPath::Purchase const& purchase : SkillPathBridge::RecipesNotIn(*before, &path))
            row(purchase, Professions::Reason::Settled);
}

void NoteMissedRecipes(Player* bot, SkillPath::Path const& path, std::uint32_t& written)
{
    std::uint32_t const day = static_cast<std::uint32_t>(GameTime::GetGameTime().count() / DAY);
    if (!WorldLog::Active() || written == day || (path.wantedStandings.empty() && path.wantedTokens.empty()))
        return;
    written = day;
    auto const rows = [bot](std::vector<SkillPath::MissedRecipe> const& missed, Professions::Reason reason)
    {
        for (SkillPath::MissedRecipe const& one : missed)
            WorldLog::Decision(
                bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(Professions::Choice::Recipe),
                Professions::ReasonWord(reason), static_cast<float>(one.worth),
                {{"faction", static_cast<float>(one.faction)}, {"rank", static_cast<float>(one.rank)}}, one.item);
    };
    rows(path.wantedStandings, Professions::Reason::NeedsStanding);
    rows(path.wantedTokens, Professions::Reason::NeedsTokens);
}

namespace
{
// What the quest teaches, a specialisation before a recipe; 0 without the index
std::uint32_t LessonOf(std::uint32_t quest)
{
    std::shared_ptr<Recipes::RecipeIndex const> const index = CurrentRecipeIndex();
    Recipes::QuestSource const* const source = index ? index->QuestOf(quest) : nullptr;
    if (!source || source->teaches.empty())
        return 0;
    for (Recipes::QuestTeach const& lesson : source->teaches)
        if (Recipes::SpecialisationRuleOf(lesson.spell))
            return lesson.spell;
    return source->teaches.front().spell;
}

void QuestRow(Player* bot, std::uint32_t quest, Professions::Reason reason, SkillPath::PathQuest const& on)
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession,
                       Professions::ChoiceWord(Professions::Choice::Quest), Professions::ReasonWord(reason),
                       static_cast<float>(on.worth),
                       {{"cost", static_cast<float>(on.copper)},
                        {"minutes", static_cast<float>(on.minutes)},
                        {"teaches", static_cast<float>(LessonOf(on.id))},
                        {"for", static_cast<float>(on.id)},
                        {"ready", on.ready ? 1.0f : 0.0f}},
                       quest);
}
}  // namespace

void NoteChosenQuest(Player* bot, SkillPath::Path const* before, SkillPath::Path const& path)
{
    std::uint32_t const last = before ? before->quest.id : 0;
    if (last == path.quest.id || !WorldLog::Active())
        return;
    if (last && !bot->GetQuestRewardStatus(last))
        QuestRow(bot, last, Professions::Reason::Settled, before->quest);
    if (path.quest.id)
        QuestRow(bot, path.quest.id, Professions::Reason::Chosen, path.quest);
}

void NoteQuestStep(Player* bot, std::uint32_t quest, bool done)
{
    if (!WorldLog::Active())
        return;
    SkillPath::Path const* const path = KeptPath(GET_PLAYERBOT_AI(bot));
    if (path && path->quest.id &&
        std::find(path->quest.quests.begin(), path->quest.quests.end(), quest) != path->quest.quests.end())
        QuestRow(bot, quest, done ? Professions::Reason::Done : Professions::Reason::Taken, path->quest);
}

namespace
{
// Item use WI22 review: each perk use the path weighed, its outcome, worth and reagents' cost (value units); a piece
// of gear made to wear (economy EC55a) with its item
std::string PerkText(SkillPath::Path const& path)
{
    std::string perks;
    for (SkillPath::PerkNote const& perk : path.perks)
        perks += Acore::StringFormat("{}{}{} {} (worth {:.0f}, reagents {:.0f})", perks.empty() ? "" : ", ", perk.spell,
                                     perk.item ? Acore::StringFormat(" item {}", perk.item) : std::string(), perk.word,
                                     perk.worth, perk.cost);
    return perks.empty() ? "none" : perks;
}

// WPC7e: the quest the path works on, its bill's first open step and the hand-ins it lacks
std::string QuestText(SkillPath::PathQuest const& quest)
{
    if (!quest.id)
        return "none";
    char const* const step = quest.first == QuestBill::First::Learn ? "learn"
                             : quest.first == QuestBill::First::Get ? "get"
                                                                    : "quest";
    std::string lacks;
    for (SkillPath::Units const& lack : quest.lacking)
        lacks += Acore::StringFormat("{}{} x{}", lacks.empty() ? "" : ", ", lack.item, lack.units);
    return Acore::StringFormat("{} (worth {:.0f}, cost {:.0f}, {:.0f} minutes, {} quests), first: {} {}{}; lacks: {}",
                               quest.id, quest.worth, quest.copper, quest.minutes, quest.quests.size(), step,
                               quest.firstId, quest.ready ? ", ready" : "", lacks.empty() ? "nothing" : lacks);
}

// WPC7c: the specialisations the bot can still take, each with its quests' bills and what it brings by part, and the
// pieces it would wear of what each lets it make
std::string SpecialisationText(SkillPath::Path const& path, std::vector<SkillPath::UseWant> const& uses)
{
    std::string text;
    for (SkillPath::SpecialisationNote const& note : path.specialisations)
        text += Acore::StringFormat("{}{} quest {} {}{} (bill {:.0f}; soon {:.0f}, held {:.0f}, income {:.0f})",
                                    text.empty() ? "" : ", ", note.spell, note.quest, note.word,
                                    note.at ? Acore::StringFormat(" at {}", note.at) : std::string(), note.value,
                                    note.brings.useSoon, note.brings.recipesHeld, note.brings.income);
    std::string pieces;
    for (SkillPath::UseWant const& want : uses)
        if (want.specialisation)
            pieces += Acore::StringFormat("{}{} by {} worth {:.0f}", pieces.empty() ? "" : ", ", want.item,
                                          want.specialisation, want.worthCopperEach);
    return Acore::StringFormat("{}; pieces: {}", text.empty() ? "none open" : text, pieces.empty() ? "none" : pieces);
}
}  // namespace

bool HandlePathCommand(ChatHandler* handler, std::string name, std::string const& verb)
{
    bool const stock = verb == "stock";
    WorldSession* const session = handler->GetSession();
    if ((!verb.empty() && !stock) || (stock && session && session->GetSecurity() < SEC_GAMEMASTER))
    {
        handler->SendErrorMessage("Usage: playerbots professions path <bot> [stock] (stock: a game master's test)");
        return false;
    }
    Player* bot = !name.empty() && normalizePlayerName(name) ? ObjectAccessor::FindPlayerByName(name) : nullptr;
    PlayerbotAI* botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!botAI)
    {
        handler->SendErrorMessage("Usage: playerbots professions path <bot> (an online bot; {} is none)", name);
        return false;
    }
    PathData const data = PathDataNow();
    std::shared_ptr<UpkeepIndex const> const upkeep = UpkeepIndexReady() ? CurrentUpkeepIndex() : nullptr;
    if (!upkeep || !data.recipes)
    {
        handler->SendErrorMessage("Skill path: the upkeep or recipe index is not ready");
        return false;
    }
    // Commands run on the world thread outside the map updates: no map thread touches the bot (as `planner needs`)
    PLAYERBOT_CHECK_WORLD_THREAD("professions path");
    Snapshot const snapshot = FillSnapshot(bot, 0);
    if (!snapshot.person)
    {
        handler->SendErrorMessage("Skill path: {} has no person (not a persistent bot)", bot->GetName());
        return false;
    }
    UpkeepNeeds::NeedList needs;
    SkillPath::PathInputs const inputs = PathInputsOf(botAI);
    std::shared_ptr<SkillPath::Path const> path =
        NeedsWithPath(snapshot, *upkeep, BotNeedRates(botAI, snapshot), inputs, data, needs);
    if (!path)
    {
        handler->SendErrorMessage("Skill path: none computed for {}", bot->GetName());
        return false;
    }
    if (stock)
    {
        // The fixture: the wants and the tools the path buys from vendors into the bags (the core's AddItem, no source
        // row), then the path of the bags with them, kept as the newest plan's so a bot whose planner a test holds has
        // its queue now (a held planner computes no path after a bought tool)
        GoalApply::BotGoals* goals = botAI->planner.goals.get();
        if (!goals)
        {
            handler->SendErrorMessage("Skill path stock {}: refused, no plan kept yet (release the planner once)",
                                      bot->GetName());
            return false;
        }
        uint32 given = 0;
        uint32 refused = 0;
        for (SkillPath::Want const& want : path->wants)
            (bot->AddItem(want.item, want.count) ? given : refused) += want.count;
        for (SkillPath::Purchase const& need : path->needs)
            if (need.kind == SkillPath::StepKind::Tool && !bot->HasItemCount(need.spell, 1, true))
                (bot->AddItem(need.spell, 1) ? given : refused) += 1;
        Snapshot const stocked = FillSnapshot(bot, 0);
        std::shared_ptr<SkillPath::Path const> const kept =
            NeedsWithPath(stocked, *upkeep, BotNeedRates(botAI, stocked), PathInputsOf(botAI), data, needs);
        if (kept)
        {
            goals->path = kept;
            goals->pathMs = getMSTime();
            path = kept;
        }
        // An empty queue fails the fixture at once, with the path's reason (a scenario's stimulus reads the word)
        if (path->queue.empty())
        {
            handler->SendErrorMessage(
                "Skill path stock {}: refused, no craft queue ({}, {} stretches weighed, {} "
                "items given, {} without room; perks: {})",
                bot->GetName(), SkillPath::ReasonWord(path->reason), path->weighed.size(), given, refused,
                PerkText(*path));
            return false;
        }
        handler->PSendSysMessage("Skill path stock {}: {} items given, {} without room, queue {} crafts, kept {}",
                                 bot->GetName(), given, refused, path->queue.size(), kept ? "yes" : "no");
    }
    handler->PSendSysMessage(
        "Skill path of {} (level {}, {}, {}): {} stretches weighed, {}", bot->GetName(), snapshot.level,
        UpkeepNeeds::Money(snapshot.money), ProfessionRules::Describe(*snapshot.person), path->weighed.size(),
        path->chosen == SkillPath::NONE ? std::string("none chosen (") + SkillPath::ReasonWord(path->reason) + ")"
                                        : std::string("one chosen (*)"));
    for (std::size_t at = 0; at < path->weighed.size(); ++at)
        handler->PSendSysMessage("  {} {}", static_cast<int>(at) == path->chosen ? "*" : "-",
                                 StretchText(path->weighed[at]));
    if (path->chosen != SkillPath::NONE)
    {
        SkillPath::Stretch const& taken = path->weighed[static_cast<std::size_t>(path->chosen)];
        for (std::size_t at = 0; at < taken.steps.size() && at < PATH_STEPS_SHOWN; ++at)
        {
            SkillPath::PathStep const& step = taken.steps[at];
            handler->PSendSysMessage("  next: {} {} at {}->{}, {:.1f} casts, {:.0f} c, {:.1f} min{}{}",
                                     StepWord(step.kind), step.id, step.from, step.to, step.casts, step.copper,
                                     step.minutes, step.zone ? Acore::StringFormat(", zone {}", step.zone) : "",
                                     step.quest ? Acore::StringFormat(", by quest {}", step.quest) : "");
        }
        if (taken.steps.size() > PATH_STEPS_SHOWN)
            handler->PSendSysMessage("  ... {} steps in all", taken.steps.size());
    }
    handler->PSendSysMessage("  quest: {}", QuestText(path->quest));
    handler->PSendSysMessage("  specialisations: {}", SpecialisationText(*path, inputs.uses));
    std::string buys;
    for (SkillPath::Purchase const& purchase : path->needs)
        buys += Acore::StringFormat("{}{} {} ({}{})", buys.empty() ? "" : ", ", StepWord(purchase.kind), purchase.spell,
                                    UpkeepNeeds::Money(purchase.copper),
                                    purchase.quest ? Acore::StringFormat(", quest {}", purchase.quest) : "");
    std::string wants;
    for (SkillPath::Want const& want : path->wants)
        wants += Acore::StringFormat("{}{} x{}", wants.empty() ? "" : ", ", want.item, want.count);
    std::string queue;
    for (SkillPath::Craft const& craft : path->queue)
        queue += Acore::StringFormat("{}{}{} x{}{}", queue.empty() ? "" : ", ", craft.spell,
                                     craft.source ? Acore::StringFormat(" on {}", craft.source) : "", craft.casts,
                                     craft.other      ? " (other)"
                                     : craft.forSkill ? " (skill)"
                                     : craft.forSale  ? " (sale)"
                                                      : "");
    handler->PSendSysMessage("  buys: {}; wants: {}; queue: {}", buys.empty() ? "none" : buys,
                             wants.empty() ? "none" : wants, queue.empty() ? "none" : queue);
    // economy EC19: why each known recipe made nothing for sale
    std::string skipped;
    for (SkillPath::SaleSkip const& skip : path->saleSkips)
        skipped += Acore::StringFormat(
            "{}{} {}{}", skipped.empty() ? "" : ", ", skip.spell, skip.word,
            skip.cost > 0.0 ? Acore::StringFormat(" (worth {:.0f}, cost {:.0f})", skip.worth, skip.cost) : "");
    handler->PSendSysMessage("  sale skips: {}", skipped.empty() ? "none" : skipped);
    handler->PSendSysMessage("  perks: {}", PerkText(*path));
    // every material the path uses with its cheapest source (WR20a): kind and the item, zone or recipe it comes by
    std::string materials;
    for (SkillPath::Material const& material : path->materials)
        materials += Acore::StringFormat(
            "{}{} x{} {} {} ({} c)", materials.empty() ? "" : ", ", material.item, material.used,
            Materials::KindWord(static_cast<Materials::Kind>(material.source)), material.via, material.copperEach);
    handler->PSendSysMessage("  materials: {}", materials.empty() ? "none" : materials);
    handler->PSendSysMessage("  second profession: {}", SecondText(path->second));
    for (UpkeepNeeds::Need const& need : needs.needs)
        if (need.order == UpkeepNeeds::NeedOrder::Profession)
            handler->PSendSysMessage("  need: {}", UpkeepNeeds::Describe(need));
    GoalApply::BotGoals const* goals = botAI->planner.goals.get();
    if (!goals || !goals->path)
        handler->PSendSysMessage("  kept: none yet (the next plan brings one)");
    else
    {
        SkillPath::Path const& kept = *goals->path;
        bool const same = kept.chosen == path->chosen && kept.reason == path->reason &&
                          kept.weighed.size() == path->weighed.size() && kept.second.take == path->second.take;
        handler->PSendSysMessage("  kept: from {} s ago, {} chosen ({}), second {}; {} the path now",
                                 getMSTimeDiff(goals->pathMs, getMSTime()) / IN_MILLISECONDS,
                                 kept.chosen == SkillPath::NONE ? "none" : "one", SkillPath::ReasonWord(kept.reason),
                                 SecondText(kept.second), same ? "as" : "differs from");
    }
    return true;
}
}  // namespace Planner
