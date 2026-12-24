/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Awareness.h"
#include "AwarenessRules.h"
#include "BankMailService.h"
#include "BankMailState.h"
#include "BotTraitMgr.h"
#include "BotTravel.h"
#include "CraftVisit.h"
#include "GatherPassBy.h"
#include "GoalModel.h"
#include "GroupPurposeMgr.h"
#include "GuildBook.h"
#include "GuildOrderWork.h"
#include "InventorySlots.h"
#include "ItemWorthRules.h"
#include "NewRpgErrandInternal.h"
#include "NewRpgInternal.h"
#include "NewRpgTriggers.h"
#include "PlannerIndexViews.h"
#include "PlannerService.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "TestConstraints.h"
#include "TestProbe.h"
#include "Timer.h"
#include "UpkeepNeedRules.h"
#include "UpkeepRules.h"
#include "WorldLog.h"
#include "WorldTravelRules.h"

// An open loot window is waited for, as the trip's follower does: a bot that walks on releases it from too far away,
// and the core leaves the emptied object standing (planner PX3)
bool NewRpgStatusTrigger::IsActive()
{
    return status == botAI->rpgInfo.GetStatus() && !botAI->GetTravel().HasLootInteraction();
}

bool TripHeldTrigger::IsActive()
{
    BotTravel const& travel = botAI->GetTravel();
    return StatusEnd::WhoActsFirst(travel.Trip() != nullptr, travel.TripHolder(), botAI->rpgInfo.GetStatus()) ==
           StatusEnd::FirstActor::Follower;
}

bool GhostTripHeldTrigger::IsActive() { return botAI->GetTravel().HoldsGhostTrip(); }

// An open loot window is waited for here too: the walk or the attack would cut it (planner PX3)
bool KillOnTheWayTrigger::IsActive()
{
    return GatherPassBy::HoldsKill(botAI) && !botAI->GetTravel().HasLootInteraction();
}

bool FollowAboardTrigger::IsActive()
{
    return NewRpgInternal::FollowAboardDue(botAI, bot, botAI->GetTravel().FollowState());
}

bool VisitActiveTrigger::IsActive() { return BankMail::VisitRuns(botAI->bankMail); }

namespace
{
// The first reason an errand may not start (its word for the test probe), nullptr when it may. A sick bot's errand
// starts only once recover has handed it over (`sickErrandOpen`: the errand check's look, NR3)
char const* ErrandRefusal(PlayerbotAI* botAI, bool sickErrandOpen)
{
    // A bot in a mailbox or banker visit finishes it first (the visit's action holds it)
    if (!TestConstraints::ErrandAllowed(botAI->testConstraints))
        return "allowed";
    if (BankMail::VisitRuns(botAI->bankMail))
        return "visit";
    Player* bot = botAI->GetBot();
    bool const sick = bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
    if (!Upkeep::ErrandMayStart(botAI->rpgInfo.GetStatus(), sick, sickErrandOpen))
        return sick && Upkeep::ErrandMayStart(botAI->rpgInfo.GetStatus(), false, false) ? "sick" : "status";
    if (!botAI->KeepsPossessions())
        return "keeps";
    if (bot->IsInCombat())
        return "combat";
    if (!bot->IsAlive())
        return "dead";
    // Groups-guilds WS13b (WS.33): a Questing group's member runs its errands; every other group holds them (NQ.15)
    if (GroupPurposeMgr::Instance().HoldsErrands(bot))
        return "group";
    if (bot->GetMap()->Instanceable())
        return "instance";
    return nullptr;
}

// SlotMeasure::FavourSpoken, one bit each
constexpr uint8 OWES_MAIL = 1;
constexpr uint8 OWES_CRAFT = 2;
constexpr uint8 OWES_GUILD_BANK = 4;

// A trip the bot owes a guildmate (guilds WGU4c): a mail, else a craft at a station
uint8 FavourOf(PlayerbotAI* botAI)
{
    if (Guilds::HasOrderMail(botAI))
        return OWES_MAIL;
    std::vector<BankMail::CraftOrder> const crafts = BankMail::GuildOrderCrafts(botAI);
    return std::any_of(crafts.begin(), crafts.end(), [](BankMail::CraftOrder const& craft) { return craft.focus; })
               ? OWES_CRAFT
               : 0;
}

// The test probe (planning WT63c): the errand check's answer of a test-constrained bot, one line per check
void ProbeCheck(PlayerbotAI* botAI, std::string const& word)
{
    LOG_INFO("playerbots", "[Probe] {} errand check {} rpg {}", botAI->GetBot()->GetName(), word,
             static_cast<uint32>(botAI->rpgInfo.GetStatus()));
}
}  // namespace

bool WorldTravel::ErrandMayStart(PlayerbotAI* botAI) { return !ErrandRefusal(botAI, false); }

