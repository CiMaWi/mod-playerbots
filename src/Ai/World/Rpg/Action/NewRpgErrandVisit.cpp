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
#include "Visit.h"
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
}  // namespace

namespace NewRpgInternal
{
UpkeepNeeds::StockLevels VendorStockLevels(PlayerbotAI* botAI) { return StockLevelsOf(botAI); }

void EndStopVisit(PlayerbotAI* botAI, BankMail::VisitEnd end, bool visited)
{
    auto* errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
    if (!errands || errands->stop >= errands->stops.size())
        return;
    WorldTravel::SettleVisit(errands->stops[errands->stop].tasks, end);
    errands->visited = errands->visited || visited;
}
}  // namespace NewRpgInternal

namespace
{

// An errand at a box or a creature of the stop: the visit's own action (relevance 13, any status) walks to it and
// holds the bot until the visit ends with its row; the trip goes on after it. A box beyond the stop's reach or a
// refused start skips the errand with a row, so the trip never waits for it
bool StartStopVisit(PlayerbotAI* botAI, Player* bot, WorldTravel::ErrandTask const& task)
{
    WorldTravel::ErrandKind const kind = task.Kind;
    auto const* errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
    if (!errands || errands->stop >= errands->stops.size())
        return false;
    WorldPosition const& place = errands->stops[errands->stop].pos;
    float const joinYards = WorldTravel::STOP_JOIN_YARDS;
    char const* reason = "busy";
    bool started = false;
    if (task.Step == WorldTravel::ErrandStep::Vendor || task.Step == WorldTravel::ErrandStep::Trainer)
    {
        // The creature is looked for near the stop's place
        BankMail::VisitSpot const spot{place.GetMapId(),     place.GetPositionX(), place.GetPositionY(),
                                       place.GetPositionZ(), task.Entry,           bot->GetExactDist(place)};
        started = BankMail::BeginVisit(
            botAI,
            task.Step == WorldTravel::ErrandStep::Vendor ? BankMail::VisitKind::Vendor : BankMail::VisitKind::Trainer,
            &spot);
    }
    else if (kind == WorldTravel::ErrandKind::Auction)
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
    // A goals submit computes the list once for all its readers; the read of a trip's figures leaves a running trip's
    // own list as it is
    Planner::SubmitKept* const reads = botAI->planner.submit;
    UpkeepNeeds::VisitKey const key = VisitKeyOf(botAI, index.get());
    if (reads && reads->readsTrip && errands && UpkeepNeeds::VisitNeedsKept(errands->needs, key))
        return errands->needs;
    std::shared_ptr<UpkeepNeeds::VisitNeeds const>& cache = errands && !(reads && reads->readsTrip) ? errands->needs
                                                            : reads                                 ? reads->visit
                                                                                                    : own;
    return UpkeepNeeds::VisitNeedsFor(cache, key,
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
    // A visit of the stop runs under its own action; the trip goes on once it has ended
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
        // A creature visit says at its end whether the trip did something there
        bool const creature = task.Step == ErrandStep::Vendor || task.Step == ErrandStep::Trainer;
        bool const started = StartStopVisit(botAI, bot, task);
        task.State = started ? TaskState::Running : TaskState::Nothing;
        data->visited = data->visited || (started && !creature);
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

    // The vendor, the trainer, the auction, the mail, the post of what the crafts made, the deposit: visits under their
    // own action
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
    data->needs.reset();  // the stop's turn-ins, deposit and mail moved items without gold: the next stop computes anew
    return true;
}

uint32 NewRpgInternal::SellableSlots(PlayerbotAI* botAI) { return SellAction(botAI).ReadSale().slots; }

bool NewRpgInternal::SpawnRefused(PlayerbotAI* botAI, Planner::Service const& spawn)
{
    return !FailedAttempts::PickRefusedBy(botAI->GetTravel().Failures(),
                                          WorldTravel::SightPoint{spawn.mapId, spawn.x, spawn.y, spawn.z}, getMSTime())
                .empty();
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
