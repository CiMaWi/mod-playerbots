/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "QuestGroupBoard.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string_view>
#include <unordered_map>

#include "Chat.h"
#include "EventLog.h"
#include "GoalModel.h"
#include "Group.h"
#include "GroupMgr.h"
#include "GroupPurposeMgr.h"
#include "GroupRoute.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "PlannerQuestInternal.h"
#include "PlannerRouteCost.h"
#include "PlannerService.h"
#include "PlannerSnapshot.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "QuestGroupConfig.h"
#include "RandomPlayerbotMgr.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "TravelGraph.h"

namespace
{
using GroupPurposeRules::Kind;
using GroupPurposeRules::Purpose;

// Why the bot cannot be a member of a new questing group with the first one, else empty
std::string_view Refusal(Player* bot, Player* first, GroupPurposeMgr const& purposes)
{
    if (!bot || !GET_PLAYERBOT_AI(bot) || IsSelfBot(bot) || !sRandomPlayerbotMgr.IsRandomBot(bot))
        return "not an online random bot";
    if (bot->GetGroup())
        return "in a group";
    if (bot->InBattleground() || bot->InArena())
        return "in a battleground";
    if (purposes.ByAsker(bot->GetGUID().GetCounter()))
        return "has a live purpose";
    if (bot->GetMapId() != first->GetMapId())
        return "on another map";
    return {};
}

// A member's plan inputs as its goals job had them: immutable copies, shared with the group's jobs that read them
struct Inputs
{
    std::shared_ptr<Planner::Snapshot const> snapshot;
    std::shared_ptr<Planner::Goals::Situation const> situation;
};

// A roster member's name for the console (its guid while it is offline)
std::string NameOfGuid(uint64 guid)
{
    if (Player const* player = ObjectAccessor::FindConnectedPlayer(ObjectGuid(guid)))
        return player->GetName();
    return std::to_string(ObjectGuid(guid).GetCounter());
}

uint32 FirstNode(Planner::Goals::RoutePlan const* route)
{
    return route && !route->orders.empty() ? route->orders.front().node : 0;
}

constexpr float KEY_CELL_YARDS = 100.0f;

// What the shared plan reads of a member's inputs (GroupRoute::Build: its listing, ask and first walk), as one key: an
// own moment whose key is the one last counted leaves the group's plan current (run 1 of WS13a-2: idle members' moments
// asked a new plan each, a group of four went through four versions in 20 s without a credit or a step)
uint64 InputsKey(Planner::Snapshot const& snapshot, Planner::Goals::Situation const& situation)
{
    uint64 key = 1469598103934665603ull;
    auto const mix = [&key](uint64 value) { key = (key ^ value) * 1099511628211ull; };
    mix(snapshot.level);
    mix(snapshot.position.map);
    mix(snapshot.zone);
    mix(static_cast<uint64>(static_cast<int64>(std::floor(snapshot.position.x / KEY_CELL_YARDS))));
    mix(static_cast<uint64>(static_cast<int64>(std::floor(snapshot.position.y / KEY_CELL_YARDS))));
    for (Planner::QuestSlot const& slot : snapshot.quests)
    {
        mix(slot.quest);
        mix(slot.state);
        for (uint16 const counter : slot.counters)
            mix(counter);
        for (uint16 const item : slot.items)
            mix(item);
    }
    mix(snapshot.quests.size());
    for (uint32 const quest : situation.givenUpQuests)
        mix(quest);
    mix(situation.givenUpQuests.size());
    for (uint32 const quest : situation.setAsideQuests)
        mix(quest);
    mix(situation.setAsideQuests.size());
    for (uint32 const node : situation.remembered.dry)
        mix(node);
    for (uint32 const node : situation.remembered.shut)
        mix(node);
    mix(situation.remembered.dry.size());
    mix(situation.remembered.shut.size());
    mix(situation.remembered.emptied.size());
    mix(situation.fieldOrderNode);
    mix(situation.sickSafePlace ? 1 : 0);
    return key;
}
}  // namespace

