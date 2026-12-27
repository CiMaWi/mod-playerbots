/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <cmath>
#include <list>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

#include "AuctionVisit.h"
#include "BankMailState.h"
#include "BankRulesInput.h"
#include "BankVisit.h"
#include "BotTravel.h"
#include "CellImpl.h"
#include "CraftVisit.h"
#include "Creature.h"
#include "DBCStores.h"
#include "ErrandRules.h"
#include "ErrandTasks.h"
#include "EventLog.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "GuildBankVisit.h"
#include "GuildOrderBoard.h"
#include "InventorySlots.h"
#include "ItemUsageValue.h"
#include "ItemWorthRules.h"
#include "Log.h"
#include "MailVisit.h"
#include "Map.h"
#include "ModelIgnoreFlags.h"
#include "NewRpgAction.h"
#include "NewRpgErrandInternal.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "NewRpgStatusEnd.h"
#include "NewRpgTriggers.h"
#include "ObjectAccessor.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "ObjectiveTokens.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerService.h"
#include "PlannerSubmitKept.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "RuneRules.h"
#include "SaleInputRules.h"
#include "SellAction.h"
#include "Upkeep.h"
#include "UpkeepIndex.h"
#include "UpkeepNeedRules.h"
#include "UpkeepRules.h"
#include "WorldLog.h"
#include "WorldTravelRules.h"

using namespace NewRpgInternal;

namespace
{
// The state the trip's needs list was computed on (UpkeepNeeds::VisitKey): O(1) reads of the bot and its measure
UpkeepNeeds::VisitKey VisitKeyOf(PlayerbotAI* botAI, Planner::UpkeepIndex const* index)
{
    Player* bot = botAI->GetBot();
    PetStable const* stable = bot->GetPetStable();
    UpkeepNeeds::VisitKey key;
    key.money = bot->GetMoney();
    key.mountGold = Guilds::OrdersOf(bot->GetGUID().GetCounter())->mountGold;
    key.level = bot->GetLevel();
    key.spells = static_cast<uint32>(bot->GetSpellMap().size());
    key.pet = stable && stable->CurrentPet ? stable->CurrentPet->PetNumber : 0;
    key.stableSlots = stable ? stable->MaxStabledPets : 0;
    UpkeepNeeds::KeyRates(key,
                          botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet());
    key.index = index;
    return key;
}

// The stock per upkeep kind now as the needs count it (one snapshot: the kept grade reads the level and the equipped
// ammo), for the use measure: the trip's kept snapshot while its state holds, else a snapshot alone (no needs); food,
// water and poison as demand counts them now (a fresh answer: the visit's purchases are in the bags)
UpkeepNeeds::StockLevels StockLevelsOf(PlayerbotAI* botAI)
{
    std::shared_ptr<Planner::UpkeepIndex const> const index =
        Planner::UpkeepIndexReady() ? Planner::CurrentUpkeepIndex() : nullptr;
    auto const* errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
    UpkeepNeeds::VisitNeeds const* kept =
        errands && index ? UpkeepNeeds::VisitNeedsKept(errands->needs, VisitKeyOf(botAI, index.get())) : nullptr;
    UpkeepNeeds::StockLevels levels =
        kept ? UpkeepNeeds::LevelsOf(index.get(), kept->snapshot)
             : UpkeepNeeds::LevelsOf(index.get(), Planner::FillSnapshot(botAI->GetBot(), 0));
    UpkeepNeeds::NeedRates demand;
    Planner::FillStockWants(demand, botAI, true);
    UpkeepNeeds::DemandLevels(levels, demand);
    return levels;
}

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

// A bank, guild bank, mail or auction errand at the stop: the visit's own action (relevance 13, any status) walks to
// the box or NPC and holds the bot until the visit ends with its row; the trip goes on after it. One beyond the stop's
// reach or a refused start skips the errand with a row, so the trip never waits for it
bool StartStopVisit(PlayerbotAI* botAI, Player* bot, WorldTravel::ErrandKind kind)
{
    auto const* errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
    if (!errands || errands->stop >= errands->stops.size())
        return false;
    WorldPosition const& place = errands->stops[errands->stop].pos;
    float const joinYards = WorldTravel::STOP_JOIN_YARDS;
    char const* reason = "busy";
    bool started = false;
    if (kind == WorldTravel::ErrandKind::Auction)
    {
        std::optional<BankMail::AuctioneerSpot> const spot = BankMail::AuctioneerSpotNear(
            bot, place.GetMapId(), place.GetPositionX(), place.GetPositionY(), place.GetPositionZ(), joinYards);
        if (!spot)
            reason = "no_auctioneer";
        else
            started = BankMail::BeginAuctionVisit(botAI, *spot);
    }
    else if (kind == WorldTravel::ErrandKind::Mail)
    {
        std::optional<BankMail::MailboxSpot> const spot = BankMail::MailboxSpotNear(
            bot, place.GetMapId(), place.GetPositionX(), place.GetPositionY(), place.GetPositionZ(), joinYards);
        if (!spot)
            reason = "no_mailbox";
        else
            started = BankMail::BeginMailVisit(botAI, *spot);
    }
    else if (kind == WorldTravel::ErrandKind::GuildBank)
    {
        std::optional<BankMail::VisitSpot> const spot = BankMail::GuildBankSpotNear(
            bot, place.GetMapId(), place.GetPositionX(), place.GetPositionY(), place.GetPositionZ(), joinYards);
        if (!spot)
            reason = "no_guild_bank";
        else
            started = BankMail::BeginGuildBankVisit(botAI, *spot);
    }
    else
    {
        std::optional<BankMail::BankerSpot> const spot = BankMail::BankerSpotNear(
            bot, place.GetMapId(), place.GetPositionX(), place.GetPositionY(), place.GetPositionZ(), joinYards);
        if (!spot)
            reason = "no_banker";
        else
            // NR12b: with an auction errand still ahead on the trip, the sale stock is due for it
            started = BankMail::BeginBankVisit(botAI, *spot, WorldTravel::AuctionAhead(errands->stops, errands->stop));
    }
    if (!started)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, WorldTravel::ErrandKindName(kind), reason, 0.0f);
    return started;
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
}  // namespace

