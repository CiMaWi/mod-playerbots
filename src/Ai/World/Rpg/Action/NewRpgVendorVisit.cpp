/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <memory>
#include <variant>
#include <vector>

#include "BankMailState.h"
#include "BotMotion.h"
#include "Creature.h"
#include "ErrandTasks.h"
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
#include "PlannerIndexes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "SellAction.h"
#include "Upkeep.h"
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
}  // namespace NewRpgInternal

namespace BankMail
{
namespace
{
ObjectGuid FindVendor(Player* bot, VisitState const& visit)
{
    Creature* found =
        bot->FindNearestCreature(visit.entry, WorldTravel::STOP_JOIN_YARDS + NewRpgErrandsAction::VENDOR_SEARCH_YARDS);
    // A vendor that walks a path is found by its spawn wherever it walks (NR9) and approached
    if (!found)
        found = NewRpgInternal::SpawnedVendor(bot, WorldPosition(visit.mapId, visit.x, visit.y, visit.z), visit.entry);
    return found ? found->GetGUID() : ObjectGuid();
}

WorldObject const* ResolveVendor(Player* bot, ObjectGuid object)
{
    Creature const* vendor = ObjectAccessor::GetCreature(*bot, object);
    return vendor && vendor->IsAlive() ? vendor : nullptr;
}

bool VendorInReach(Player* bot, WorldObject const& vendor, float& /*range*/)
{
    return bot->IsWithinDistInMap(&vendor, INTERACTION_DISTANCE);
}

// The one act of the visit: the use sample, the sale, the spare bag, the repair, the buy list, the stock
VisitTurn ShopVendor(PlayerbotAI* botAI, Player* bot)
{
    using namespace NewRpgInternal;
    using WorldTravel::ErrandStep;
    using WorldTravel::ErrandTask;

    auto* data = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
    if (!data || data->stop >= data->stops.size())
        return {VisitNext::End, VisitEnd::Reset};
    NewRpgInfo::ErrandStop& stop = data->stops[data->stop];
    Creature* vendor = ObjectAccessor::GetCreature(*bot, botAI->bankMail.visit.object);
    if (!vendor)
        return {VisitNext::End, VisitEnd::NoSpot};

    // There, the walk's last move ends first; then the bot sells as it stands
    LastMovement& lastMove = botAI->GetAiObjectContext()->GetValue<LastMovement&>("last movement")->Get();
    if (BotMotion::WaitsForLast(botAI, lastMove, MovementPriority::MOVEMENT_NORMAL))
        return {};

    // The use measure before anything changes the bags, then sell by worth, repair and the buy list (VendorBuyRules.h).
    // Only a test's order (`route start`) brings a bot here that does not keep its possessions: it buys nothing
    bool const shopping = BuysAtVendors(botAI);
    WorldTravel::SlotMeasure& measure =
        botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet();
    if (shopping)
        UpkeepNeeds::SampleUse(measure, VendorStockLevels(botAI), bot->getClass(), bot->GetLevel(), getMSTime());
    // NQ23: what the sale will keep though marked for sale, to see what a bag errand cannot sell
    if (!data->keptLogged)
    {
        data->keptLogged = true;
        for (VendorSale::Kept const& kept : SellAction(botAI).ReadSale().kept)
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "sell", WorldTravel::SaleKeepWord(kept.why),
                               kept.count, {}, kept.entry);
    }
    // At the vendor it stands at (WR30: a scan of the nearest npcs filters by line of sight, which a tall bot
    // on Thurman Mullby's spot lacked, so its sale failed silently while the shop step reached him)
    botAI->DoSpecificAction("sell", Event("sell", vendor->GetGUID()), true);
    // A bag bought earlier may lie inside the bag it should replace, where the swap always fails
    if (WorldTravel::MoveSpareBagToBackpack(bot, ItemUsageValue::SmallestBagSize(bot)))
        botAI->DoSpecificAction("equip upgrades packet action");

    // "can repair" wants the whole repair within the money kept for it; gear that wants a repair (NQ29: wanted
    // rides on this stop) gets what the gold pays
    bool repaired = false;
    WorldTravel::NeedLevel const repairLevel =
        vendor->HasNpcFlag(UNIT_NPC_FLAG_REPAIR) ? WorldTravel::RepairLevelOf(bot) : WorldTravel::NeedLevel::None;
    if (vendor->HasNpcFlag(UNIT_NPC_FLAG_REPAIR) && (botAI->GetAiObjectContext()->GetValue<bool>("can repair")->Get() ||
                                                     repairLevel >= WorldTravel::NeedLevel::Wanted))
    {
        uint32 const moneyBefore = bot->GetMoney();
        Planner::GearWear const wearBefore = Planner::ReadGearWear(bot);
        bool const found = botAI->DoSpecificAction("repair", Event("repair", vendor->GetGUID()), true);
        repaired = true;
        if (bot->GetMoney() < moneyBefore)
            Planner::NoteErrandGot(botAI, Planner::Goals::ErrandPurpose::Repair);
        // NR1 group C (bots beside the repairer that paid nothing): what the repair found and paid, once per stop
        Planner::GearWear const wearAfter = Planner::ReadGearWear(bot);
        LOG_DEBUG("playerbots",
                  "[Errand] {} repair at {} ({}) found {} money {} -> {} broken {} -> {} lowest {}% -> {}% "
                  "can_repair {} level {}",
                  bot->GetName(), vendor->GetEntry(), vendor->GetGUID().ToString(), found, moneyBefore, bot->GetMoney(),
                  wearBefore.broken, wearAfter.broken, wearBefore.lowestPercent, wearAfter.lowestPercent,
                  botAI->GetAiObjectContext()->GetValue<bool>("can repair")->Get(),
                  WorldTravel::NeedLevelWord(repairLevel));
    }

    if (shopping)
    {
        auto const mount =
            std::find_if(stop.tasks.begin(), stop.tasks.end(), [](ErrandTask const& each)
                         { return each.Step == ErrandStep::Vendor && each.Kind == WorldTravel::ErrandKind::Ride; });
        BuyAtVendor(botAI, vendor, repaired, mount == stop.tasks.end() ? 0 : mount->Id);
        UpkeepNeeds::NoteStock(measure, VendorStockLevels(botAI), getMSTime());
    }
    return {VisitNext::End, VisitEnd::Done};
}

bool WriteVendorEnd(PlayerbotAI* botAI, Player* bot, VisitState const& visit, VisitEnd end)
{
    char const* const word = end == VisitEnd::NoSpot ? WorldTravel::VendorPassedWord(!visit.object.IsEmpty(), false)
                                                     : VisitEndWord(VisitKind::Vendor, end);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "vendor", word, 0.0f, {}, visit.entry);
    NewRpgInternal::EndStopVisit(botAI, end, end == VisitEnd::Done);
    return false;
}

constexpr VisitKindRow VENDOR_VISIT{
    .startWord = "vendor",
    .searchYards = WorldTravel::STOP_JOIN_YARDS + NewRpgErrandsAction::VENDOR_SEARCH_YARDS,
    .missing = VisitEnd::NoSpot,
    .limitSeconds = &ErrandVisitSeconds,
    .find = &FindVendor,
    .resolve = &ResolveVendor,
    .reach = &VendorInReach,
    .approach = nullptr,
    .awaited = nullptr,
    .act = &ShopVendor,
    .end = &WriteVendorEnd};
}  // namespace

VisitKindRow const& VendorVisitRow() { return VENDOR_VISIT; }
}  // namespace BankMail