// A published shared plan: the inputs it answers, its roster (sorted guids), the group's route and each member's
// projection in roster order (GroupRoute::Plan::members)
struct QuestGroupBoard::Published
{
    uint32 version = 0;  // set at the publish: the entry's count of plans
    uint64 inputSeq = 0;
    std::vector<uint64> roster;
    std::shared_ptr<Planner::Goals::RoutePlan const> route;
    std::vector<std::shared_ptr<Planner::Goals::RoutePlan const>> shares;
    // WS13b: the members away when its job was asked (bit i: roster[i]); a wait: the away members with work at the
    // first stop while no present member has any there (0: no wait), and that stop; moved: the job left the members
    // waited for out. Set at the publish: the entry's counts of waits and moves so far and its last wait's stop and
    // members waited for, so a member that took no plan of a wait or of its move still writes each once
    uint8 away = 0;
    uint32 wait = 0;
    uint32 waitNode = 0;
    bool moved = false;
    uint32 waits = 0;
    uint32 moves = 0;
    uint32 lastWaitNode = 0;
    uint32 lastWaitCount = 0;
};

struct QuestGroupBoard::State
{
    struct Member
    {
        Inputs inputs;
        uint64 key = 0;           // InputsKey of the inputs it last marked the plan old with
        uint32 asked = 0;         // the version of the share its newest job read (0: none)
        uint32 held = 0;          // the version of the share in the plan it took last
        uint32 heldNode = 0;      // that plan's first stop
        bool shareAsked = false;  // ShareWaiting asked its plan for a newer share; the next Write clears it
        // WS13b: away by the board's view, since when (getMSTime, 0: present; WS13c's leave reads it), and whether a
        // wait for it ended (the plan moved on): left out of the jobs until it is back
        bool away = false;
        uint32 awaySince = 0;
        bool waitedOut = false;
        // The plan its newest job read: whether it held a share of it, the group's counts of waits and moves then,
        // the last wait's stop and members waited for, and whether the member was away in it; the counts it wrote
        // its rows for (a member away in a wait, or waited for at a move, writes none for them)
        bool shared = false;
        uint32 askedWaits = 0;
        uint32 askedMoves = 0;
        uint32 askedWaitNode = 0;
        uint32 askedWaitCount = 0;
        bool askedAway = false;
        uint32 heldWaits = 0;
        uint32 heldMoves = 0;
    };
    struct Entry
    {
        uint64 token = 0;  // new with each roster: a job asked for another roster publishes nothing
        std::vector<uint64> roster;
        std::unordered_map<uint64, Member> members;
        uint64 inputSeq = 0;  // the newest inputs' count (writes that only fetch a share do not count)
        uint64 inFlight = 0;  // the job out (its id), 0: none
        uint32 versions = 0;
        uint32 jobs = 0;
        uint32 dropped = 0;  // answers for an older roster, not published
        uint32 failed = 0;   // builds that gave no plan (members on two maps, data not ready)
        std::shared_ptr<Published const> published;
        // WS13b: who is away (bit i: roster[i]); the wait: its first plan's publish (getMSTime, never 0; 0: none), the
        // count of waits and the stop it holds; `moving`: it lasted WaitSeconds, the next plan leaves the members
        // waited for out; the stop a moved plan left, shut in every member's memory while the published first stop is
        // the moved plan's (`movedNode`)
        uint8 away = 0;
        uint32 waitFrom = 0;
        uint32 waits = 0;
        uint32 moves = 0;
        uint32 waitCount = 0;  // the last wait's members waited for
        uint32 waitNode = 0;
        bool moving = false;
        uint32 leftNode = 0;
        uint32 movedNode = 0;
    };

    std::mutex mutex;
    std::unordered_map<uint32, Entry> groups;
    std::unordered_map<uint64, uint32> memberGroup;
    uint64 ids = 0;  // tokens and job ids
};

QuestGroupBoard::QuestGroupBoard() : _state(std::make_unique<State>()) {}