namespace NewRpgInternal
{
// A bot that buys at vendors (the shopping list, a riding rank and its mount): a random bot in honest travel without a
// real player as master. The riding errand is taken only for such a bot, so a rank is never taught where the mount
// could not be bought (a known rank without its mount keeps the need open)
bool BuysAtVendors(PlayerbotAI* botAI) { return botAI->KeepsPossessions(); }

std::shared_ptr<UpkeepNeeds::VisitNeeds const> ErrandNeeds(PlayerbotAI* botAI,
                                                           std::shared_ptr<Planner::UpkeepIndex const> const& index)
{
    // Outside a trip (the start action, before its status) the list is the caller's alone
    auto* errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
    std::shared_ptr<UpkeepNeeds::VisitNeeds const> own;
    std::shared_ptr<UpkeepNeeds::VisitNeeds const>& cache = errands ? errands->needs : own;
    return UpkeepNeeds::VisitNeedsFor(cache, VisitKeyOf(botAI, index.get()),
                                      [botAI, &index](UpkeepNeeds::VisitNeeds& fresh)
                                      {
                                          fresh.index = index;
                                          // Inside a goals submit its snapshot (PlannerSubmitKept.h), read this same
                                          // call. Its own fields beside FillSnapshot's (the takes, the current goal, a
                                          // test's hearth) no reader of the needs takes. Its bits must be this index's
                                          Planner::SubmitKept const* const submit = botAI->planner.submit;
                                          bool const kept = submit && submit->snapshot.upkeepVersion == index->version;
                                          fresh.snapshot =
                                              kept ? submit->snapshot : Planner::FillSnapshot(botAI->GetBot(), 0);
                                          fresh.needs = Planner::ComputeErrandNeeds(botAI, fresh.snapshot, *index);
                                      });
}

void SpendFunded(PlayerbotAI* botAI, UpkeepNeeds::Need const& need, uint64 paid)
{
    auto* errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
    if (errands && errands->funds && paid)
        UpkeepNeeds::SpendFund(*errands->funds, need, paid);
}
}  // namespace NewRpgInternal

