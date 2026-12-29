/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ItemDemand.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <limits>
#include <memory>
#include <optional>
#include <tuple>

#include "AiObjectContext.h"
#include "AuctionReference.h"
#include "Bag.h"
#include "BankMailState.h"
#include "BotTraitMgr.h"
#include "BreathRules.h"
#include "CraftedUses.h"
#include "GameTime.h"
#include "GlyphReader.h"
#include "GroupPurposeMgr.h"
#include "GuildBook.h"
#include "GuildOrderBoard.h"
#include "GuildRules.h"
#include "Item.h"
#include "ItemBotFacts.h"
#include "ItemMarketRules.h"
#include "ItemUse.h"
#include "ItemUseIndex.h"
#include "ItemUseKinds.h"
#include "ItemWorthRules.h"
#include "ObjectMgr.h"
#include "ObjectiveTokens.h"
#include "PerfMonitor.h"
#include "PlannerIndexViews.h"
#include "PlannerRecipes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "RecipeIndex.h"
#include "StartingHistoryRules.h"
#include "Timer.h"
#include "WorldTravelConfig.h"

namespace ItemUse
{
namespace
{
// The bags' consumables as demand's list: one entry per use record, the stacks' counts merged per record. WI9a's
// own builder (INTERFACE 2.3, D7); WI19 replaces it with lane 2's UsableOf
struct DemandList
{
    std::vector<UsableEntry> list;
    std::vector<Record> records;
    std::vector<std::uint8_t> canUse;
    std::vector<std::uint32_t> buy;
    std::vector<std::uint8_t> offered;      // WI9b: a vendor sells it to the bot; offered only: count 0
    std::vector<std::uint8_t> made;         // WR15: the bot makes it; made only: count 0
    std::vector<std::uint32_t> makeCopper;  // EC59a: its reference value; 0: supply, made whatever it costs
    std::vector<DemandHeld> held;
};

void AddHeld(std::vector<DemandHeld>& held, std::uint32_t entry, std::uint32_t count)
{
    auto const same =
        std::find_if(held.begin(), held.end(), [entry](DemandHeld const& item) { return item.entry == entry; });
    if (same != held.end())
        same->count += count;
    else
        held.push_back({entry, count});
}

void AddRecords(Player* bot, ItemTemplate const* proto, std::uint32_t count, std::uint64_t guid,
                ItemUseIndex const& index, DemandList& out, bool offered, bool made = false,
                std::uint32_t makeCopper = 0)
{
    std::uint8_t canUse = 2;  // asked once per item: 2 not yet asked
    for (Record const& record : index.OfItem(proto->ItemId))
    {
        std::uint32_t const id = index.IdOf(record);
        auto const same = std::find_if(out.list.begin(), out.list.end(),
                                       [id](UsableEntry const& entry) { return entry.record == id; });
        if (same != out.list.end())
        {
            same->count += count;
            continue;
        }
        if (canUse == 2)
            canUse = bot->CanUseItem(proto) == EQUIP_ERR_OK ? 1 : 0;

        Classified const classified = Classify(record);
        UsableEntry entry;
        entry.record = id;
        entry.item = ItemRef{proto->ItemId, guid, SLOT_BAGS};
        entry.kind = classified.kind;
        entry.sub = classified.sub;
        entry.rank = classified.rank;
        entry.count = count;
        entry.consumed = record.consumed;
        entry.potion = record.potion;
        entry.replaceCopper = record.replaceCopper;
        entry.ready = true;
        entry.shape = record.shape;
        entry.radiusYards = record.radiusYards;
        entry.rangeYards = record.rangeYards;
        entry.minRangeYards = record.minRangeYards;
        entry.rangeFriendYards = record.rangeFriendYards;
        out.list.push_back(entry);
        out.records.push_back(record);
        out.canUse.push_back(canUse);
        out.buy.push_back(static_cast<std::uint32_t>(std::max<std::int32_t>(proto->BuyPrice, 0)));
        out.offered.push_back(offered ? 1 : 0);
        out.made.push_back(made ? 1 : 0);
        out.makeCopper.push_back(makeCopper);
    }
}

void AddItem(Player* bot, Item* item, ItemUseIndex const& index, DemandList& out)
{
    ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
    if (!proto || proto->Class != ITEM_CLASS_CONSUMABLE)
        return;
    AddHeld(out.held, proto->ItemId, item->GetCount());
    AddRecords(bot, proto, item->GetCount(), item->GetGUID().GetRawValue(), index, out, false);
}

// One use item vendors sell for gold with no reputation (UpkeepStock::Use offers), its fit facts
struct OfferedItem
{
    std::uint32_t item{0};
    std::uint32_t requiredLevel{0};
    std::uint32_t classMask{0};
    std::uint32_t raceMask{0};
    std::uint32_t requiredSkill{0};
    std::uint32_t requiredSkillRank{0};
};

// The distinct offered use items and upkeep's food, water and poison (WU37a, demand names which a bot buys), by
// required level: once per index version and map thread (not per build)
std::vector<OfferedItem> const& OfferedItems(Planner::UpkeepIndex const& upkeep)
{
    thread_local std::uint32_t version = 0;
    thread_local bool built = false;
    thread_local std::vector<OfferedItem> items;
    if (built && version == upkeep.version)
        return items;
    items.clear();
    for (Planner::UpkeepStock const kind : {Planner::UpkeepStock::Use, Planner::UpkeepStock::Food,
                                            Planner::UpkeepStock::Water, Planner::UpkeepStock::Poison})
        for (Planner::VendorOffer const& offer : upkeep.Offers(kind))
            if (offer.GoldOnly() && !offer.requiredFaction)
                items.push_back({offer.item, offer.requiredLevel, offer.classMask, offer.raceMask, offer.requiredSkill,
                                 offer.requiredSkillRank});
    // One list by required level, then item (AddOffers stops at the first above the bot's level); an item once
    std::sort(items.begin(), items.end(), [](OfferedItem const& a, OfferedItem const& b)
              { return std::tie(a.requiredLevel, a.item) < std::tie(b.requiredLevel, b.item); });
    items.erase(std::unique(items.begin(), items.end(),
                            [](OfferedItem const& a, OfferedItem const& b) { return a.item == b.item; }),
                items.end());
    version = upkeep.version;
    built = true;
    return items;
}

// The use items a vendor would sell the bot (upkeep's OfferFits tests: gold only, level, class, race, skill, no
// reputation): a held one is flagged offered, the others join the list with a count of 0
void AddOffers(Player* bot, DemandList& out)
{
    std::shared_ptr<Planner::UpkeepIndex const> const upkeep =
        Planner::UpkeepIndexReady() ? Planner::CurrentUpkeepIndex() : nullptr;
    if (!upkeep)
        return;
    ItemUseIndex const& index = ItemUseIndex::Get();
    std::uint32_t const level = bot->GetLevel();
    for (OfferedItem const& offer : OfferedItems(*upkeep))
    {
        if (offer.requiredLevel > level)
            break;
        if ((offer.classMask && !(offer.classMask & bot->getClassMask())) ||
            (offer.raceMask && !(offer.raceMask & bot->getRaceMask())) ||
            (offer.requiredSkill && bot->GetSkillValue(offer.requiredSkill) < offer.requiredSkillRank))
            continue;
        bool held = false;
        for (std::size_t i = 0; i < out.list.size(); ++i)
            if (out.list[i].item.entry == offer.item)
            {
                out.offered[i] = 1;
                held = true;
            }
        ItemTemplate const* proto = held ? nullptr : sObjectMgr->GetItemTemplate(offer.item);
        if (proto)
            AddRecords(bot, proto, 0, 0, index, out, true);
    }
}

// The recipes that make a use item (CraftedUses.h), by skill, and the goods of them a player can trade: once per recipe
// index, reference table and map thread (not per build)
struct Crafted
{
    std::vector<CraftedUses::Row> rows;
    std::vector<CraftedUses::Good> goods;
};

Crafted const& CraftedOf(std::shared_ptr<Recipes::RecipeIndex const> const& recipes,
                         std::shared_ptr<AuctionRules::Table const> const& reference)
{
    thread_local std::weak_ptr<Recipes::RecipeIndex const> source;
    thread_local std::weak_ptr<AuctionRules::Table const> priced;
    thread_local Crafted crafted;
    if (source.lock() == recipes && priced.lock() == reference)
        return crafted;
    crafted.rows = CraftedUses::Rows(*recipes, reference.get());
    crafted.goods = CraftedUses::Goods(crafted.rows);
    source = recipes;
    priced = reference;
    return crafted;
}

// The use items any player can make and trade, as candidates of a market beside the vendors' offers (economy EC59b): a
// held one is flagged offered, the others join the list with a count of 0. Hundreds of entries: a buy list's read only
void AddGoods(Player* bot, DemandList& out)
{
    std::shared_ptr<Recipes::RecipeIndex const> const recipes =
        Planner::RecipeIndexReady() ? Planner::CurrentRecipeIndex() : nullptr;
    if (!recipes)
        return;
    ItemUseIndex const& index = ItemUseIndex::Get();
    std::uint32_t const level = bot->GetLevel();
    std::size_t const known = out.list.size();  // a good comes once, so only the entries before the goods can be its
    for (CraftedUses::Good const& good : CraftedOf(recipes, AuctionReference::Current()).goods)
    {
        if (good.requiredLevel > level)
            break;
        bool held = false;
        for (std::size_t i = 0; i < known; ++i)
            if (out.list[i].item.entry == good.item)
            {
                out.offered[i] = 1;
                held = true;
            }
        ItemTemplate const* proto = held ? nullptr : sObjectMgr->GetItemTemplate(good.item);
        if (proto)
            AddRecords(bot, proto, 0, 0, index, out, true);
    }
}

// The use items the bot makes (WR15; economy EC59a: by every profession's recipes, so a crafter supplies itself before
// it sells). A held one is flagged made, the others join the list with a count of 0, as an offer does; demand's usable
// test still applies, and a trade's product counts only while it saves the bot more than its reference value
void AddMade(Player* bot, DemandList& out)
{
    std::shared_ptr<Recipes::RecipeIndex const> const recipes =
        Planner::RecipeIndexReady() ? Planner::CurrentRecipeIndex() : nullptr;
    if (!recipes)
        return;
    std::vector<CraftedUses::Row> const& rows = CraftedOf(recipes, AuctionReference::Current()).rows;
    if (std::none_of(CraftedUses::SKILLS.begin(), CraftedUses::SKILLS.end(),
                     [bot](std::uint16_t skill) { return bot->HasSkill(skill); }))
        return;
    ItemUseIndex const& index = ItemUseIndex::Get();
    // Its own PerfMonitor row, a bot with a crafting skill only (WR15: the pass's cost per demand build)
    auto const started = std::chrono::steady_clock::now();
    std::uint16_t skill = 0;  // the rows come by skill: each is asked once
    bool skilled = false;
    for (CraftedUses::Row const& row : rows)
    {
        if (row.skill != skill)
        {
            skill = row.skill;
            skilled = bot->HasSkill(skill);
        }
        if (!skilled || !(row.supply || row.copper) || !bot->HasSpell(row.spell))
            continue;
        std::uint32_t const copper = row.supply ? 0 : row.copper;
        bool held = false;
        for (std::size_t i = 0; i < out.list.size(); ++i)
            if (out.list[i].item.entry == row.product)
            {
                out.made[i] = 1;
                out.makeCopper[i] = copper;
                held = true;
            }
        ItemTemplate const* proto = held ? nullptr : sObjectMgr->GetItemTemplate(row.product);
        if (proto && proto->Class == ITEM_CLASS_CONSUMABLE)
            AddRecords(bot, proto, 0, 0, index, out, false, true, copper);
    }
    // Rounded to the microsecond, not cut: the pass may take less than one
    auto const ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count();
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "item demand made"))
        row->Record(static_cast<uint64>(std::max<long long>((ns + 500) / 1000, 0)));
}

