/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "LoadoutBuy.h"

#include <algorithm>
#include <array>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "AmmoFit.h"
#include "Bag.h"
#include "BuyPriceRules.h"
#include "Creature.h"
#include "DBCStores.h"
#include "GlyphReader.h"
#include "InventorySlots.h"
#include "Item.h"
#include "LoadoutGrantRules.h"
#include "LoadoutStore.h"
#include "LoadoutStoreRules.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "PlayerbotOperation.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "PvpCatalogue.h"
#include "PvpTestShop.h"
#include "RandomPlayerbotMgr.h"
#include "StatsWeightCalculator.h"
#include "ThreadCheck.h"
#include "WorldLog.h"

namespace Loadout
{
namespace
{
std::mutex picksLock;
std::unordered_map<uint32, std::vector<LoadoutRules::BuyChoice>> picks;
std::unordered_map<uint32, std::vector<SetPiece>> honorSets;  // HonorSetOf

// WLO6b: every online random bot's pick refreshed once per period, a few per world tick (world thread)
constexpr uint32 PICK_REFRESH_MS = 300 * 1000;
constexpr size_t PICKS_PER_TICK = 4;
std::deque<ObjectGuid> pickQueue;
uint32 sinceFill = 0;

// The PvP gear vendors' spawns in the planner's service index, found again when the index is rebuilt (world thread)
std::shared_ptr<Planner::PlannerIndexes const> spawnIndex;
std::vector<uint32> pvpSpawns;  // into spawnIndex->services

Planner::PlannerIndexes const* PvpVendorSpawns()
{
    if (!Planner::IndexesReady())
        return nullptr;

    std::shared_ptr<Planner::PlannerIndexes const> indexes = Planner::Indexes();
    if (!indexes)
        return nullptr;

    if (indexes != spawnIndex)
    {
        PvpCatalogue const& mgr = PvpCatalogue::Instance();
        pvpSpawns.clear();
        for (uint32 i = 0; i < uint32(indexes->services.size()); ++i)
        {
            Planner::Service const& service = indexes->services[i];
            if ((service.npcFlags & UNIT_NPC_FLAG_VENDOR) && mgr.IsPvpVendor(service.entry))
                pvpSpawns.push_back(i);
        }
        spawnIndex = std::move(indexes);
    }
    return spawnIndex.get();
}

// The bot's PvP set: the store's set-1 items by slot, a worn PvP item (set-3 marker) in its slot
Item* SetItemOf(Player* bot, uint8 slot)
{
    if (Item* stored = LoadoutStore::StoredItem(bot, LoadoutStoreRules::PVP_SET, slot))
        return stored;

    Item* worn = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
    uint32 const marked = LoadoutStore::RowItem(bot, LoadoutStoreRules::PVP_WORN_SET, slot);
    return worn && marked && worn->GetGUID().GetCounter() == marked ? worn : nullptr;
}

// The guids of the bot's items of an entry in the backpack and its bags
std::vector<uint32> BagGuidsOf(Player* bot, uint32 entry)
{
    std::vector<uint32> guids;
    auto const add = [&guids, entry](Item const* item)
    {
        if (item && item->GetEntry() == entry)
            guids.push_back(item->GetGUID().GetCounter());
    };
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        add(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        if (Bag const* bag = bot->GetBagByPos(bagSlot))
            for (uint32 at = 0; at < bag->GetBagSize(); ++at)
                add(bag->GetItemByPos(uint8(at)));
    return guids;
}

// The vendor's row of the item at the pick's price: an extended cost of the pick's honor and arena points that asks
// for no items, in stock; the row count when there is none
uint32 PickRow(Creature* vendor, ItemTemplate const* proto, LoadoutRules::BuyChoice const& choice,
               ItemExtendedCostEntry const*& cost)
{
    VendorItemData const* rows = vendor->GetVendorItems();
    uint32 const count = rows ? rows->GetItemCount() : 0;
    for (uint32 at = 0; at < count; ++at)
    {
        VendorItem const* row = rows->GetItem(at);
        ItemExtendedCostEntry const* each = row && row->item == proto->ItemId && row->ExtendedCost
                                                ? sItemExtendedCostStore.LookupEntry(row->ExtendedCost)
                                                : nullptr;
        if (!each || each->reqhonorpoints != choice.cost.honor || each->reqarenapoints != choice.cost.arenaPoints)
            continue;

        bool asksItems = false;
        for (uint8 i = 0; i < MAX_ITEM_EXTENDED_COST_REQUIREMENTS; ++i)
            asksItems = asksItems || each->reqitem[i];
        if (asksItems || (row->maxcount && vendor->GetVendorItemCurrentCount(row) < proto->BuyCount))
            continue;

        cost = each;
        return at;
    }
    return count;
}

// A random bot the server sends to battlegrounds, from the level of the first one (BGJoinAction::isUseful)
bool PlaysBattlegrounds(Player* bot)
{
    return sPlayerbotAIConfig.RandomBotJoinBG && bot->GetLevel() >= 10 && sRandomPlayerbotMgr.IsRandomBot(bot);
}

// World thread: the purchase and the store move of QueuePurchase
void Purchase(Player* bot, ObjectGuid vendorGuid, LoadoutRules::BuyChoice const& choice)
{
    PLAYERBOT_CHECK_WORLD_THREAD("Loadout::Purchase");
    auto const skip = [bot, &choice](char const* reason)
    {
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip", reason,
                           static_cast<float>(choice.cost.honor),
                           {{"honor", static_cast<float>(bot->GetHonorPoints())},
                            {"arena", static_cast<float>(bot->GetArenaPoints())},
                            {"gold", static_cast<float>(bot->GetMoney())}},
                           choice.entry);
    };
    Creature* vendor = ObjectAccessor::GetCreature(*bot, vendorGuid);
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(choice.entry);
    if (!vendor || !proto)
    {
        skip("pvp_no_vendor");
        return;
    }

    // Only a bot in its PvE gear has the PvP set in the store: a worn PvP set is the swap's (WLO5b)
    if (LoadoutStore::WearsPvpSet(bot->GetGUID().GetCounter()))
    {
        skip("pvp_set_worn");
        return;
    }

    // The key holds the item already: a second queue of the same pick (a visit's needs read before the first
    // purchase ran, a second PvP vendor stop on the trip) buys nothing
    if (Item const* held = LoadoutStore::StoredItem(bot, LoadoutStoreRules::PVP_SET, choice.slot);
        held && held->GetEntry() == choice.entry)
    {
        skip("pvp_owned");
        return;
    }

    ItemExtendedCostEntry const* cost = nullptr;
    uint32 const row = PickRow(vendor, proto, choice, cost);
    if (!cost)
    {
        skip("pvp_not_sold");
        return;
    }

    // The core's tests (BuyAction::CanAfford's) before the purchase, so a refusal has its reason
    if (bot->GetHonorPoints() < cost->reqhonorpoints || bot->GetArenaPoints() < cost->reqarenapoints)
    {
        skip("pvp_currency");
        return;
    }
    if (bot->GetMaxPersonalArenaRatingRequirement(cost->reqarenaslot) < cost->reqpersonalarenarating)
    {
        skip("pvp_rating");
        return;
    }
    uint32 const price = BuyPriceRules::GoldCharged(proto->BuyPrice, bot->GetReputationPriceDiscount(vendor), true,
                                                    proto->HasFlag2(ITEM_FLAG2_DONT_IGNORE_BUY_PRICE));
    if (bot->GetMoney() < price)
    {
        skip("pvp_gold");
        return;
    }

    // Room for the bought item, and for the replaced one when the key holds one
    uint8 const key = choice.slot;
    bool const replaces = LoadoutStore::RowItem(bot, LoadoutStoreRules::PVP_SET, key) != 0;
    if (WorldTravel::FreeGeneralSlots(bot) < (replaces ? 2u : 1u))
    {
        skip("pvp_bags");
        return;
    }

    std::vector<uint32> const before = BagGuidsOf(bot, choice.entry);
    uint32 const honorBefore = bot->GetHonorPoints();
    uint32 const arenaBefore = bot->GetArenaPoints();
    uint32 const moneyBefore = bot->GetMoney();
    bot->BuyItemFromVendorSlot(vendor->GetGUID(), row, choice.entry, 1, NULL_BAG, NULL_SLOT);
    uint32 bought = 0;
    for (uint32 guid : BagGuidsOf(bot, choice.entry))
        if (std::find(before.begin(), before.end(), guid) == before.end())
            bought = guid;
    if (!bought)
    {
        skip("pvp_refused");
        return;
    }

    uint32 const paidHonor = honorBefore > bot->GetHonorPoints() ? honorBefore - bot->GetHonorPoints() : 0;
    uint32 const paidArena = arenaBefore > bot->GetArenaPoints() ? arenaBefore - bot->GetArenaPoints() : 0;
    uint32 const paidGold = moneyBefore > bot->GetMoney() ? moneyBefore - bot->GetMoney() : 0;
    // The key's set-1 item into the bags first, then the bought one into the set: two batches
    // (LoadoutStoreRules::OneBatchReplaces). The replaced item stays the bot's: worn in PvE or sold by worth later
    if (replaces)
        if (std::string const out = LoadoutStore::PutInBags(bot, LoadoutStoreRules::PVP_SET, key); !out.empty())
        {
            LOG_WARN("playerbots", "Loadout buy: {} key {} not freed for item {}: {}", bot->GetName(), key,
                     choice.entry, out);
            skip("pvp_replace_refused");
            return;
        }
    if (std::string const in = LoadoutStore::TakeFromBags(bot, bought, LoadoutStoreRules::PVP_SET, key); !in.empty())
    {
        LOG_WARN("playerbots", "Loadout buy: {} item {} ({}) not stored under key {}: {}", bot->GetName(), choice.entry,
                 bought, key, in);
        skip("pvp_store_refused");
        return;
    }

    LoadoutStore::NotePvpStored(bot, choice.entry, LoadoutStore::PvpStoredBy::Purchase);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "buy", "pvp_gear", static_cast<float>(paidGold),
                       {{"honor", static_cast<float>(paidHonor)},
                        {"arena", static_cast<float>(paidArena)},
                        {"slot", static_cast<float>(key)}},
                       choice.entry);
    RefreshBuyPick(bot);
}

// The world-thread operation of QueuePurchase (as LoadoutSwapOperation)
class PvpPurchaseOperation : public PlayerbotOperation
{
public:
    PvpPurchaseOperation(ObjectGuid botGuid, ObjectGuid vendorGuid, LoadoutRules::BuyChoice const& choice)
        : m_botGuid(botGuid), m_vendorGuid(vendorGuid), m_choice(choice)
    {
    }

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindConnectedPlayer(m_botGuid);
        if (!bot || !bot->IsInWorld())
            return false;