bool NewRpgErrandsAction::Execute(Event /*event*/)
{
    auto* data = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
    // A mailbox or banker visit of the stop runs under its own action; the trip goes on once it has ended
    if (!data || BankMail::VisitRuns(botAI->bankMail))
        return false;

    if (data->stop >= data->stops.size())
    {
        RpgStatus::End(botAI, StatusEnd::Outcome::Finished);
        return true;
    }

    NewRpgInfo::ErrandStop& stop = data->stops[data->stop];
    if (!data->arrived)
    {
        // A stop on another map (NQ25's far trainer) is not reached by distance: the walk's trip crosses to it
        if (stop.pos.GetMapId() != bot->GetMapId() || bot->GetExactDist(stop.pos) > VENDOR_SEARCH_YARDS)
        {
            // The walk uses stock and wears gear, which the needs list's key does not hold
            data->needs.reset();
            // One trip per stop, held by the errand status (WT64b). The walk can end the status, which frees the stop:
            // its place is copied before and the errand taken anew after (planner-5 PY24)
            auto const place = stop.pos;
            std::optional<bool> const away = Away(place, VENDOR_SEARCH_YARDS);
            data = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
            if (!data)
                return true;
            // NR1 group D (bots that stood beside the stop to the status deadline): the walk's answer with the planar
            // and 3D distances, once per stop and answer (0 there, 1 walking, 2 spent)
            uint8 const traced = 1 + (!away ? 0 : *away ? 2 : 1);
            if (data->awayTraced != traced)
            {
                data->awayTraced = traced;
                LOG_DEBUG("playerbots",
                          "[Errand] {} stop {} away {} planar {:.1f} yd 3d {:.1f} yd bot z {:.1f} stop z {:.1f}",
                          bot->GetName(), data->stop, traced - 1,
                          bot->GetExactDist2d(place.GetPositionX(), place.GetPositionY()), bot->GetExactDist(place),
                          bot->GetPositionZ(), place.GetPositionZ());
            }
            return away.value_or(true);
        }
        data->arrived = true;
    }

    using WorldTravel::ErrandStep;
    using WorldTravel::ErrandTask;
    using WorldTravel::TaskState;
    NewRpgInfo::ErrandWork& work = data->work;
    // The visit that ran is settled first: an auction visit adds the mail and the crafts of what it bought
    if (WorldTravel::Settle(stop.tasks, [this] { return SaleInputs::TakeCrafts(botAI->bankMail.saleRun); }))
        work.craftsTried = 0;
    auto const startVisit = [this, data](ErrandTask& task)
    {
        bool const started = StartStopVisit(botAI, bot, task.Kind);
        task.State = started ? TaskState::Running : TaskState::Nothing;
        data->visited = data->visited || started;
        return started;
    };
    ErrandTask* task = WorldTravel::NextTask(stop.tasks);

    if (task && task->Step == ErrandStep::BankWithdraw)
    {
        data->needs.reset();  // the withdrawal moves gear and items without gold, which the list's key does not hold
        if (startVisit(*task))
            return true;
        task = WorldTravel::NextTask(stop.tasks);
    }

    if (task && task->Step == ErrandStep::GuildBank)
    {
        data->needs.reset();  // as after a withdrawal
        startVisit(*task);
        return true;
    }

    // The vendor visit of the npc wander: sell by worth, buy (a bag by worth) and repair, all paid. A vendor that is
    // gone leaves the stop's other errands. Searched within the stop's reach, as the turn-ins: a banker visit before
    // it leaves the bot up to STOP_JOIN_YARDS from the stop (WB8b run 3: Dalaran's vendor 39 yd from the banker)
    if (task && task->Step == ErrandStep::Vendor)
    {
        uint32 const vendorEntry = task->Entry;
        // One visit does all the stop's vendor tasks
        auto const endVisit = [&stop](TaskState state)
        {
            for (ErrandTask& each : stop.tasks)
                if (each.Step == ErrandStep::Vendor)
                    each.State = state;
        };
        if (data->vendor.IsEmpty())
        {
            Creature* found = bot->FindNearestCreature(vendorEntry, WorldTravel::STOP_JOIN_YARDS + VENDOR_SEARCH_YARDS);
            // A vendor that walks a path is found by its spawn wherever it walks (NR9) and approached below
            if (!found)
                found = SpawnedVendor(bot, stop.pos, vendorEntry);
            if (!found)
            {
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "vendor",
                                   WorldTravel::VendorPassedWord(false, false), 0.0f, {}, vendorEntry);
                endVisit(TaskState::Nothing);
                return true;
            }
            data->vendor = found->GetGUID();
        }

        WorldObject* object = ObjectAccessor::GetWorldObject(*bot, data->vendor);
        Creature* vendor = object ? object->ToCreature() : nullptr;
        if (!vendor || !vendor->IsAlive())
        {
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "vendor",
                               WorldTravel::VendorPassedWord(true, false), 0.0f, {}, vendorEntry);
            endVisit(TaskState::Nothing);
            return true;
        }

        // The one rule of a use (pathing PA148, PA.40): the vendor is used once its approach answered There, on the
        // walk's own end of the region round it, never the tick the walk crosses its reach. A vendor the mesh does
        // not reach is passed (the approach's Stuck row)
        ::GoTo::Answer const approach = Approach(data->vendor);
        if (approach != ::GoTo::Answer::There)
        {
            if (approach == ::GoTo::Answer::Failed)
                endVisit(TaskState::Nothing);
            return true;
        }

        // There, the walk's last move ends first; then the bot sells as it stands
        if (IsWaitingForLastMove(MovementPriority::MOVEMENT_NORMAL))
            return false;

        // The vendor visit of the npc wander: the use measure before anything changes the bags, then sell by worth,
        // repair, a persistent bot's shopping list (upkeep §3.3: repair first, then the stock in its order) and the
        // generic buy (gear, a bag by worth; consumables and a hunter's ammo only for a bot granted them), all paid
        constexpr uint32 MIN_VENDOR_BALANCE = 1000;  // 10 silver
        bool const shopping = BuysAtVendors(botAI);
        WorldTravel::SlotMeasure& measure = context->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet();
        if (shopping)
            UpkeepNeeds::SampleUse(measure, StockLevelsOf(botAI), bot->getClass(), bot->GetLevel(), getMSTime());
        // NQ23: what the sale will keep though marked for sale, to see what a bag errand cannot sell
        if (!data->keptLogged)
        {
            data->keptLogged = true;
            for (VendorSale::Kept const& kept : SellAction(botAI).ReadSale().kept)
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Errand, "sell",
                                   WorldTravel::SaleKeepWord(kept.why), kept.count, {}, kept.entry);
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
        if (vendor->HasNpcFlag(UNIT_NPC_FLAG_REPAIR) &&
            (AI_VALUE(bool, "can repair") || repairLevel >= WorldTravel::NeedLevel::Wanted))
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
                      bot->GetName(), vendor->GetEntry(), vendor->GetGUID().ToString(), found, moneyBefore,
                      bot->GetMoney(), wearBefore.broken, wearAfter.broken, wearBefore.lowestPercent,
                      wearAfter.lowestPercent, AI_VALUE(bool, "can repair"), WorldTravel::NeedLevelWord(repairLevel));
        }

        if (shopping)
        {
            auto const mount =
                std::find_if(stop.tasks.begin(), stop.tasks.end(), [](ErrandTask const& each)
                             { return each.Step == ErrandStep::Vendor && each.Kind == WorldTravel::ErrandKind::Ride; });
            ShopAtVendor(botAI, vendor, repaired, mount == stop.tasks.end() ? 0 : mount->Id);
            PvpAtVendor(botAI, vendor);
            ObjectiveTokens::BuyAt(botAI, vendor);
            // NR21: the ordered bag must leave the visit's upkeep reserve and what the trip's plan still gives the
            // later stops (MarketKept, PN32), read after the shopping (ErrandNeeds refreshes on the money it spent)
            std::shared_ptr<Planner::UpkeepIndex const> const index =
                Planner::UpkeepIndexReady() ? Planner::CurrentUpkeepIndex() : nullptr;
            if (index)
                BuyOrderedBag(botAI, vendor, UpkeepNeeds::MarketKept(ErrandNeeds(botAI, index)->needs));
        }

        if (bot->GetMoney() >= MIN_VENDOR_BALANCE)
            botAI->DoSpecificAction("buy", Event("buy", "vendor"), true);
        // Economy EC15b: the town run's reagents this vendor sells, before its craft
        BuyCraftSupply(botAI, bot, vendor);

        if (shopping)
            UpkeepNeeds::NoteStock(measure, StockLevelsOf(botAI), getMSTime());
        endVisit(TaskState::Done);
        data->visited = true;
        return true;
    }

    // The completed quests whose ender stands at the stop: the quest talk turns in every quest the ender takes and
    // accepts the fitting ones it offers (WT.6). An ender out of reach or a quest no longer complete is left out
    while (task && task->Step == ErrandStep::TurnIn)
    {
        if (bot->GetQuestStatus(task->Id) != QUEST_STATUS_COMPLETE)
        {
            task->State = TaskState::Nothing;
            task = WorldTravel::NextTask(stop.tasks);
            continue;
        }

        float const searchYards = WorldTravel::STOP_JOIN_YARDS + VENDOR_SEARCH_YARDS;
        WorldObject* ender = nullptr;
        if (task->IsObject)
            ender = bot->FindNearestGameObject(task->Entry, searchYards);
        else
            ender = bot->FindNearestCreature(task->Entry, searchYards);

        // The one rule of a use (PA148): the hand-in waits for the approach's There
        ::GoTo::Answer const approach = ender ? Approach(ender->GetGUID()) : ::GoTo::Answer::Failed;
        if (approach == ::GoTo::Answer::Going)
            return true;
        if (approach == ::GoTo::Answer::Failed)
        {
            task->State = TaskState::Nothing;
            task = WorldTravel::NextTask(stop.tasks);
            continue;
        }

        if (bot->CanInteractWithQuestGiver(ender))
        {
            InteractWithNpcOrGameObjectForQuest(ender->GetGUID());
            data->visited = true;
            // One talk hands in everything the ender has for the bot, so the quests handed in are done with it, and a
            // talk that hands in none ends this one
            bool handedIn = false;
            for (ErrandTask& each : stop.tasks)
                if (each.Step == ErrandStep::TurnIn && each.State == TaskState::ToDo &&
                    bot->GetQuestStatus(each.Id) != QUEST_STATUS_COMPLETE)
                {
                    each.State = TaskState::Done;
                    handedIn = true;
                }
            if (handedIn)
                return true;
        }
        task->State = TaskState::Nothing;
        return true;
    }

    // The trainer part of the stop: a class or riding trainer stands at the stop or up to STOP_JOIN_YARDS from it (a
    // vendor stop that passes it): the bot walks into reach and learns. Either way the trip reached its trainer: not an
    // errand_abort
    if (task && task->Step == ErrandStep::Trainer)
    {
        uint32 const entry = task->Entry;
        Creature* trainer = bot->FindNearestCreature(entry, WorldTravel::STOP_JOIN_YARDS + VENDOR_SEARCH_YARDS);
        // A walk that is still going on keeps the stop; only a failed approach (its typed end) gives it up. The one
        // rule of a use (PA148): the trainer is used once its approach answered There
        ::GoTo::Answer const approach = trainer ? Approach(trainer->GetGUID()) : ::GoTo::Answer::Failed;
        if (trainer && (approach == ::GoTo::Answer::Going || (approach == ::GoTo::Answer::Failed &&
                                                              IsWaitingForLastMove(MovementPriority::MOVEMENT_NORMAL))))
            return true;
        bool const there = approach == ::GoTo::Answer::There;
        if (there && task->Kind == WorldTravel::ErrandKind::Ride)
            RideAtTrainer(botAI, trainer);
        else if (there && task->Kind == WorldTravel::ErrandKind::Weapon)
            LearnAtWeaponMaster(botAI, trainer);
        else if (there && task->Kind == WorldTravel::ErrandKind::Profession)
            LearnAtProfessionTrainer(botAI, trainer);
        else if (there)
            TrainAtTrainer(botAI, trainer);
        else
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip", "no_trainer",
                               trainer ? bot->GetExactDist(trainer) : -1.0f, {}, entry);  // yards; -1 none in reach
        task->State = there ? TaskState::Done : TaskState::Nothing;
        data->visited = true;
        return true;
    }

    // KD4b: the runes at the forge, behind the trainer that may have taught one
    if (task && task->Step == ErrandStep::Rune)
    {
        bool more = true;
        BankMail::RuneStop(botAI, work.runesTried, WorldTravel::STOP_JOIN_YARDS + VENDOR_SEARCH_YARDS, more,
                           data->visited);
        work.craftBegan = work.craftBegan || more;
        if (!more)
        {
            task->State = work.craftBegan ? TaskState::Done : TaskState::Nothing;
            work.craftBegan = false;
        }
        return true;
    }

    // The stable part of the stop (WU21c): the stable master stands at the stop; the bot walks into reach and stores
    // its unwanted pet. Once it is stored, the tame of the wanted beast joins the rest of the trip where it adds the
    // fewest yards (WUL11: as the next stop it led the bot past the stops it came for)
    if (task && task->Step == ErrandStep::Stable)
    {
        Creature* master = bot->FindNearestCreature(task->Entry, WorldTravel::STOP_JOIN_YARDS + VENDOR_SEARCH_YARDS);
        // The one rule of a use (PA148): the master is used once its approach answered There
        ::GoTo::Answer const approach = master ? Approach(master->GetGUID()) : ::GoTo::Answer::Failed;
        if (master && (approach == ::GoTo::Answer::Going ||
                       (approach == ::GoTo::Answer::Failed && IsWaitingForLastMove(MovementPriority::MOVEMENT_NORMAL))))
            return true;
        uint32 stored = 0;
        StableStep step = StableStep::Skipped;
        if (approach == ::GoTo::Answer::There)
            step = StableAtMaster(botAI, master, work.stableSinceMs, stored);
        else
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip", "stable_master", 0.0f, {},
                               task->Entry);
        if (step == StableStep::Wait)
            return true;
        task->State = step == StableStep::Stored ? TaskState::Done : TaskState::Nothing;
        data->visited = true;
        std::optional<ErrandTask> const follows =
            step == StableStep::Stored ? WorldTravel::TameAfterStable(*task, stored) : std::nullopt;
        if (follows)
        {
            WorldTravel::ErrandPlace const beast = task->Beast;
            NewRpgInfo::ErrandStop const tame{WorldPosition(beast.MapId, beast.X, beast.Y, beast.Z), {*follows}};
            std::vector<WorldTravel::TripStop> rest;
            for (std::size_t i = data->stop + 1; i < data->stops.size(); ++i)
            {
                WorldPosition const& at = data->stops[i].pos;
                rest.emplace_back();
                rest.back().Place = {at.GetMapId(), at.GetPositionX(), at.GetPositionY(), at.GetPositionZ()};
            }
            WorldPosition const& here = stop.pos;
            std::size_t const index = WorldTravel::TameInsertAt(
                {here.GetMapId(), here.GetPositionX(), here.GetPositionY(), here.GetPositionZ()}, rest, beast);
            data->stops.insert(data->stops.begin() + data->stop + 1 + static_cast<std::ptrdiff_t>(index),
                               tame);  // stop and task are not read after this
        }
        return true;
    }

    // The guild master's part of the stop (guilds WGU1c): he stands there, the bot walks into reach and does what it
    // came for
    if (task && task->Step == ErrandStep::GuildMaster)
    {
        Creature* master = bot->FindNearestCreature(task->Entry, WorldTravel::STOP_JOIN_YARDS + VENDOR_SEARCH_YARDS);
        // The one rule of a use (PA148): the master is used once its approach answered There
        ::GoTo::Answer const approach = master ? Approach(master->GetGUID()) : ::GoTo::Answer::Failed;
        if (master && (approach == ::GoTo::Answer::Going ||
                       (approach == ::GoTo::Answer::Failed && IsWaitingForLastMove(MovementPriority::MOVEMENT_NORMAL))))
            return true;
        if (approach != ::GoTo::Answer::There)
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip", "guild_master", 0.0f, {},
                               task->Entry);
        else if (!ActAtGuildMaster(botAI, master, work))
            return true;
        task->State = approach == ::GoTo::Answer::There ? TaskState::Done : TaskState::Nothing;
        data->visited = true;
        return true;
    }

    // The tame part of the stop: the stop is the beast's spawn (WU21b). A walk to the picked beast that fails gives
    // the tame up
    if (task && task->Step == ErrandStep::Tame)
    {
        TameStep const step = TameAtBeast(botAI, *task, work.tame);
        if (step == TameStep::Approach)
        {
            if (Approach(work.tame.beast, UpkeepNeeds::TAME_CAST_YARDS / 2) != ::GoTo::Answer::Failed ||
                IsWaitingForLastMove(MovementPriority::MOVEMENT_NORMAL))
                return true;
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "skip", "tame_path",
                               static_cast<float>(work.tame.tries), {{"tries", static_cast<float>(work.tame.tries)}},
                               task->Entry);
        }
        else if (step != TameStep::Done)
            return step == TameStep::Busy;
        task->State = step == TameStep::Done ? TaskState::Done : TaskState::Nothing;
        data->visited = true;
        return true;
    }

    // The craft errand (WR14): the town run's craft, then a craft visit for each queued craft whose station stands here
    if (task && task->Step == ErrandStep::Craft)
    {
        BankMail::CraftBegins const begins =
            BankMail::BeginQueuedCraft(botAI, work.craftsTried, WorldTravel::STOP_JOIN_YARDS + VENDOR_SEARCH_YARDS);
        if (begins == BankMail::CraftBegins::None)
        {
            task->State = work.craftBegan ? TaskState::Done : TaskState::Nothing;
            work.craftBegan = false;
            return true;
        }
        work.craftBegan = data->visited = true;
        WorldTravel::AddAfterCraft(stop.tasks,
                                   begins == BankMail::CraftBegins::TownRun && botAI->bankMail.townRun.post);
        return true;
    }

    // The auction, the mail, the post of what the crafts made, the deposit: visits under their own actions
    if (task)
    {
        startVisit(*task);
        return true;
    }

    // The stop is done: on to the next (NQ1: business in the town it stands in)
    Planner::NoteBusiness(botAI);
    ++data->stop;
    data->arrived = false;
    data->work = {};
    data->awayTraced = 0;
    data->vendor = ObjectGuid();
    data->needs.reset();  // the stop's turn-ins, deposit and mail moved items without gold: the next stop computes anew
    return true;
}