void ReadBags(Player* bot, DemandList& out, bool withBank)
{
    ItemUseIndex const& index = ItemUseIndex::Get();
    for (std::uint8_t slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        AddItem(bot, bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot), index, out);
    for (std::uint8_t bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
        if (Bag* pack = bot->GetBagByPos(bag))
            for (std::uint32_t slot = 0; slot < pack->GetBagSize(); ++slot)
                AddItem(bot, pack->GetItemByPos(static_cast<std::uint8_t>(slot)), index, out);
    // The bank's 28 item slots and its bags, as the bank rules read them (professions WR17)
    if (withBank)
    {
        for (std::uint8_t slot = BANK_SLOT_ITEM_START; slot < BANK_SLOT_ITEM_END; ++slot)
            AddItem(bot, bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot), index, out);
        for (std::uint8_t bag = BANK_SLOT_BAG_START; bag < BANK_SLOT_BAG_END; ++bag)
            if (Bag* pack = bot->GetBagByPos(bag))
                for (std::uint32_t slot = 0; slot < pack->GetBagSize(); ++slot)
                    AddItem(bot, pack->GetItemByPos(static_cast<std::uint8_t>(slot)), index, out);
    }
}

// Demand asks what the bot would use, not whether to coat now: the views carry no coating
TargetView WornView(Player* bot, std::uint8_t slot)
{
    TargetView view = ViewOfWeapon(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
    view.itemHasCoating = false;
    return view;
}

// What demand's input names beside the list, kept while the input is read
struct DemandFacts
{
    std::vector<BuffWeights> coatStats;
    std::vector<PoisonKind> poisonKinds;
    std::vector<DemandSkill> skills;
};

// Demand's input over the list: it points into bags, weights and facts
DemandInput InputOf(PlayerbotAI* botAI, Player* bot, Role role, DemandList const& bags, BuffWeights const& weights,
                    DemandFacts& facts)
{
    std::optional<TraitRules::BotTraits> const traits = BotTraitMgr::instance().Find(bot->GetGUID().GetCounter());
    WorldTravel::SlotMeasure const& measure =
        botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet();
    WorldTravel::SlotRates const rates = WorldTravel::CurrentRates(
        measure, sPlayerbotAIConfig.WorldTravel.SlotBands[WorldTravel::LevelBand(bot->GetLevel())]);

    facts.coatStats.reserve(bags.records.size());
    facts.poisonKinds.reserve(bags.records.size());
    for (Record const& record : bags.records)
    {
        bool const coating = record.exclude == Exclude::Coating;
        facts.coatStats.push_back(coating ? CoatingStats(record) : BuffWeights{});
        facts.poisonKinds.push_back(coating && record.needs.classMask ? PoisonKindOf(record) : PoisonKind::None);
        if (record.needs.skill && std::none_of(facts.skills.begin(), facts.skills.end(), [&](DemandSkill const& skill)
                                               { return skill.skill == record.needs.skill; }))
            facts.skills.push_back(
                {record.needs.skill, static_cast<std::uint16_t>(bot->GetSkillValue(record.needs.skill))});
    }

    DemandInput input;
    input.cls = static_cast<std::uint8_t>(bot->getClass());
    input.race = static_cast<std::uint8_t>(bot->getRace(true));
    input.level = static_cast<std::uint8_t>(std::min<std::uint32_t>(bot->GetLevel(), 255));
    input.role = role;
    input.classBit = 1u << (bot->getClass() - 1);
    input.raceBit = bot->getRaceMask();
    input.usesMana = bot->GetMaxPower(POWER_MANA) > 0;
    input.skills = facts.skills;
    input.thrift = traits ? SpendThrift(*traits) : 0.0f;
    input.daring = traits ? SpendDaring(*traits) : 0.0f;
    input.earnCopperPerMinute = static_cast<std::uint32_t>(std::clamp(rates.EarnCopperPerMinute, 0.0f, 4294967295.0f));
    input.deathCopper = DeathCopper(input.earnCopperPerMinute, 0);
    input.persistent = botAI->KeepsPossessions();
    input.raidSet = RaidSet(bot);
    input.control = InControl(botAI, bot);
    // The warlock's and the shaman's spell, the druid's water form, the undead passive (WM.12); HasSpell is O(1)
    input.breathes =
        bot->HasSpell(Breath::RACE_SPELL) || std::any_of(Breath::CAST_SPELLS.begin(), Breath::CAST_SPELLS.end(),
                                                         [bot](std::uint32_t spell) { return bot->HasSpell(spell); });
    for (std::size_t i = 0; i < input.upkeepUsePerHour.size() && i < measure.UsePerHour.size(); ++i)
        input.upkeepUsePerHour[i] = measure.UsePerHour[i];
    input.list = bags.list;
    input.records = bags.records;
    input.canUse = bags.canUse;
    input.offered = bags.offered;
    input.made = bags.made;
    input.makeCopper = bags.makeCopper;
    input.buyCopper = bags.buy;
    input.coatStats = facts.coatStats;
    input.poisonKinds = facts.poisonKinds;
    input.statWeights = weights;
    input.mainHand = WornView(bot, EQUIPMENT_SLOT_MAINHAND);
    input.offHand = WornView(bot, EQUIPMENT_SLOT_OFFHAND);
    return input;
}

DemandAnswer const& NoDemand()
{
    static DemandAnswer const none;
    return none;
}

std::uint32_t HeldCount(std::vector<DemandHeld> const& held, std::uint32_t entry)
{
    for (DemandHeld const& item : held)
        if (item.entry == entry)
            return item.count;
    return 0;
}
}  // namespace

