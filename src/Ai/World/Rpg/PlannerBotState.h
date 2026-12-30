/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PLANNERBOTSTATE_H
#define PLAYERBOTS_PLANNERBOTSTATE_H

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Define.h"
#include "ObjectGuid.h"
#include "StallNet.h"

namespace Planner::GoalApply
{
struct BotGoals;  // GoalInterface.h
}

namespace Planner::QuestFields
{
class KillValues;  // KillValues.h
}

namespace Planner
{
struct SubmitKept;  // PlannerSubmitKept.h
// The planner's view of the bot (PlayerbotAI::planner; Planner::PlannerHook, PlannerService.cpp). A reset starts it
// fresh with the status, and keeps it where a held trip keeps the status over a map change (StatusEnd::ResetOf)
// Why a job is asked for (BotState::AskPlan). The planner counts its jobs by it (`planner status`, the PerfMonitor
// rows `planner ask <word>`), so a night shows which asks could be saved
enum Ask : uint8
{
    ASK_SITUATION = 1 << 0,   // level, zone, life or group changed, or a place the plan rests on (SituationChanged)
    ASK_STATUS_END = 1 << 1,  // a status ended and left the bot idle
    ASK_OTHER = 1 << 2,       // a due stop the snapshot left out, a test's order, the bridge's resume, a quest ready
    ASK_STALL = 1 << 3,       // questing-4 QU35: the stall net (StallNet.h), no progress for STALL_MINUTES
};

// Logic cost LI19: who asked for a plan (BotState::AskPlan); counted per job (PerfMonitor rows `planner asker:`),
// decides nothing
enum class Asker : uint8
{
    Level,
    Zone,
    Sick,
    Life,
    Group,
    Purpose,
    Scope,
    Share,
    Wish,
    Offers,
    Meeting,
    PvpPlace,
    Gather,
    Arrive,
    Inventory,
    Assembly,
    Death,
    StatusEnd,
    Strength,
    Session,
    SickOpen,
    Pickup,
    Bags,
    Business,
    StatusOver,
    Idle,
    Invite,
    OrderEnd,
    PlanMoment,
    Taken,
    StartOption,
    FarArrival,
    NodeMemory,
    NodeEmpty,
    RespawnHold,
    QuestReady,
    Stall,
    Refused,
    Lost,
    Fallback,
    Bridge,
    Test,
    GroupMoment,
    Count
};

constexpr std::array<char const*, static_cast<std::size_t>(Asker::Count)> ASKER_WORDS = {
    "level",       "zone",         "sick",         "life",        "group",       "purpose",    "scope",
    "share",       "company wish", "offers",       "meeting",     "pvp place",   "gather",     "travel arrive",
    "inventory",   "assembly",     "death",        "status end",  "strength",    "session",    "sick open",
    "pickup",      "bags",         "business",     "status over", "idle",        "invite",     "order end",
    "plan moment", "plan taken",   "start option", "far arrival", "node memory", "node empty", "respawn hold",
    "quest ready", "stall",        "refused",      "lost",        "fallback",    "bridge",     "test",
    "group moment"};
static_assert(static_cast<std::size_t>(Asker::Count) <= 64, "BotState::askers has one bit per asker");

// A job's class, one a job: the bot's first, else the strongest reason it was asked for (questing-4 QU35: every job is
// asked for at a moment; no clock asks one)
enum class AskClass : uint8
{
    First,
    Situation,
    Other,
    StatusEnd,  // nothing but a status's end asked for it
    Stall,      // questing-4 QU35: the stall net asked for it (ASK_STALL)
    Count
};

inline AskClass AskClassOf(bool first, uint8 why)
{
    if (first)
        return AskClass::First;
    if (why & ASK_SITUATION)
        return AskClass::Situation;
    if (why & ASK_STALL)
        return AskClass::Stall;
    if (why & ASK_OTHER)
        return AskClass::Other;
    return why & ASK_STATUS_END ? AskClass::StatusEnd : AskClass::Other;
}

// A "wait here" of the bridge and who asked for it (groups-3 GC25); PlayerbotBridge::EndStayIfOver ends it
struct StayOrder
{
    ObjectGuid asker;  // empty: no wait of the bridge's
    uint32 sinceMs{0};
    bool shared{false};  // the asker was in the bot's group when it asked (GC.24)
};

struct BotState
{
    uint32 stateVersion{0};  // counts the bot's situation changes; a result of an older version is not used
    uint32 stateKey{0};      // level, zone, life and group as last seen
    // The group purpose's part of the state key (groups and guilds WS1a), read again only when the purpose view's
    // generation or the bot's group changed
    uint32 purposeGeneration{0};
    uint32 purposeGroup{0};
    uint32 purposeBits{0};
    // Assembly's offers (groups and guilds WS12c): the inbox generation last looked at, the signature of the bot's
    // offers then (a change plans again), and the offers it answered: each is answered once and left out of its next
    // situations; the ones gone from its inbox are dropped, so a take listed here is open (planner-7 PX2b)
    uint32 offerGeneration{0};
    uint64 offerSignature{0};
    struct OfferAnswered
    {
        uint32 asker{0};
        uint32 serial{0};
        bool take{false};
    };
    std::vector<OfferAnswered> offersAnswered;
    // The guild's meeting (guilds WGU3b): when it was last looked at, the start of the one it is time to decide on
    // (MeetingDue; 0 none), and the start and word of the last `attend` row (NoteAttendance)
    uint32 meetingLookMs{0};
    uint32 meetingDue{0};
    uint32 attendStart{0};
    std::string attendWord;
    uint32 lastSnapshotMs{0};  // 0 = none yet
    uint32 jobVersion{0};      // the state version the job that is out was asked at
    bool snapshotDue{true};    // the situation changed or a goal ended since the last snapshot
    // A job is out. Its result is taken before the next one is submitted, unless the situation changed since: that
    // result would be refused, so the next job goes out at once and takes its place in the queue (PlannerHook)
    bool pending{false};
    bool spareNoted{false};              // the job out or due is counted as asked for while the goal went on (OnIdle)
    uint8 dueWhy{0};                     // Ask bits since the last job
    uint64 askers{0};                    // Asker bits since the last job
    AskClass jobClass{AskClass::First};  // of the job that is out
    // Questing-4 QU34: breaking moments since the last plan taken (GoalApply::OrderAtPlan): the order reported its node
    // as seen empty (questing-3 QT30, NodeSeenEmpty), the bot died (PlayerbotAI::
    // DoNextAction)
    bool emptied{false};
    bool died{false};
    bool stalled{false};  // questing-4 QU35: the stall net asked (StepStallNet), a breaking moment too
    StallNet stallNet;    // its window
    std::shared_ptr<Planner::GoalApply::BotGoals> goals;  // the goal and plan of a planner bot (WT16)
    // The bridge's "wait here" the bot holds, any bot's (GC25); the next AI check ends one without the strategy
    StayOrder stayOrder;
    // Questing-2 QS25b: what a kill or use of each kind is worth to the bot's open needs, built from them on its thread
    // (NewRpgInternal::KeepKillValues); null: none built yet
    std::shared_ptr<Planner::QuestFields::KillValues const> killValues;
    SubmitKept* submit{nullptr};  // logic cost LH13: the goals submit's kept answers, set only while GoalsInputsOf runs

    void AskPlan(uint8 why, Asker who)
    {
        snapshotDue = true;
        dueWhy |= why;
        askers |= uint64(1) << static_cast<uint8>(who);
    }
};
}  // namespace Planner

#endif