bool WorldTravel::SickErrandOpen(PlayerbotAI* botAI)
{
    // The cheap facts first: recover's in constant time, the point's judgement last (NR3's clear point). Which goal
    // the bot then takes is the goal model's sick gate (NR3)
    Player* bot = botAI->GetBot();
    bool const sick = bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
    AwarenessRules::RecoverFacts facts;
    // AW41, AS15 (AS.57): needs and errands' `restored` is the recovery's end (rested, the net, a fight)
    bool const over = sick && Awareness::RecoverFactsOf(botAI, facts) && AwarenessRules::RecoveryOver(facts);
    bool const clear =
        over && AwarenessRules::JudgePoint(Awareness::Look(botAI), bot->GetPositionX(), bot->GetPositionY()).clear;
    return Upkeep::SickErrandOpen(sick, over, clear);
}

bool WorldTravel::SickGoalRuns(PlayerbotAI* botAI)
{
    NewRpgStatus const status = botAI->rpgInfo.GetStatus();
    auto const* trip = status == RPG_TRAVEL ? botAI->GetTravel().Trip() : nullptr;
    return Upkeep::SickGoal(status, trip && trip->bindInn, status == RPG_DO_QUEST && Planner::SafeRouteRuns(botAI),
                            (status == RPG_DO_GATHER || status == RPG_DO_FISH) && Planner::SafeGatherRuns(botAI));
}

void WorldTravel::LogLevelRose(Player* bot, char const* need, NeedLevel level)
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "level_rose", need, 0.0f, {},
                       static_cast<uint32>(level));
}

WorldTravel::NeedLevel WorldTravel::RepairLevelOf(Player* bot)
{
    // The wear first: the price pass runs only for gear worn enough to want a repair
    Planner::GearWear const wear = Planner::ReadGearWear(bot);
    if (UpkeepNeeds::RepairWear(wear.broken, wear.lowestPercent) == NeedLevel::None)
        return NeedLevel::None;

    return UpkeepNeeds::RepairLevel(wear.broken, wear.lowestPercent, Planner::PriceRepair(bot).cheapest,
                                    bot->GetMoney());
}

bool WorldTravel::NeedErrandWanted(PlayerbotAI* botAI)
{
    // The skill path's queued craft at a station (professions WR14b): the trip's craft provider weighs the walk against
    // the queue's worth; a craft without a station only joins a trip made anyway, so it asks for none
    // (EC18: not when its product finds no room in the bags)
    float queueWorth = 0.0f;
    std::optional<BankMail::CraftOrder> const queued = BankMail::QueuedStationCraft(botAI, queueWorth);
    if (queued && queueWorth > 0.0f && NewRpgInternal::QueuedCraftFindsRoom(botAI, *queued))
        return true;

    std::shared_ptr<Planner::UpkeepIndex const> const index =
        Planner::UpkeepIndexReady() ? Planner::CurrentUpkeepIndex() : nullptr;
    if (!index)
        return false;

    Planner::Snapshot const snapshot = Planner::FillSnapshot(botAI->GetBot(), 0);
    UpkeepNeeds::NeedList const list = Planner::ComputeErrandNeeds(botAI, snapshot, *index);
    return UpkeepNeeds::AnyErrandDue(list);
}