bool RaidSet(Player const* bot)
{
    std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
    if (purpose && purpose->kind == GroupPurposeRules::Kind::Raid)
        return true;

    std::optional<Guilds::GuildMeeting> const meeting =
        Guilds::MeetingOf(bot, static_cast<uint32>(GameTime::GetGameTime().count()));
    return meeting && meeting->kind == GuildRules::MeetingKind::Raid;
}

bool DemandAnswers(PlayerbotAI* botAI)
{
    return botAI && botAI->GetBot() && botAI->KeepsPossessions() && !ItemUseIndex::Get().All().empty();
}

std::uint32_t DemandBuiltMs(PlayerbotAI* botAI)
{
    std::shared_ptr<DemandCache> const& demand = ItemsOf(botAI).demand;
    return demand ? demand->builtMs : 0;
}

DemandBuilt BuildDemand(PlayerbotAI* botAI, Player* bot, bool withBank)
{
    auto const started = std::chrono::steady_clock::now();
    DemandBuilt built;
    DemandList bags;
    ReadBags(bot, bags, withBank);
    built.held = bags.held;
    built.role = RoleOf(bot);

    BuffWeights const weights = WeightsOf(bot, built.role, bags.list.empty() ? 0 : bags.list.front().item.entry);
    AddOffers(bot, bags);
    AddMade(bot, bags);
    DemandFacts facts;
    DemandInput const input = InputOf(botAI, bot, built.role, bags, weights, facts);
    built.earnCopperPerMinute = input.earnCopperPerMinute;
    built.answer = Demand(input);

    // Its own PerfMonitor row (microseconds on the thread that builds: the bot's map thread, or the world thread
    // for the command)
    auto const us =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "item demand"))
        row->Record(static_cast<uint64>(std::max<long long>(us, 0)));
    return built;
}