        Purchase(bot, m_vendorGuid, m_choice);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    std::string GetName() const override { return "LoadoutPvpPurchase"; }

    bool IsValid() const override { return ObjectAccessor::FindConnectedPlayer(m_botGuid) != nullptr; }

private:
    ObjectGuid m_botGuid;
    ObjectGuid m_vendorGuid;
    LoadoutRules::BuyChoice m_choice;
};
}  // namespace

std::vector<LoadoutRules::BuyChoice> PicksFor(Player* bot, std::array<SetEntry, LoadoutStoreRules::SLOTS> const& set,
                                              LoadoutRules::BuyCost const& purse, bool atVendors,
                                              std::vector<uint32> const& refused)
{
    PLAYERBOT_CHECK_WORLD_THREAD("Loadout::PicksFor");
    PvpCatalogue const& mgr = PvpCatalogue::Instance();
    if (!mgr.IsLoaded() || (!purse.honor && !purse.arenaPoints))
        return {};

    StatsWeightCalculator calc(bot);
    calc.SetUpForEquipCompare();
    calc.SetPvpSpec(true);
    LoadoutRules::BuyBot state;
    for (uint8 slot = 0; slot < LoadoutStoreRules::SLOTS; ++slot)
        if (ItemTemplate const* proto = set[slot].entry ? sObjectMgr->GetItemTemplate(set[slot].entry) : nullptr)
        {
            float const worth = set[slot].item ? calc.CalculatePiece(set[slot].item, slot)
                                               : calc.CalculateItem(set[slot].entry, set[slot].randomProperty, slot);
            state.set[slot] = {set[slot].entry, uint8(proto->InventoryType),
                               AmmoFit::Disarms(bot, proto) ? 0.0f : worth, PvpCatalogue::BreaksControl(proto)};
        }

    // The vendors: the spawns that trade with the bot; without the index (before its build) the pick names none
    std::vector<LoadoutRules::VendorSpawn> spawns;
    std::vector<uint32> spawnFactions;
    Planner::PlannerIndexes const* indexes = atVendors ? PvpVendorSpawns() : nullptr;
    if (indexes)
        for (uint32 index : pvpSpawns)
        {
            Planner::Service const& service = indexes->services[index];
            spawns.push_back({service.entry, service.mapId, service.x, service.y, service.z,
                              Planner::Usable(bot, service.factionTemplate, service.zoneId)});
            spawnFactions.push_back(service.factionTemplate);
        }

    state.wallet = purse;
    state.level = uint8(bot->GetLevel());
    state.rating = bot->GetMaxPersonalArenaRatingRequirement(0);
    state.openTier = uint8(std::max<size_t>(mgr.TierCount(), 1) - 1);
    state.canDualWield = bot->CanDualWield();
    state.titanGrip = bot->CanTitanGrip();
    std::vector<LoadoutRules::BuyOffer> offers;
    std::vector<uint32> factions;
    mgr.ForLevel(
        bot->GetLevel(),
        [&](PvpCatalogue::CatalogueItem const& item)
        {
            // The cheap filters first: only what the wallet, the level and the rating allow is scored; marks
            // (items) are not priced here
            if (item.TokenCost || (!item.Honor && !item.ArenaPoints) || item.Honor > state.wallet.honor ||
                item.ArenaPoints > state.wallet.arenaPoints || item.Rating > state.rating)
                return;

            if (std::find(refused.begin(), refused.end(), item.Entry) != refused.end())
                return;

            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item.Entry);
            if (!proto || proto->RequiredLevel > state.level || !mgr.CanWear(bot, item) || AmmoFit::Disarms(bot, proto))
                return;

            // The nearest vendor that sells it at this price and trades with the bot; none: not offered
            float discount = 1.0f;
            uint32 vendor = 0;
            if (indexes)
            {
                size_t const at =
                    LoadoutRules::ChooseVendor(spawns, mgr.VendorsOf(item.Entry), bot->GetMapId(), bot->GetPositionX(),
                                               bot->GetPositionY(), bot->GetPositionZ());
                if (at == LoadoutRules::NO_VENDOR)
                    return;

                vendor = spawns[at].entry;
                if (FactionTemplateEntry const* faction = sFactionTemplateStore.LookupEntry(spawnFactions[at]))
                    discount = bot->GetReputationPriceDiscount(faction);
            }

            LoadoutRules::BuyOffer offer;
            offer.entry = item.Entry;
            offer.invType = item.InventoryType;
            offer.score = calc.CalculateItem(item.Entry, 0, -1);
            offer.cost.honor = item.Honor;
            offer.cost.arenaPoints = item.ArenaPoints;
            // The core's gold price at that vendor (with its reputation discount)
            offer.cost.gold = !atVendors
                                  ? 0
                                  : BuyPriceRules::GoldCharged(proto->BuyPrice, discount, true,
                                                               proto->HasFlag2(ITEM_FLAG2_DONT_IGNORE_BUY_PRICE));
            offer.vendor = vendor;
            offer.arenaRating = item.Rating;
            offer.reqLevel = proto->RequiredLevel;
            offer.nextLevel = atVendors ? mgr.NextLevel(bot, item) : 0;
            offer.repFaction = proto->RequiredReputationFaction;
            offer.repRank = int(proto->RequiredReputationRank);
            offer.unique = proto->HasFlag(ITEM_FLAG_UNIQUE_EQUIPPABLE) || proto->MaxCount == 1;
            offer.offHandGrip =
                proto->SubClass != ITEM_SUBCLASS_WEAPON_POLEARM && proto->SubClass != ITEM_SUBCLASS_WEAPON_STAFF;
            offer.ccBreak = item.CcBreak;
            offer.tier = item.Tier;
            offers.push_back(offer);
            if (offer.repFaction)
                factions.push_back(offer.repFaction);
        });

    for (uint32 faction : factions)
        state.reputation.push_back({faction, int(bot->GetReputationRank(faction))});

    return LoadoutRules::PickBuys(state, offers).picks;
}

