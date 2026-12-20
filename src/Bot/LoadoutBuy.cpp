/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "LoadoutBuy.h"

#include <mutex>
#include <unordered_map>

#include "BuyPriceRules.h"
#include "Item.h"
#include "LoadoutStore.h"
#include "LoadoutStoreRules.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PvpGearMgr.h"
#include "StatsWeightCalculator.h"

namespace Loadout
{
namespace
{
std::mutex picksLock;
std::unordered_map<uint32, std::vector<LoadoutRules::BuyChoice>> picks;

// The bot's PvP set: the store's set-1 items by slot, a worn PvP item (set-3 marker) in its slot
Item* SetItemOf(Player* bot, uint8 slot)
{
    if (Item* stored = LoadoutStore::StoredItem(bot, LoadoutStoreRules::PVP_SET, slot))
        return stored;

    Item* worn = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
    uint32 const marked = LoadoutStore::RowItem(bot, LoadoutStoreRules::PVP_WORN_SET, slot);
    return worn && marked && worn->GetGUID().GetCounter() == marked ? worn : nullptr;
}
}  // namespace

void RefreshBuyPick(Player* bot)
{
    uint32 const guid = bot->GetGUID().GetCounter();
    std::vector<LoadoutRules::BuyChoice> chosen;
    PvpGearMgr& mgr = PvpGearMgr::Instance();
    if (mgr.IsLoaded() && mgr.TierCount() && (bot->GetHonorPoints() || bot->GetArenaPoints()))
    {
        StatsWeightCalculator calc(bot);
        calc.SetUpForEquipCompare();
        calc.SetPvpSpec(true);
        LoadoutRules::BuyBot state;
        bool hasSet = false;
        for (uint8 slot = 0; slot < LoadoutStoreRules::SLOTS; ++slot)
            if (Item* item = SetItemOf(bot, slot))
            {
                hasSet = true;
                state.set[slot] = {item->GetEntry(), uint8(item->GetTemplate()->InventoryType),
                                   calc.CalculateItem(item->GetEntry(), item->GetItemRandomPropertyId(), slot)};
            }

        if (hasSet)
        {
            state.wallet.honor = bot->GetHonorPoints();
            state.wallet.arenaPoints = bot->GetArenaPoints();
            state.wallet.gold = uint32(std::min<uint64>(bot->GetMoney(), UINT32_MAX));
            state.level = uint8(bot->GetLevel());
            state.rating = bot->GetMaxPersonalArenaRatingRequirement(0);
            state.openTier = uint8(mgr.TierCount() - 1);
            state.canDualWield = bot->CanDualWield();
            state.titanGrip = bot->CanTitanGrip();
            std::vector<LoadoutRules::BuyOffer> offers;
            std::vector<uint32> factions;
            for (size_t tier = 0; tier < mgr.TierCount(); ++tier)
                for (PvpGearMgr::CatalogueItem const& item : mgr.TierItems(tier))
                {
                    // The cheap filters first: only what the wallet, the level and the rating allow is scored; marks
                    // (items) are not priced here
                    if (item.TokenCost || (!item.Honor && !item.ArenaPoints) || item.Honor > state.wallet.honor ||
                        item.ArenaPoints > state.wallet.arenaPoints || item.Rating > state.rating)
                        continue;

                    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item.Entry);
                    if (!proto || proto->RequiredLevel > state.level || !mgr.CanWear(bot, item))
                        continue;

                    LoadoutRules::BuyOffer offer;
                    offer.entry = item.Entry;
                    offer.invType = item.InventoryType;
                    offer.score = calc.CalculateItem(item.Entry, 0, -1);
                    offer.cost.honor = item.Honor;
                    offer.cost.arenaPoints = item.ArenaPoints;
                    // The vendor's reputation discount is left out: the price is the full one
                    offer.cost.gold = BuyPriceRules::GoldCharged(proto->BuyPrice, 1.0f, true,
                                                                 proto->HasFlag2(ITEM_FLAG2_DONT_IGNORE_BUY_PRICE));
                    offer.arenaRating = item.Rating;
                    offer.reqLevel = proto->RequiredLevel;
                    offer.repFaction = proto->RequiredReputationFaction;
                    offer.repRank = int(proto->RequiredReputationRank);
                    offer.unique = proto->HasFlag(ITEM_FLAG_UNIQUE_EQUIPPABLE);
                    offer.tier = item.Tier;
                    offers.push_back(offer);
                    if (offer.repFaction)
                        factions.push_back(offer.repFaction);
                }

            for (uint32 faction : factions)
                state.reputation.push_back({faction, int(bot->GetReputationRank(faction))});

            chosen = LoadoutRules::PickBuys(state, offers).picks;
        }
    }

    std::lock_guard<std::mutex> lock(picksLock);
    if (chosen.empty())
        picks.erase(guid);
    else
        picks[guid] = std::move(chosen);
}

std::vector<LoadoutRules::BuyChoice> BuyPickOf(uint32_t guid)
{
    std::lock_guard<std::mutex> lock(picksLock);
    auto const found = picks.find(guid);
    return found == picks.end() ? std::vector<LoadoutRules::BuyChoice>() : found->second;
}
}  // namespace Loadout