namespace
{
// NQ20: the record of failed attempts keeps the bot from picking the place
bool PlaceRefused(PlayerbotAI* botAI, WorldPosition const& place)
{
    return !FailedAttempts::PickRefusedBy(botAI->GetTravel().Failures(),
                                          WorldTravel::SightPoint{place.GetMapId(), place.GetPositionX(),
                                                                  place.GetPositionY(), place.GetPositionZ()},
                                          getMSTime())
                .empty();
}

// A stop of one task, placed by an order
NewRpgInfo::ErrandStop OneTaskStop(WorldPosition const& pos, WorldTravel::ErrandStep step, WorldTravel::ErrandKind kind,
                                   uint32 entry)
{
    return {pos, {{.Step = step, .Kind = kind, .Entry = entry}}};
}
}  // namespace

bool NewRpgInternal::PlaceForgeStop(PlayerbotAI* botAI, Planner::PlannerIndexes const& indexes,
                                    Planner::UpkeepIndex const* index, UpkeepNeeds::Need const* training,
                                    std::optional<NewRpgInfo::ErrandStop> const& ordered, std::size_t lead,
                                    std::vector<NewRpgInfo::ErrandStop>& stops)
{
    Player* bot = botAI->GetBot();
    if (!ordered && BankMail::RunesToCast(botAI, bot).empty())
        return false;
    NewRpgInfo::ErrandStop forge;
    if (ordered)
    {
        forge = *ordered;
        auto const teaches = [&](Planner::Service const& spawn)
        {
            return Planner::Usable(bot, spawn.factionTemplate, spawn.zoneId) && !SpawnRefused(botAI, spawn) &&
                   UpkeepNeeds::EntryServes(*index, spawn.entry, bot->getClass(),
                                            {training->trainer, training->lastSpell});
        };
        if (index && training)
            for (Planner::Nearby const& found : indexes.NearestWhere(
                     Planner::ServiceKind::Trainer, forge.pos.GetMapId(), forge.pos.GetPositionX(),
                     forge.pos.GetPositionY(), forge.pos.GetPositionZ(), 1, teaches, RuneRules::JOIN_YARDS))
            {
                Planner::Service const& spawn = indexes.services[found.index];
                NewRpgInfo::ErrandStop const trainer =
                    OneTaskStop(WorldPosition(spawn.mapId, spawn.x, spawn.y, spawn.z), WorldTravel::ErrandStep::Trainer,
                                WorldTravel::ErrandKind::Train, spawn.entry);
                WorldTravel::PutOrderedTrainerFirst(stops, spawn.entry, &trainer, lead);
            }
    }
    else
    {
        for (auto stop = stops.rbegin(); stop != stops.rend() && forge.tasks.empty(); ++stop)
            for (Planner::Nearby const& found :
                 indexes.StationNearest(CraftRules::Focus::RUNEFORGE, stop->pos.GetMapId(), stop->pos.GetPositionX(),
                                        stop->pos.GetPositionY(), stop->pos.GetPositionZ(), 1, RuneRules::JOIN_YARDS))
            {
                Planner::Service const& spawn = indexes.services[found.index];
                if (!SpawnRefused(botAI, spawn))
                    forge = OneTaskStop(WorldPosition(spawn.mapId, spawn.x, spawn.y, spawn.z),
                                        WorldTravel::ErrandStep::Rune, WorldTravel::ErrandKind::Craft, 0);
            }
        if (forge.tasks.empty())
            return false;
    }
    return RuneRules::PlaceForge(stops, forge, ordered.has_value(), lead,
                                 [&forge](NewRpgInfo::ErrandStop const& stop)
                                 {
                                     return stop.pos.GetMapId() == forge.pos.GetMapId() &&
                                            stop.pos.GetExactDist(forge.pos) <= RuneRules::JOIN_YARDS;
                                 });
}