void RefreshBuyPick(Player* bot)
{
    PLAYERBOT_CHECK_WORLD_THREAD("Loadout::RefreshBuyPick");
    uint32 const guid = bot->GetGUID().GetCounter();
    std::vector<LoadoutRules::BuyChoice> chosen;
    PvpCatalogue const& mgr = PvpCatalogue::Instance();
    std::array<Item*, LoadoutStoreRules::SLOTS> setItems{};
    bool hasSet = false;
    LoadoutRules::SetWish wish;
    wish.arenaTeam = bot->GetArenaTeamId(ARENA_SLOT_2v2) || bot->GetArenaTeamId(ARENA_SLOT_3v3) ||
                     bot->GetArenaTeamId(ARENA_SLOT_5v5);
    wish.battlegrounds = PlaysBattlegrounds(bot);
    // Loadouts WLO7: where the ladder grants, a ladder bot's PvP set is the ladder's: no vendor pick
    bool const vendorBuys =
        LoadoutGrantRules::BuysAtVendor(PvpTestShop::Instance().GrantsPvpSet(), PvpCatalogue::IsLadderBot(bot));
    if (vendorBuys && mgr.IsLoaded())
    {
        for (uint8 slot = 0; slot < LoadoutStoreRules::SLOTS; ++slot)
        {
            setItems[slot] = SetItemOf(bot, slot);
            wish.hasPiece = wish.hasPiece || setItems[slot];
        }
        hasSet = LoadoutRules::WantsSet(wish);
    }

    std::vector<SetPiece> pieces;
    for (Item* item : setItems)
        if (item)
            pieces.push_back({item->GetTemplate()->InventoryType, item->GetTemplate()->ItemLevel});

    if (hasSet)
    {
        LoadoutRules::BuyCost purse;
        purse.honor = bot->GetHonorPoints();
        purse.arenaPoints = bot->GetArenaPoints();
        purse.gold = uint32(std::min<uint64>(bot->GetMoney(), UINT32_MAX));
        std::array<SetEntry, LoadoutStoreRules::SLOTS> set{};
        for (uint8 slot = 0; slot < LoadoutStoreRules::SLOTS; ++slot)
            // What the bot wears there until the set has a piece for the slot
            if (Item* item = setItems[slot] ? setItems[slot] : bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                set[slot] = {item->GetEntry(), item->GetItemRandomPropertyId(), item};

        chosen = PicksFor(bot, set, purse, true);
    }

    std::lock_guard<std::mutex> lock(picksLock);
    if (chosen.empty())
        picks.erase(guid);
    else
        picks[guid] = std::move(chosen);
    if (hasSet)
        honorSets[guid] = std::move(pieces);
    else
        honorSets.erase(guid);
}

std::optional<std::vector<SetPiece>> HonorSetOf(uint32_t guid)
{
    std::lock_guard<std::mutex> lock(picksLock);
    auto const found = honorSets.find(guid);
    return found == honorSets.end() ? std::nullopt : std::optional<std::vector<SetPiece>>(found->second);
}

std::vector<LoadoutRules::BuyChoice> BuyPickOf(uint32_t guid)
{
    std::lock_guard<std::mutex> lock(picksLock);
    auto const found = picks.find(guid);
    return found == picks.end() ? std::vector<LoadoutRules::BuyChoice>() : found->second;
}

void UpdateBuyPicks(uint32 diff)
{
    sinceFill += diff;
    if (pickQueue.empty())
    {
        if (sinceFill < PICK_REFRESH_MS)
            return;

        sinceFill = 0;
        for (auto it = sRandomPlayerbotMgr.GetPlayerBotsBegin(); it != sRandomPlayerbotMgr.GetPlayerBotsEnd(); ++it)
            pickQueue.push_back(it->first);
    }

    for (size_t done = 0; done < PICKS_PER_TICK && !pickQueue.empty(); ++done)
    {
        Player* bot = ObjectAccessor::FindPlayer(pickQueue.front());
        pickQueue.pop_front();
        if (bot && bot->IsInWorld())
        {
            RefreshBuyPick(bot);
            GlyphReader::Refresh(bot);
        }
    }
}

void ForgetBuyPick(uint32_t guid)
{
    std::lock_guard<std::mutex> lock(picksLock);
    picks.erase(guid);
}

void QueuePurchase(Player* bot, ObjectGuid vendor, LoadoutRules::BuyChoice const& choice)
{
    PlayerbotWorldThreadProcessor::instance().QueueOperation(
        std::make_unique<PvpPurchaseOperation>(bot->GetGUID(), vendor, choice));
}

PvpGrant GrantPvpSet(Player* bot, std::array<uint32_t, LoadoutStoreRules::SLOTS> const& wanted)
{
    PLAYERBOT_CHECK_WORLD_THREAD("Loadout::GrantPvpSet");
    using LoadoutGrantRules::SlotAction;
    uint8 const set = LoadoutStoreRules::PVP_SET;
    std::array<uint32_t, LoadoutStoreRules::SLOTS> stored{};
    for (uint8 key : LoadoutStore::StoredSlots(bot, set))
        if (Item const* item = LoadoutStore::StoredItem(bot, set, key))
            stored[key] = item->GetEntry();

    PvpGrant grant;
    for (uint8 key = 0; key < LoadoutStoreRules::SLOTS; ++key)
        if (stored[key] && stored[key] == wanted[key])
            ++grant.kept;

    auto const refuse = [&grant](uint8 key, std::string const& why)
    { grant.refused += (grant.refused.empty() ? "" : ",") + std::to_string(key) + ":" + why; };

    // First every stored item that goes (a replace's too), in one batch; then the new ones in another
    std::vector<LoadoutGrantRules::SlotPlan> plan = LoadoutGrantRules::PlanOf(stored, wanted);
    {
        LoadoutStore::Batch batch(bot);
        for (LoadoutGrantRules::SlotPlan& step : plan)
        {
            if (step.action != SlotAction::Replace && step.action != SlotAction::Discard)
                continue;

            std::string const refusal = LoadoutStore::Discard(bot, set, step.key, &batch);
            if (!refusal.empty())
            {
                refuse(step.key, refusal);
                step.action = SlotAction::Keep;  // its item stays: nothing is added on top
            }
            else if (step.action == SlotAction::Discard)
                ++grant.discarded;
        }
        batch.Commit();
    }

    // The set as it will be: the stored items and the new ones, enchanted and gemmed together before the new are stored
    PlayerbotFactory::Pieces pieces{};
    bool bare = true;
    for (uint8 key = 0; key < LoadoutStoreRules::SLOTS; ++key)
        if (Item* item = LoadoutStore::StoredItem(bot, set, key))
        {
            pieces[key] = item;
            bare = bare && !item->GetEnchantmentId(PERM_ENCHANTMENT_SLOT);
        }
    bool changed = grant.discarded > 0;
    for (LoadoutGrantRules::SlotPlan const& step : plan)
        if (step.action == SlotAction::Add || step.action == SlotAction::Replace)
        {
            pieces[step.key] = Item::CreateItem(step.entry, 1, bot);
            changed = true;
        }
    if (changed || bare)
    {
        // The weights the set's pieces are chosen and worn by (StateOf in LoadoutSwap.cpp): not the overflow of hit
        // and expertise, which reads what is worn now
        StatsWeightCalculator calculator(bot);
        calculator.SetUpForEquipCompare();
        calculator.SetPvpSpec(true);
        PlayerbotFactory::Upgrades const done = PlayerbotFactory::EnchantAndGem(bot, pieces, calculator);
        grant.enchants = done.enchants;
        grant.gems = done.gems;
        grant.inactive = done.inactive;
    }

    std::vector<uint32> added;
    {
        LoadoutStore::Batch batch(bot);
        for (uint8 key : LoadoutStore::StoredSlots(bot, set))
            if (pieces[key] && pieces[key]->GetState() == ITEM_CHANGED)
                LoadoutStore::SaveItem(bot, set, key, &batch);

        for (LoadoutGrantRules::SlotPlan const& step : plan)
        {
            if (step.action != SlotAction::Add && step.action != SlotAction::Replace)
                continue;

            Item* const item = pieces[step.key];
            std::string const refusal =
                item ? LoadoutStore::Add(bot, set, step.key, item, &batch) : std::string("not created");
            if (refusal.empty())
            {
                ++(step.action == SlotAction::Add ? grant.added : grant.replaced);
                added.push_back(step.entry);
                continue;
            }

            refuse(step.key, refusal);
            if (item)
            {
                item->RemoveFromUpdateQueueOf(bot);
                delete item;
            }
        }
        batch.Commit();
    }

    for (uint32 entry : added)
        LoadoutStore::NotePvpStored(bot, entry, LoadoutStore::PvpStoredBy::Fixture);

    for (uint8 key : LoadoutStore::StoredSlots(bot, set))
        if (Item const* item = LoadoutStore::StoredItem(bot, set, key))
        {
            grant.slots +=
                (grant.slots.empty() ? "" : ",") + std::to_string(key) + ":" + std::to_string(item->GetEntry());
            ++grant.held;
        }

    return grant;
}
}  // namespace Loadout