QuestGroupBoard::~QuestGroupBoard() = default;

QuestGroupBoard::Share QuestGroupBoard::Write(uint32 group, uint64 member, std::vector<uint64> roster, uint8 known,
                                              uint8 away, Planner::Snapshot const& snapshot,
                                              Planner::Goals::Situation const& situation)
{
    Share share;
    if (!group || std::find(roster.begin(), roster.end(), member) == roster.end())
        return share;
    Inputs inputs{std::make_shared<Planner::Snapshot const>(snapshot),
                  std::make_shared<Planner::Goals::Situation const>(situation)};
    uint64 const key = InputsKey(snapshot, situation);

    std::vector<Inputs> asked;  // the job's inputs in roster order, when one goes out
    std::vector<uint64> jobRoster;
    uint8 jobAway = 0;
    bool moving = false;
    uint32 leftNode = 0;
    uint64 job = 0;
    uint64 token = 0;
    uint64 inputSeq = 0;
    {
        std::lock_guard<std::mutex> lock(_state->mutex);
        State::Entry& entry = _state->groups[group];
        if (!entry.token || entry.roster != roster)
        {
            // A new roster: the members gone leave, the plan goes; a job out keeps its flag until it answers (never two
            // at once) and publishes nothing (its token)
            for (auto it = entry.members.begin(); it != entry.members.end();)
                if (std::find(roster.begin(), roster.end(), it->first) == roster.end())
                {
                    _state->memberGroup.erase(it->first);
                    it = entry.members.erase(it);
                }
                else
                    ++it;
            entry.token = ++_state->ids;
            entry.roster = roster;
            entry.published.reset();
            ++entry.inputSeq;
            entry.away = 0;
            entry.waitFrom = 0;
            entry.moving = false;
            entry.leftNode = 0;
            entry.movedNode = 0;
            for (auto& [guid, mate] : entry.members)
                mate.away = false;
        }
        _state->memberGroup[member] = group;
        State::Member& own = entry.members[member];  // element references outlive the map's rehashes
        // WS13b: who is away, by the writer's view of the members it judges; a change marks the plan old, and a member
        // back is waited for again at its next absence
        uint8 const newAway = static_cast<uint8>((entry.away & ~known) | (away & known));
        if (newAway != entry.away)
        {
            uint32 const now = std::max<uint32>(getMSTime(), 1);
            for (size_t i = 0; i < roster.size() && i < 8; ++i)
            {
                State::Member& mate = entry.members[roster[i]];
                bool const gone = (newAway >> i) & 1;
                if (gone && !mate.away)
                    mate.awaySince = now;
                if (!gone)
                {
                    mate.awaySince = 0;
                    mate.waitedOut = false;
                }
                mate.away = gone;
            }
            entry.away = newAway;
            ++entry.inputSeq;
        }
        bool const selfAway = own.away;
        // A job that fetches a new share (ShareWaiting asked it) marks nothing old: its walk since the last write would
        // ask the next plan, whose share the others fetch with their walks, without end (run 2: a pair at its camp went
        // through four versions in 12 s). Its inputs are still the newest the next job reads, and its own next moment
        // counts what changed since the key last counted
        bool const fetch = own.shareAsked;
        own.shareAsked = false;
        // An away member's own write keeps the inputs it had: its needs hold the stop it left (WS13b)
        bool const keep = own.inputs.snapshot && selfAway;
        if (!own.inputs.snapshot || (!fetch && !keep && own.key != key))
        {
            ++entry.inputSeq;
            own.key = key;
        }
        if (!keep)
            own.inputs = std::move(inputs);

        // A member the plan left out reads its version too, so ShareWaiting asks it no fetch it cannot have
        own.shared = false;
        own.asked = 0;
        if (Published const* published = entry.published.get())
        {
            own.asked = published->version;
            own.askedWaits = published->waits;
            own.askedMoves = published->moves;
            own.askedWaitNode = published->lastWaitNode;
            own.askedWaitCount = published->lastWaitCount;
            own.askedAway = false;
            for (size_t i = 0; i < published->roster.size() && i < published->shares.size(); ++i)
                if (published->roster[i] == member)
                {
                    share.route = published->shares[i];
                    share.version = published->version;
                    own.shared = true;
                    own.askedAway = (published->away >> i) & 1;
                }
        }

        // Every member has written or is away (one that went away before its first write is left out); the members
        // waited for until the plan moved on stay out while they are away
        bool const complete =
            std::all_of(roster.begin(), roster.end(),
                        [&entry](uint64 guid)
                        {
                            auto const it = entry.members.find(guid);
                            return it != entry.members.end() && (it->second.inputs.snapshot || it->second.away);
                        });
        if (complete && !entry.inFlight && (!entry.published || entry.published->inputSeq < entry.inputSeq))
        {
            for (uint64 guid : roster)
            {
                State::Member const& mate = entry.members[guid];
                if (!mate.inputs.snapshot || (mate.away && mate.waitedOut))
                    continue;
                if (mate.away && jobRoster.size() < 8)
                    jobAway |= static_cast<uint8>(1u << jobRoster.size());
                jobRoster.push_back(guid);
                asked.push_back(mate.inputs);
            }
            if (!jobRoster.empty())
            {
                job = ++_state->ids;
                entry.inFlight = job;
                ++entry.jobs;
                token = entry.token;
                inputSeq = entry.inputSeq;
                moving = entry.moving;
                leftNode = entry.leftNode;
            }
        }
        _members.store(static_cast<uint32>(_state->memberGroup.size()), std::memory_order_relaxed);
    }
    if (!job)
        return share;

    // The group's job (WS.34): the published data taken here, on the member's thread, as a goals job takes it; the
    // build on a worker over copies of the members' inputs, its answer published by the job itself
    Planner::QuestJobData data = Planner::QuestJobDataNow();
    Planner::RouteCostInputs route = Planner::RouteCostInputsNow();
    bool const posted = Planner::Pool().Post(
        [this, group, job, token, inputSeq, moving, leftNode, jobAway, jobRoster = std::move(jobRoster),
         asked = std::move(asked), data = std::move(data), route = std::move(route)]
        {
            auto const started = std::chrono::steady_clock::now();
            std::shared_ptr<Published> published;
            try
            {
                if (data.quests && data.nodes)
                {
                    TravelGraph const& graph = TravelGraph::Instance();
                    size_t const count = asked.size();
                    // Reserved: the members point into these
                    std::vector<Planner::RouteContext> contexts;
                    std::vector<Planner::Goals::Situation> situations;
                    std::vector<Planner::GroupRoute::Member> members;
                    contexts.reserve(count);
                    situations.reserve(count);
                    members.reserve(count);
                    for (Inputs const& member : asked)
                    {
                        Planner::Snapshot const& snapshot = *member.snapshot;
                        situations.push_back(*member.situation);
                        // No far lane: a group's far routes are not priced (GroupRoute::Build), so none is picked
                        situations.back().routeMoves = false;
                        // WS13b: the stop a moved plan left stays behind the group until its first stop changes
                        if (leftNode)
                            situations.back().remembered.shut.push_back(leftNode);
                        contexts.push_back(data.Context(Planner::JobTravel(route, snapshot.route)));
                        contexts.back().weights =
                            Planner::Goals::RouteWeightsFor(Planner::Goals::Prepare(snapshot, situations.back()));
                    }
                    for (size_t i = 0; i < count; ++i)
                        members.push_back(
                            {asked[i].snapshot.get(), &contexts[i], &situations[i],
                             Planner::GroupRoute::MemberSearch(graph, asked[i].snapshot->route, route, count)});
                    Planner::GroupRoute::Plan plan = Planner::GroupRoute::Build(graph, *data.nodes, members);
                    if (plan.members.size() == count)
                    {
                        published = std::make_shared<Published>();
                        published->inputSeq = inputSeq;
                        published->roster = jobRoster;
                        published->away = jobAway;
                        published->moved = moving;
                        // WS13b: a wait when no present member has own work at the first stop and away members do
                        bool presentWork = false;
                        uint32 awayWork = 0;
                        for (size_t i = 0; i < count; ++i)
                        {
                            Planner::GroupRoute::MemberRoute const& own = plan.members[i].route;
                            if (own.help.empty() || own.help.front())
                                continue;
                            if ((jobAway >> i) & 1)
                                ++awayWork;
                            else
                                presentWork = true;
                        }
                        if (!presentWork && awayWork && !moving)
                        {
                            published->wait = awayWork;
                            published->waitNode = FirstNode(&plan.route);
                        }
                        for (Planner::GroupRoute::MemberShare const& member : plan.members)
                        {
                            // Its own orders at every stop (or a help order), the group's figures otherwise
                            auto own = std::make_shared<Planner::Goals::RoutePlan>(plan.route);
                            own->orders = member.route.orders;
                            own->worth = member.route.worth;
                            for (size_t f = 0; f < own->farRoutes.size() && f < member.farShares.size(); ++f)
                            {
                                own->farRoutes[f].orders = member.farShares[f].orders;
                                own->farRoutes[f].worth = member.farShares[f].worth;
                            }
                            published->shares.push_back(std::move(own));
                        }
                        published->route = std::make_shared<Planner::Goals::RoutePlan const>(std::move(plan.route));
                    }
                }
            }
            catch (...)
            {
                published.reset();
            }
            Publish(group, job, token, moving, std::move(published));
            if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "planner qgroup plan"))
                row->Record(static_cast<uint64>(std::max<long long>(
                    std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started)
                        .count(),
                    0)));
        });
    if (!posted)
        Publish(group, job, token, moving, nullptr);
    return share;
}