bool InventoryPressureTrigger::IsActive()
{
    if (!sRandomPlayerbotMgr.IsRandomBot(bot))
        return false;

    // NQ29 (NQ.17, plan 3.7 rule 2): a need speaks when its level rises, once (WorldTravel::LevelRose); a level that
    // falls is taken silently, so the next rise speaks again, and no clock repeats an ask. The bags are read every
    // check (the cached bag space), the gear and the needs list at each look (WorldTravel::LOOK_MS)
    WorldTravel::SlotMeasure& measure = context->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet();
    uint32 const nowMs = getMSTime();
    uint8 const bagSpace = AI_VALUE(uint8, "bag space");
    // NR3: a sick bot looks at recover's hand-over at each check (WorldTravel::SickErrandOpen; its point judgement
    // only for a bot whose recovery is over). A planner bot's plan follows the hand-over in any status: the planner is
    // told once (Planner::NoteSickOpen acts on the change only; the goals job's snapshot keeps the same edge, NR3c).
    // Any other bot looks in a status an errand may end only, and the errand check then starts the errand
    bool const sick = bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
    // A planner bot's errands are the planner's (planning 3.19): a rise of the bags' or the repair's level only tells
    // it that the situation changed, in any status; no needs list here (its plan's snapshot holds them). A changed bag
    // capacity reaches it at once (NoteBagSlots, looked at for every bot with planner goals, so a change while a test
    // held the planner counts at its release). Money is no edge: it grows slowly, and the plan weighs the offers'
    // prices
    Planner::NoteBagSlots(botAI);
    if (Planner::Owns(botAI))
    {
        bool asks = false;
        if (WorldTravel::LookDue(measure, nowMs))
        {
            Planner::Snapshot traits;
            traits.traits = BotTraitMgr::instance().Find(bot->GetGUID().GetCounter());
            measure.BagsWantedPercent =
                static_cast<uint8>(Planner::Goals::ErrandPressurePercent(Planner::Goals::FromTraits(traits)));
            // The repair's rise row is the plan's (Planner TakeGoals): it reads the level at every plan
            asks = WorldTravel::LevelRose(measure.RepairSpoken, WorldTravel::RepairLevelOf(bot));
            // A favour the bot newly owes near a mailbox or a vault (guilds WGU4e); a sick bot's plan has none
            Planner::Goals::Favours const owed = sick ? Planner::Goals::Favours{} : Planner::FavoursNear(botAI);
            uint8 const favours =
                (owed.orderMail >= 0.0f ? OWES_MAIL : 0) | (owed.guildBank >= 0.0f ? OWES_GUILD_BANK : 0);
            asks = asks || (favours & ~measure.FavourSpoken);
            measure.FavourSpoken = favours;
        }
        if (WorldTravel::NeedLevel const bags = WorldTravel::BagsLevel(bagSpace, measure.BagsWantedPercent);
            WorldTravel::LevelRose(measure.BagsSpoken, bags))
        {
            asks = true;
            WorldTravel::LogLevelRose(bot, "bags", bags);
        }
        if (asks)
            Planner::SituationChanged(botAI);
        Planner::NoteSickOpen(botAI, sick && WorldTravel::SickErrandOpen(botAI));
        return false;
    }

    // Any other bot (a test's held planner): its errand check starts at a rise to the levels that made a trip before
    // (bags wanted, the repair or another need pressing, mail or bank waiting); a refusal takes no level, so the rise
    // speaks once the refusal ends
    bool const sickErrandOpen =
        sick && Upkeep::ErrandMayStart(botAI->rpgInfo.GetStatus(), false, false) && WorldTravel::SickErrandOpen(botAI);
    bool const probe = TestProbe::On(botAI->testConstraints);
    if (char const* const refusal = ErrandRefusal(botAI, sickErrandOpen))
    {
        if (probe)
            ProbeCheck(botAI, std::string("may_start:") + refusal);
        return false;
    }
    bool const bagsRose = WorldTravel::LevelRose(
        measure.BagsSpoken, WorldTravel::BagsLevel(bagSpace, WorldTravel::ERRAND_PRESSURE_PERCENT));
    if (bagsRose || sickErrandOpen)
    {
        if (probe)
            ProbeCheck(botAI, sickErrandOpen ? "fired sick_repair" : "fired bags");
        return true;
    }

    // Mail or a bank errand worth a trip of its own (WB8b: the same check, no trigger of its own; as full bags, it
    // does not end questing)
    bool const mailWaits = BankMail::ErrandWaits(botAI->bankMail, bot->GetLevel(),
                                                 [this] { return WorldTravel::FreeGeneralSlots(bot); }) &&
                           WorldTravel::ErrandMayStart(botAI);
    if (WorldTravel::LevelRose(measure.BankMailSpoken, UpkeepNeeds::WantedOnlyLevel(mailWaits)))
    {
        if (probe)
            ProbeCheck(botAI, "fired bankmail");
        return true;
    }

    // Something to do at a guild master (guilds WGU1c): a view lookup, its price only for a bot that has it
    uint32 const guid = bot->GetGUID().GetCounter();
    uint8 const masterTask = Guilds::MasterTaskOf(guid) == GuildRules::MasterTask::None
                                 ? 0
                                 : NewRpgInternal::PayableMasterTask(bot, NewRpgInternal::CopperKept(botAI));
    if (WorldTravel::LevelRose(measure.MasterSpoken, static_cast<WorldTravel::NeedLevel>(masterTask)))
    {
        if (probe)
            ProbeCheck(botAI, "fired guild_master");
        return true;
    }

    // The gear and the needs list at each look only (WU27: a full snapshot and the needs per check otherwise)
    if (!WorldTravel::LookDue(measure, nowMs))
        return false;
    WorldTravel::NeedLevel const repair = WorldTravel::RepairLevelOf(bot);
    using WorldTravel::NeedLevel;
    bool const repairRose = WorldTravel::LevelRose(measure.RepairSpoken, repair) && repair >= NeedLevel::Pressing;
    bool const needed = WorldTravel::NeedErrandWanted(botAI);
    bool const needsRose = WorldTravel::LevelRose(measure.NeedsSpoken, needed ? NeedLevel::Pressing : NeedLevel::None);
    if (probe)
        ProbeCheck(botAI, Acore::StringFormat("look repair {} need {} index {}", WorldTravel::NeedLevelWord(repair),
                                              needed ? 1 : 0, Planner::UpkeepIndexReady() ? 1 : 0));
    // What a guildmate waits for speaks at each new step of it: the mail, then the craft, then the mail (guilds WGU4c)
    uint8 const favour = FavourOf(botAI);
    bool const favourNew = favour && favour != measure.FavourSpoken;
    measure.FavourSpoken = favour;
    return repairRose || needsRose || favourNew;
}