std::vector<MarketWant> MarketWantsOf(PlayerbotAI* botAI, float share,
                                      std::function<std::uint32_t(std::uint32_t)> const& houseCopper,
                                      std::function<std::uint32_t(std::uint32_t, std::uint32_t)> const& vendorCopper,
                                      std::vector<GlyphRules::Want>& glyphs)
{
    if (!DemandAnswers(botAI))
        return {};
    auto const started = std::chrono::steady_clock::now();
    Player* bot = botAI->GetBot();
    DemandList bags;
    ReadBags(bot, bags, true);
    ItemUseIndex const& index = ItemUseIndex::Get();
    for (BankMail::WaitingUnits const& waiting : botAI->bankMail.mail.units)
        if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(waiting.entry);
            proto && proto->Class == ITEM_CLASS_CONSUMABLE)
            AddRecords(bot, proto, waiting.units, 0, index, bags, false);

    Role const role = RoleOf(bot);
    BuffWeights const weights = WeightsOf(bot, role, bags.list.empty() ? 0 : bags.list.front().item.entry);
    AddOffers(bot, bags);
    AddGoods(bot, bags);
    std::shared_ptr<AuctionRules::Table const> const reference = AuctionReference::Current();
    std::vector<MarketFact> prices(bags.list.size());
    for (std::size_t i = 0; i < prices.size(); ++i)
    {
        std::uint32_t const entry = bags.list[i].item.entry;
        ItemTemplate const* proto = bags.offered[i] ? sObjectMgr->GetItemTemplate(entry) : nullptr;
        // One bound on pickup (a battleground supply officer's bandage) never stands in a house
        if (!proto || proto->Bonding == BIND_WHEN_PICKED_UP || proto->Bonding == BIND_QUEST_ITEM)
        {
            bags.offered[i] = 0;
            continue;
        }
        AuctionRules::ItemReference const* value = reference ? reference->Find(entry) : nullptr;
        prices[i].houseCopper = houseCopper(entry);
        prices[i].referenceCopper = value ? static_cast<std::uint32_t>(std::min<std::uint64_t>(
                                                value->copper, std::numeric_limits<std::uint32_t>::max()))
                                          : 0;
        prices[i].vendorCopper = vendorCopper(entry, bags.buy[i] / std::max<std::uint32_t>(proto->BuyCount, 1));
    }

    DemandFacts facts;
    std::vector<MarketWant> wants = MarketWants(InputOf(botAI, bot, role, bags, weights, facts), prices, share);
    if (!wants.empty())
        DropOwnMakes(wants, DemandOf(botAI).makes);
    glyphs = GlyphReader::WantsOf(botAI);
    std::erase_if(glyphs, [bot](GlyphRules::Want const& want) { return GlyphReader::Makes(bot, want.item); });

    auto const us =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "auction use wants"))
        row->Record(static_cast<uint64>(std::max<long long>(us, 0)));
    return wants;
}