void QuestGroupBoard::Publish(uint32 group, uint64 job, uint64 token, bool moving, std::shared_ptr<Published> published)
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    auto const it = _state->groups.find(group);
    if (it == _state->groups.end())
        return;  // the purpose ended (Forget)
    State::Entry& entry = it->second;
    if (entry.inFlight == job)
        entry.inFlight = 0;
    if (entry.token != token)
    {
        ++entry.dropped;
        return;
    }
    if (!published)
    {
        ++entry.failed;  // a moving job's failure keeps `moving`: the next plan moves on
        return;
    }
    published->version = ++entry.versions;
    uint32 const first = FirstNode(published->route.get());
    if (moving)
    {
        // The wait ended: the stop left stays behind the group while its first stop is this plan's
        entry.moving = false;
        entry.waitFrom = 0;
        entry.leftNode = first && first != entry.waitNode ? entry.waitNode : 0;
        entry.movedNode = first;
        ++entry.moves;
    }
    else
    {
        // A wait's first plan starts its clock; a plan of the same wait keeps it (its members wrote its row)
        if (published->wait)
        {
            if (!entry.waitFrom && !entry.moving)
            {
                entry.waitFrom = std::max<uint32>(getMSTime(), 1);
                ++entry.waits;
                entry.waitNode = published->waitNode;
                entry.waitCount = published->wait;
                // A member away in it writes no wait row
                for (size_t i = 0; i < published->roster.size() && i < 8; ++i)
                    if ((published->away >> i) & 1)
                        entry.members[published->roster[i]].heldWaits = entry.waits;
            }
        }
        else if (!entry.moving)
            entry.waitFrom = 0;
        if (entry.leftNode && first != entry.movedNode)
            entry.leftNode = 0;
    }
    published->waits = entry.waits;
    published->moves = entry.moves;
    published->lastWaitNode = entry.waitNode;
    published->lastWaitCount = entry.waitCount;
    entry.published = std::move(published);
}

