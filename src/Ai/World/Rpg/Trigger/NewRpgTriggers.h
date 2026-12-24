/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NEWRPGTRIGGERS_H
#define PLAYERBOTS_NEWRPGTRIGGERS_H

#include "NewRpgStrategy.h"
#include "Trigger.h"

class NewRpgStatusTrigger : public Trigger
{
public:
    NewRpgStatusTrigger(PlayerbotAI* botAI, NewRpgStatus status = RPG_IDLE)
        : Trigger(botAI, "new rpg status"), status(status)
    {
    }
    bool IsActive() override;

protected:
    NewRpgStatus status;
};

// The bot's status holds a trip (StatusEnd::WhoActsFirst, WT64f): the route follower ("new rpg travel") steps it
// ahead of the holder's executor until it ends
class TripHeldTrigger : public Trigger
{
public:
    TripHeldTrigger(PlayerbotAI* botAI) : Trigger(botAI, "trip held") {}
    bool IsActive() override;
};

// A ghost's trip is held (RpgStatus::BeginGhostTrip): the dead engine's step of the route follower
class GhostTripHeldTrigger : public Trigger
{
public:
    GhostTripHeldTrigger(PlayerbotAI* botAI) : Trigger(botAI, "ghost trip held") {}
    bool IsActive() override;
};

// The bot holds a kill on the way (economy EC9b, GatherPassBy::HoldsKill) and has no loot window open (planner PX3)
class KillOnTheWayTrigger : public Trigger
{
public:
    KillOnTheWayTrigger(PlayerbotAI* botAI) : Trigger(botAI, "kill on the way") {}
    bool IsActive() override;
};

// A follower's step at its master's vessel has work (NewRpgInternal::FollowAboardDue, WT70d-b): the "follow aboard"
// action
class FollowAboardTrigger : public Trigger
{
public:
    FollowAboardTrigger(PlayerbotAI* botAI) : Trigger(botAI, "follow aboard") {}
    bool IsActive() override;
};

namespace WorldTravel
{
// A persistent bot alone in the open world, alive, out of combat and not sick, in an RPG status an errand may interrupt
// (UpkeepRules.h ErrandMayStart). The triggers and the destroy rule share it
bool ErrandMayStart(PlayerbotAI* botAI);
// Map thread, NR3: sick, awareness's recovery over (restored, or its bound passed, AW41) and on a clear point
// (Upkeep::SickErrandOpen). The bot's point is judged only for a sick bot whose recovery is over
bool SickErrandOpen(PlayerbotAI* botAI);
// NR3 (NR.4): the status of a goal recover hands a sick bot over to runs: its errand, its walk to the inn it binds
// at (StartBind's trip) or an order of a route of safe hand-ins and takes (questing-3 QT8, Upkeep::SickGoal). The
// status update keeps it (Upkeep::SickEndsStatus), recover moves the bot no more
bool SickGoalRuns(PlayerbotAI* botAI);
enum class NeedLevel : std::uint8_t;  // ItemWorthRules.h
// Map thread: the repair need's level (UpkeepNeedRules.h RepairLevel); the price pass only for worn gear
NeedLevel RepairLevelOf(Player* bot);
// NQ32: the world log's rise row (upkeep level_rose): the need's word (repair, bags, stock, training) and the level it
// rose to (ref: 1 wanted, 2 pressing, 3 blocking), once per rise (the bags at the trigger's LevelRose; the repair, the
// stock and the training at the plan that first found them). The share of rises to wanted served before pressing is
// needs.sql's
void LogLevelRose(Player* bot, char const* need, NeedLevel level);
// Map thread: a due stock the gold pays a lot of, due training or a riding rank bought (UpkeepNeedRules.h
// AnyErrandDue); one snapshot and needs list, for the trigger's look (LOOK_MS) only
bool NeedErrandWanted(PlayerbotAI* botAI);
}  // namespace WorldTravel

// A persistent bot whose needs' level rose (ItemWorthRules.h LevelRose, NQ29): a planner bot's planner is told; any
// other bot in an RPG status it may leave starts its errand check
class InventoryPressureTrigger : public Trigger
{
public:
    InventoryPressureTrigger(PlayerbotAI* botAI) : Trigger(botAI, "inventory pressure", CHECK_SECONDS) {}
    bool IsActive() override;

private:
    static constexpr int32 CHECK_SECONDS = 30;
};

// A mailbox, bank or craft visit runs (BankMail::BeginVisit: a command or an errand stop starts it): a bool
class VisitActiveTrigger : public Trigger
{
public:
    VisitActiveTrigger(PlayerbotAI* botAI) : Trigger(botAI, "visit active") {}
    bool IsActive() override;
};

#endif