std::optional<NewRpgInfo::ErrandStop> NewRpgInternal::OrderedSpot(PlayerbotAI* botAI,
                                                                  Planner::PlannerIndexes const& indexes,
                                                                  ErrandOrder const& order)
{
    if (order.trainer)
    {
        // NQ25: the planner's class trainer, wherever it stands: held to neither the walk nor the route limit. A spawn
        // the record refuses (NQ20) is none
        if (PlaceRefused(botAI, order.trainerPlace))
            return std::nullopt;
        return OneTaskStop(order.trainerPlace, WorldTravel::ErrandStep::Trainer, WorldTravel::ErrandKind::Train,
                           order.trainer);
    }
    if (order.forge)
    {
        if (PlaceRefused(botAI, order.forgePlace))
            return std::nullopt;
        return OneTaskStop(order.forgePlace, WorldTravel::ErrandStep::Rune, WorldTravel::ErrandKind::Craft, 0);
    }
    if (!order.vendor)
        return std::nullopt;
    Player* bot = botAI->GetBot();
    for (Planner::Nearby const& found :
         indexes.NearestAll(Planner::ServiceKind::Vendor, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                            bot->GetPositionZ()))
    {
        Planner::Service const& vendor = indexes.services[found.index];
        if (vendor.entry != order.vendor || SpawnRefused(botAI, vendor) ||  // NQ20: another spawn of the entry
            !Planner::Usable(bot, vendor.factionTemplate, vendor.zoneId))
            continue;
        return OneTaskStop(WorldPosition(vendor.mapId, vendor.x, vendor.y, vendor.z), WorldTravel::ErrandStep::Vendor,
                           WorldTravel::ErrandKind::Sell, vendor.entry);
    }
    return std::nullopt;
}