DemandAnswer const& DemandOf(PlayerbotAI* botAI, std::uint32_t entry)
{
    if (!DemandAnswers(botAI))
        return NoDemand();

    Player* bot = botAI->GetBot();
    BotItems& items = ItemsOf(botAI);
    if (!items.demand)
        items.demand = std::make_shared<DemandCache>();
    DemandCache& cache = *items.demand;
    std::uint32_t const now = getMSTime();
    bool stale = !cache.valid || getMSTimeDiff(cache.builtMs, now) >= DEMAND_REFRESH_MS;
    if (!stale && entry)
        stale = bot->GetItemCount(entry, false) != HeldCount(cache.built.held, entry);
    if (stale)
    {
        cache.built = BuildDemand(botAI, bot);
        cache.builtMs = now;
        cache.valid = true;
    }
    return cache.built.answer;
}

DemandVerdict DemandVerdictOf(PlayerbotAI* botAI, std::uint32_t entry)
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
    if (!proto || proto->Class != ITEM_CLASS_CONSUMABLE || !DemandAnswers(botAI))
        return DemandVerdict::None;
    return VerdictOf(DemandOf(botAI, entry), entry);
}

std::uint32_t DemandWorthEach(PlayerbotAI* botAI, std::uint32_t entry)
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
    if (!proto || proto->Class != ITEM_CLASS_CONSUMABLE || !DemandAnswers(botAI))
        return 0;
    return WorthEachOf(DemandOf(botAI, entry), entry);
}