bool QuestGroupBoard::ShareWaiting(uint64 member, uint8 known, uint8 away)
{
    if (!_members.load(std::memory_order_relaxed))
        return false;
    std::lock_guard<std::mutex> lock(_state->mutex);
    auto const group = _state->memberGroup.find(member);
    if (group == _state->memberGroup.end())
        return false;
    auto const found = _state->groups.find(group->second);
    if (found == _state->groups.end())
        return false;
    State::Entry& entry = found->second;
    // WS13b: who is away changed by this member's view; its write marks the plan old
    if ((entry.away ^ away) & known)
        return true;
    // The bound: a wait ends at WaitSeconds; the next plan leaves the members waited for out
    if (entry.waitFrom && !entry.moving &&
        Planner::QuestGroupRules::MovesOn(false, true, getMSTimeDiff(entry.waitFrom, getMSTime()) / IN_MILLISECONDS,
                                          QuestGroupConfigStorage()))
    {
        entry.moving = true;
        ++entry.inputSeq;
        for (auto& [guid, mate] : entry.members)
            if (mate.away)
            {
                // Waited for: it writes neither this wait nor the move to come
                mate.waitedOut = true;
                mate.heldWaits = entry.waits;
                mate.heldMoves = entry.moves + 1;
            }
        return true;
    }
    if (!entry.published)
        return false;
    auto const own = entry.members.find(member);
    if (own == entry.members.end() || own->second.shareAsked || own->second.asked >= entry.published->version)
        return false;
    own->second.shareAsked = true;
    return true;
}