bool NewRpgInternal::OrderedStop(ErrandOrder const& order, std::optional<NewRpgInfo::ErrandStop> const& spot,
                                 std::size_t lead, std::vector<NewRpgInfo::ErrandStop>& stops)
{
    if (order.trainer)
    {
        return WorldTravel::PutOrderedTrainerFirst(stops, order.trainer, spot ? &*spot : nullptr, lead);
    }
    if (!order.vendor)
        return false;
    // The order's vendor is the trip's purpose, so it comes first (WT63c run 2: last, behind a far stock stop, the
    // sale or the bag waited minutes beside the vendor); only the hand-ins on the way to it come before (PN5)
    auto const first = stops.begin() + static_cast<std::ptrdiff_t>(std::min(lead, stops.size()));
    auto const named = std::find_if(stops.begin(), stops.end(),
                                    [&order](NewRpgInfo::ErrandStop const& stop)
                                    {
                                        auto const* const vendor =
                                            WorldTravel::FindTask(stop.tasks, WorldTravel::ErrandStep::Vendor);
                                        return vendor && vendor->Entry == order.vendor;
                                    });
    if (named != stops.end())
    {
        if (named > first)
            std::rotate(first, named, named + 1);
        return false;
    }
    if (!spot)
        return false;
    stops.insert(first, *spot);
    return true;
}