std::uint32_t KeptUnitsOf(PlayerbotAI* botAI, std::uint32_t entry)
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!proto || !bot)
        return 0;

    // Tokens the bot saves up for a piece (outdoor-pvp-objectives WOP26b)
    if (ObjectiveTokens::Saves(botAI, entry))
        return bot->GetItemCount(entry, false);

    WorldTravel::KeptStockFacts facts;
    facts.Hearthstone = entry == StartingHistory::ITEM_HEARTHSTONE;
    std::uint32_t stockKeep = 0;
    if (proto->Class == ITEM_CLASS_PROJECTILE)
    {
        Planner::StockDecision const stock = Planner::StockFor(bot, botAI, proto);
        facts.UsableAmmo = stock.decided;
        stockKeep = stock.keep;
    }
    else if (proto->Class == ITEM_CLASS_CONSUMABLE && DemandAnswers(botAI))
    {
        for (DemandKeep const& keep : DemandOf(botAI, entry).keeps)
            if (keep.entry == entry && (keep.slot == DemandSlot::Food || keep.slot == DemandSlot::Drink))
            {
                facts.Provision = true;
                stockKeep = std::max(stockKeep, keep.keepUnits);
            }
    }

    std::uint32_t const carried = bot->GetItemCount(entry, false);
    return std::min(carried, WorldTravel::KeptUnits(facts, stockKeep, carried) +
                                 Guilds::HeldForOrders(bot->GetGUID().GetCounter(), entry));
}

bool KeptStacks::Take(Item const* item)
{
    auto [left, first] = keptLeft.try_emplace(item->GetEntry(), 0);
    if (first)
        left->second = KeptUnitsOf(botAI, item->GetEntry());
    return WorldTravel::TakeKeptStack(left->second, item->GetCount());
}
}  // namespace ItemUse