QuestGroupBoard::Took QuestGroupBoard::Taken(uint64 member, uint32 firstNode)
{
    Took took;
    if (!_members.load(std::memory_order_relaxed))
        return took;
    std::lock_guard<std::mutex> lock(_state->mutex);
    auto const group = _state->memberGroup.find(member);
    if (group == _state->memberGroup.end())
        return took;
    auto const entry = _state->groups.find(group->second);
    if (entry == _state->groups.end())
        return took;
    auto const own = entry->second.members.find(member);
    if (own == entry->second.members.end())
        return took;
    State::Member& state = own->second;
    bool const newer = state.asked > state.held && state.shared;
    state.held = state.asked;
    state.heldNode = firstNode;
    if (newer)
    {
        took.version = state.held;
        took.node = firstNode;
        // WS13b: a present member writes each wait and each move once, also one whose plans skipped them
        if (state.askedWaits > state.heldWaits)
        {
            if (!state.askedAway)
            {
                took.wait = std::max<uint32>(state.askedWaitCount, 1);
                took.waitNode = state.askedWaitNode;
            }
            state.heldWaits = state.askedWaits;
        }
        if (state.askedMoves > state.heldMoves)
        {
            took.moved = !state.askedAway;
            state.heldMoves = state.askedMoves;
        }
    }
    return took;
}

void QuestGroupBoard::Forget(uint32 group)
{
    PLAYERBOT_CHECK_WORLD_THREAD("QuestGroupBoard::Forget");
    std::lock_guard<std::mutex> lock(_state->mutex);
    auto const it = _state->groups.find(group);
    if (it == _state->groups.end())
        return;
    for (auto const& [guid, member] : it->second.members)
        _state->memberGroup.erase(guid);
    _state->groups.erase(it);
    _members.store(static_cast<uint32>(_state->memberGroup.size()), std::memory_order_relaxed);
}