uint32 NewRpgInternal::SellableSlots(PlayerbotAI* botAI) { return SellAction(botAI).ReadSale().slots; }

bool NewRpgInternal::SpawnRefused(PlayerbotAI* botAI, Planner::Service const& spawn)
{
    return !FailedAttempts::PickRefusedBy(botAI->GetTravel().Failures(),
                                          WorldTravel::SightPoint{spawn.mapId, spawn.x, spawn.y, spawn.z}, getMSTime())
                .empty();
}

uint32 NewRpgInternal::BagVendorOf(PlayerbotAI* botAI, Planner::PlannerIndexes const& indexes, uint32 item)
{
    Player* bot = botAI->GetBot();
    for (Planner::Nearby const& found :
         indexes.NearestAll(Planner::ServiceKind::BagVendor, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                            bot->GetPositionZ()))
    {
        Planner::Service const& vendor = indexes.services[found.index];
        if (!Planner::Usable(bot, vendor.factionTemplate, vendor.zoneId) || SpawnRefused(botAI, vendor))
            continue;
        VendorItemData const* items = sObjectMgr->GetNpcVendorItemList(vendor.entry);
        if (items && std::any_of(items->m_items.begin(), items->m_items.end(),
                                 [item](VendorItem const* sold) { return sold && sold->item == item; }))
            return vendor.entry;
    }
    return 0;
}

