/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <cmath>
#include <memory>
#include <variant>
#include <vector>

#include "BankMailState.h"
#include "BotMotion.h"
#include "Creature.h"
#include "ErrandTasks.h"
#include "EventLog.h"
#include "InventorySlots.h"
#include "ItemUsageValue.h"
#include "LastMovementValue.h"
#include "Log.h"
#include "Map.h"
#include "NewRpgAction.h"
#include "NewRpgErrandInternal.h"
#include "NewRpgInfo.h"
#include "NewRpgTriggers.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "ObjectiveTokens.h"
#include "PlannerIndexes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "SellAction.h"
#include "Upkeep.h"
#include "UpkeepIndex.h"
#include "UpkeepNeedRules.h"
#include "UpkeepRules.h"
#include "Visit.h"
#include "WorldLog.h"
#include "WorldTravelRules.h"

// The errand stop's vendor visit (the visit kind `vendor`, Visit.h) and what only it needs
namespace NewRpgInternal
{
// NR9 (NR8: Felika walks her path up to 229 yd from her spawn, past the near search): the stop's vendor by its indexed
// spawn at the stop's place, wherever it walks on the bot's map (a creature the map has loaded); nullptr when the index
// is not ready, the stop is no indexed vendor's spawn or the creature is not in the world. Once per stop, on arrival
Creature* SpawnedVendor(Player* bot, WorldPosition const& place, uint32 entry)
{
    std::shared_ptr<Planner::PlannerIndexes const> const indexes =
        Planner::IndexesReady() ? Planner::Indexes() : nullptr;
    if (!indexes || place.GetMapId() != bot->GetMapId())
        return nullptr;
    std::vector<Planner::Nearby> const spawns = indexes->NearestWhere(
        Planner::ServiceKind::Vendor, place.GetMapId(), place.GetPositionX(), place.GetPositionY(),
        place.GetPositionZ(), 1, [entry](Planner::Service const& service)
        { return service.entry == entry && service.spawnId; }, WorldTravel::STOP_JOIN_YARDS);
    if (spawns.empty())
        return nullptr;
    std::vector<Creature*> creatures;
    bot->GetMap()->GetCreaturesBySpawnId(indexes->services[spawns[0].index].spawnId, creatures);
    for (Creature* creature : creatures)
        if (creature && creature->IsInWorld())
            return creature;
    return nullptr;
}

// The planner's bag purchase at the vendor (Planner::OrderedBag): the bag its plan weighed is bought here, not by the
// generic buy's own worth test, which judges by the trigger's slot measure and may refuse what the plan chose (WT63c,
// lab14 seed 75779019: a trip to the planner's bag vendor sold and bought no bag). A test bot logs the outcome word
void BuyOrderedBag(PlayerbotAI* botAI, Creature* vendor, uint64 reserve)
{
    Player* bot = botAI->GetBot();
    uint32 const item = Planner::OrderedBag(botAI);
    ItemTemplate const* proto = item ? sObjectMgr->GetItemTemplate(item) : nullptr;
    VendorItemData const* items = vendor->GetVendorItems();
    uint32 slot = 0;
    while (proto && items && slot < items->GetItemCount() && items->GetItem(slot)->item != item)
        ++slot;
    uint32 const price = proto ? uint32(std::floor(proto->BuyPrice * bot->GetReputationPriceDiscount(vendor))) : 0;
    char const* word = "bought";
    if (!item)
        word = "no_order";
    else if (!proto || !items || slot >= items->GetItemCount())
        word = "vendor_lacks";
    else if (!WorldTravel::BagBuyAllowed(bot->GetMoney(), price, reserve))
    {
        word = "reserve";
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "bag", word, static_cast<float>(price),
                           {{"money", static_cast<float>(bot->GetMoney())}, {"reserve", static_cast<float>(reserve)}});
    }
    else
    {
        uint32 const before = bot->GetItemCount(item, false);
        bot->BuyItemFromVendorSlot(vendor->GetGUID(), slot, item, 1, NULL_BAG, NULL_SLOT);
        if (bot->GetItemCount(item, false) > before)
        {
            EventLog::Emit(bot, EventLog::EventType::Inventory, "bag_bought", item, price);
            WorldLog::Decision(
                bot, WorldLogFormat::DecisionKind::Upkeep, "bag", "bought", static_cast<float>(price),
                {{"money_after", static_cast<float>(bot->GetMoney())}, {"reserve", static_cast<float>(reserve)}});
            Planner::NoteErrandGot(botAI, Planner::Goals::ErrandPurpose::Bag);
            botAI->DoSpecificAction("equip upgrades packet action");
        }
        else
            word = "refused";  // the core's refusal: no free slot, a stock sold out
    }
    if (botAI->testConstraints)
        LOG_INFO("playerbots", "[Probe] {} bag buy {} item {} vendor {} price {} money {}", bot->GetName(), word, item,
                 vendor->GetEntry(), price, bot->GetMoney());
}
}  // namespace NewRpgInternal