std::string QuestGroupBoard::Form(std::vector<Player*> const& bots)
{
    PLAYERBOT_CHECK_WORLD_THREAD("QuestGroupBoard::Form");
    if (bots.size() < MIN_MEMBERS || bots.size() > MAX_MEMBERS)
        return "a questing group has 2 to 4 members";

    GroupPurposeMgr& purposes = GroupPurposeMgr::Instance();
    for (size_t i = 0; i < bots.size(); ++i)
    {
        Player* const bot = bots[i];
        std::string_view const wrong = Refusal(bot, bots[0], purposes);
        if (!wrong.empty())
            return (bot ? bot->GetName() : std::string("?")) + " is " + std::string(wrong);
        for (size_t j = 0; j < i; ++j)
            if (bots[j] == bot)
                return bot->GetName() + " is named twice";
    }

    // No master, no summon, no invitation (as assembly joins): the first holds the leader flag
    Group* group = new Group;
    if (!group->Create(bots[0]))
    {
        delete group;
        return "the group could not be made";
    }
    sGroupMgr->AddGroup(group);
    for (size_t i = 1; i < bots.size(); ++i)
    {
        if (group->AddMember(bots[i]))
            continue;
        // It has no purpose yet: its disband ends nothing
        group->Disband(true);
        return bots[i]->GetName() + " was refused by the group";
    }

    // WS.27: loot free for all, so a member's tagged kill and its loot are open to every member (set after Create,
    // which stores group loot: a restart's group comes back with that)
    group->SetLootMethod(FREE_FOR_ALL);
    group->SendUpdate();

    GroupPurposeRules::SetOrder order;
    order.kind = Kind::Questing;
    order.map = bots[0]->GetMapId();
    order.x = bots[0]->GetPositionX();
    order.y = bots[0]->GetPositionY();
    order.z = bots[0]->GetPositionZ();
    order.seconds = 0;
    std::string const refused = purposes.Set(bots[0], order);
    if (!refused.empty())
    {
        group->Disband(true);
        return refused;
    }

    uint32 const id = group->GetGUID().GetCounter();
    std::string names;
    for (Player* bot : bots)
    {
        EventLog::Emit(bot, EventLog::EventType::QuestGroup, "formed", id, static_cast<int64>(bots.size()));
        names += (names.empty() ? "" : ",") + bot->GetName();
    }
    LOG_INFO("playerbots", "Quest group: {} formed ({})", id, names);
    return "";
}

bool QuestGroupBoard::HandleFormCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("QuestGroupBoard::HandleFormCommand");
    std::vector<Player*> bots;
    for (std::string_view const word : GroupPurposeRules::Words(args ? args : ""))
    {
        std::string const name(word);
        Player* bot = ObjectAccessor::FindPlayerByName(name);
        if (!bot)
        {
            handler->SendErrorMessage("QGROUP form: refused, {} is not online", name);
            return false;
        }
        bots.push_back(bot);
    }

    std::string const refused = Instance().Form(bots);
    if (!refused.empty())
    {
        handler->SendErrorMessage("QGROUP form: refused, {}", refused);
        return false;
    }

    Group const* group = bots[0]->GetGroup();
    handler->PSendSysMessage("QGROUP form: group {} formed, {} members", group ? group->GetGUID().GetCounter() : 0,
                             bots.size());
    return true;
}

bool QuestGroupBoard::HandleListCommand(ChatHandler* handler, char const* /*args*/)
{
    PLAYERBOT_CHECK_WORLD_THREAD("QuestGroupBoard::HandleListCommand");
    uint32 count = 0;
    for (Purpose const* purpose : GroupPurposeMgr::Instance().All())
    {
        if (purpose->kind != Kind::Questing)
            continue;

        ++count;
        std::string members;
        if (Group const* group = sGroupMgr->GetGroupByGUID(purpose->group))
            for (Group::MemberSlot const& slot : group->GetMemberSlots())
                members += (members.empty() ? "" : ",") + slot.name;
        handler->PSendSysMessage("QGROUP {}: state {} members {}", purpose->group,
                                 GroupPurposeRules::StateWord(purpose->state), members.empty() ? "-" : members);
    }
    handler->PSendSysMessage("QGROUP list: {} groups", count);
    return true;
}