bool NewRpgInternal::BindAtInn(PlayerbotAI* botAI, char const*& why, ObjectGuid& outOfSight)
{
    constexpr uint32 SPELL_INN_BIND = 3286;  // the innkeeper's bind (WorldSession::SendBindPoint)
    Player* bot = botAI->GetBot();
    why = "no innkeeper in reach";
    std::list<Unit*> units;
    Acore::AnyUnitInObjectRangeCheck check(bot, WorldTravel::INN_REACH_YARDS);
    Acore::UnitListSearcher<Acore::AnyUnitInObjectRangeCheck> searcher(bot, units, check);
    Cell::VisitObjects(bot, searcher, WorldTravel::INN_REACH_YARDS);
    for (Unit* unit : units)
    {
        if (!unit->IsCreature() || !unit->HasNpcFlag(UNIT_NPC_FLAG_INNKEEPER))
            continue;
        Creature* innkeeper = bot->GetNPCIfCanInteractWith(unit->GetGUID(), UNIT_NPC_FLAG_INNKEEPER);
        if (!innkeeper)
        {
            why = "innkeeper not interactable";
            continue;
        }
        // As SendBindPoint, which drops the cast's result: the bind is cast here and judged by where it now lies
        uint32 const mapBefore = bot->m_homebindMapId;
        float const xBefore = bot->m_homebindX;
        float const yBefore = bot->m_homebindY;
        SpellCastResult const cast =
            bot->GetMap()->Instanceable() ? SPELL_FAILED_NOT_HERE : innkeeper->CastSpell(bot, SPELL_INN_BIND, true);
        float const yards = bot->GetExactDist(bot->m_homebindX, bot->m_homebindY, bot->m_homebindZ);
        bool const took = WorldTravel::BindTook(bot->m_homebindMapId == bot->GetMapId(), yards);
        if (!took || botAI->testConstraints)  // a failed bind's cause; a test bot's every bind
            LOG_INFO("playerbots",
                     "[Route] {} bind at {} {} {}: cast result {}, bind {} ({:.0f}, {:.0f}) -> {} ({:.0f}, {:.0f}) "
                     "{:.1f} yd from the bot; the innkeeper {:.1f} yd away, in sight {}, phases {}/{}, mounted {}, "
                     "flying {}, in combat {}",
                     bot->GetName(), innkeeper->GetEntry(), innkeeper->GetName(), took ? "took" : "did not take",
                     static_cast<uint32>(cast), mapBefore, xBefore, yBefore, bot->m_homebindMapId, bot->m_homebindX,
                     bot->m_homebindY, yards, bot->GetExactDist(innkeeper),
                     innkeeper->IsWithinLOSInMap(bot, VMAP::ModelIgnoreFlags::M2), innkeeper->GetPhaseMask(),
                     bot->GetPhaseMask(), bot->IsMounted(), bot->IsFlying(), bot->IsInCombat());
        if (took)
            return true;
        why = "the bind did not take";
        if (cast == SPELL_FAILED_LINE_OF_SIGHT)  // the spot lies out of his sight: the next try beside him (WT63e-b)
        {
            why = "innkeeper out of sight";
            outOfSight = innkeeper->GetGUID();
            if (botAI->testConstraints)
                LOG_INFO("playerbots", "[Route] {} bind at {} out of sight: walks up to the innkeeper", bot->GetName(),
                         innkeeper->GetEntry());
        }
    }
    return false;
}