bool QuestGroupBoard::HandleCheckCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("QuestGroupBoard::HandleCheckCommand");
    std::vector<std::string_view> const words = GroupPurposeRules::Words(args ? args : "");
    if (words.empty())
    {
        handler->SendErrorMessage(
            "QGROUP check: usage check <bot> [members=N] [version=V] [held=yes|no] [shared=yes|no]");
        return false;
    }
    std::string const name(words.front());
    Player* bot = ObjectAccessor::FindPlayerByName(name);
    if (!bot)
    {
        handler->SendErrorMessage("QGROUP check: {} is not online", name);
        return false;
    }

    Group const* group = bot->GetGroup();
    uint32 const id = group ? group->GetGUID().GetCounter() : 0;
    uint64 const self = bot->GetGUID().GetRawValue();
    QuestGroupBoard& board = Instance();
    std::lock_guard<std::mutex> lock(board._state->mutex);
    auto const found = board._state->groups.find(id);
    State::Entry const* entry = found != board._state->groups.end() ? &found->second : nullptr;
    Published const* published = entry ? entry->published.get() : nullptr;
    uint32 const version = published ? published->version : 0;
    uint32 const node = published ? FirstNode(published->route.get()) : 0;

    // A member holds the plan when its last plan taken read this version and begins at the shared first stop
    auto const holds = [entry, version, node](uint64 guid)
    {
        if (!entry || !version)
            return false;
        auto const it = entry->members.find(guid);
        return it != entry->members.end() && it->second.held == version && it->second.heldNode == node;
    };
    std::string held;
    size_t holding = 0;
    size_t written = 0;
    if (entry)
        for (uint64 guid : entry->roster)
        {
            auto const it = entry->members.find(guid);
            bool const has = it != entry->members.end();
            written += has && it->second.inputs.snapshot ? 1 : 0;
            holding += holds(guid) ? 1 : 0;
            held += Acore::StringFormat("{}{}:{}:{}", held.empty() ? "" : ",", NameOfGuid(guid),
                                        has ? it->second.held : 0, has ? it->second.heldNode : 0);
        }
    size_t const members = entry ? entry->roster.size() : 0;
    std::string const facts = Acore::StringFormat(
        "group {} members {} inputs {} version {} node {} stops {} jobs {} out {} dropped {} failed {} held {} away {} "
        "waits {} waiting {} left {}",
        id, members, written, version, node, published && published->route ? published->route->orders.size() : 0,
        entry ? entry->jobs : 0, entry && entry->inFlight ? 1 : 0, entry ? entry->dropped : 0,
        entry ? entry->failed : 0, held.empty() ? "-" : held, entry ? static_cast<uint32>(entry->away) : 0,
        entry ? entry->waits : 0, entry && entry->waitFrom ? 1 : 0, entry ? entry->leftNode : 0);

    std::string gaps;
    auto const gap = [&gaps](std::string const& text) { gaps += (gaps.empty() ? "" : ", ") + text; };
    for (size_t i = 1; i < words.size(); ++i)
    {
        std::string_view const word = words[i];
        size_t const equals = word.find('=');
        std::string_view const key = word.substr(0, equals);
        std::string_view const value = equals == std::string_view::npos ? std::string_view{} : word.substr(equals + 1);
        if (key == "members")
        {
            if (std::to_string(members) != value)
                gap(Acore::StringFormat("members {} not {}", members, value));
        }
        else if (key == "version")
        {
            if (std::to_string(version) != value)
                gap(Acore::StringFormat("version {} not {}", version, value));
        }
        else if (key == "held" && (value == "yes" || value == "no"))
        {
            if (holds(self) != (value == "yes"))
                gap(Acore::StringFormat("held {}", holds(self) ? "yes" : "no"));
        }
        else if (key == "shared" && (value == "yes" || value == "no"))
        {
            bool const shared = entry && version && holding == members;
            if (shared != (value == "yes"))
                gap(Acore::StringFormat("shared {} ({} of {} hold version {})", shared ? "yes" : "no", holding, members,
                                        version));
        }
        else
        {
            handler->SendErrorMessage("QGROUP check: unknown {}", std::string(word));
            return false;
        }
    }

    std::string const reply = gaps.empty()
                                  ? Acore::StringFormat("FIXTURE check {}: ok, {}", bot->GetName(), facts)
                                  : Acore::StringFormat("FIXTURE check {}: gap, {}; {}", bot->GetName(), gaps, facts);
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
    return true;
}
