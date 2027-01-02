/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "QuestGroupBoard.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <mutex>
#include <optional>
#include <string_view>
#include <unordered_map>

#include "AwarenessRules.h"
#include "BotTraitMgr.h"
#include "BotWatch.h"
#include "DungeonAsk.h"
#include "EventLog.h"
#include "FriendMgr.h"
#include "FriendRules.h"
#include "GoalInterface.h"
#include "GoalModel.h"
#include "Group.h"
#include "GroupMgr.h"
#include "GroupPurposeMgr.h"
#include "GroupRoute.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerQuestInternal.h"
#include "PlannerRouteCost.h"
#include "PlannerService.h"
#include "PlannerSnapshot.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "QuestFieldExec.h"
#include "QuestGroupBoardState.h"
#include "QuestGroupConfig.h"
#include "QuestGroupKey.h"
#include "QuestGroupRules.h"
#include "RandomPlayerbotMgr.h"
#include "TestConstraints.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "TraitRules.h"
#include "TravelGraph.h"
#include "WorldLog.h"

using GroupPurposeRules::Kind;
// WS20f2 (WS.84): the purpose's end word is the rule's cause
static_assert(GroupPurposeRules::END_WORDS[static_cast<size_t>(GroupPurposeRules::EndReason::NoPlan)] ==
              std::string_view(Planner::QuestGroupRules::NO_PLAN_CAUSE));

namespace QuestGroupDetail
{
// Groups-guilds WS18g (WS.65): the index of a route's first stop with quest work, past the group's service stop in
// front of it (a visit on the way: the held stop, the wait and the hold's facts read the stop behind it)
size_t FirstStop(std::vector<Planner::QuestOrder> const& orders)
{
    size_t first = 0;
    while (first < orders.size() && orders[first].stop == Planner::QuestStopKind::Service)
        ++first;
    return first;
}

uint32 FirstNode(Planner::Goals::RoutePlan const* route)
{
    if (!route)
        return 0;
    size_t const first = FirstStop(route->orders);
    return first < route->orders.size() ? route->orders[first].node : 0;
}

// GroupRoute::Build over copies of the members' inputs as a group's job takes them (WS13a-2), the stop a moved plan
// left shut (WS13b; WS17c: the stop the group's hold left, and the held stop as the route's first while the members'
// needs list it, `held`). WS13c, `alone`: one member's own route as the one rule counts it, its snapshot an ungrouped
// bot's (no elite or instance quest listed by a group's size) and its far lane its own (GroupRoute: a group of one is
// the bot's own route). WS17f (WS.50): `away` (bit i: asked[i]), the members away when the job was asked: they add
// nothing to the side and keep their needs and share. WS18g: `serviceLeft`, the service place (creature entry) a
// member's trip there failed at: no member's service place. WS18h (WS.66): `farLane`, the group's own job only: the far
// lane as a lone bot's (GoalRoute::Builder: LIVE_FAR_PLACES, the first numbers with the crowding's zone draws, the
// zones, the members' seen zones joined); the alone builds and the ask's shared build feed the one rule's figures and
// stay without it. `heldFar`: the held far stop while a present member is short of it, the plan's first stop
// (GroupRoute::Build). WS20f2 (WS.84): `asker` (bit i: asked[i]), the group's purpose asker, whose map the plan's is
// at a tie (QuestGroupRules::PlanMap). Groups-2 GR14 (GR.8): a person's inputs make a person member, pinned at its
// node within `personReach` yards (QuestGroupRules::Tuning::PersonReachYards)
Planner::GroupRoute::Plan BuildMembers(Planner::QuestJobData const& data, Planner::RouteCostInputs const& route,
                                       std::vector<Inputs> const& asked, uint32 leftNode, Planner::UnderWay const& held,
                                       bool alone, uint8 away, uint32 serviceLeft, bool farLane,
                                       Planner::QuestOrder const* heldFar, uint8 asker, float personReach)
{
    TravelGraph const& graph = TravelGraph::Instance();
    size_t const count = asked.size();
    // Reserved: the members point into these
    std::vector<Planner::Snapshot> snapshots;
    std::vector<Planner::RouteContext> contexts;
    std::vector<Planner::Goals::Situation> situations;
    std::vector<Planner::GroupRoute::Member> members;
    snapshots.reserve(count);
    contexts.reserve(count);
    situations.reserve(count);
    members.reserve(count);
    for (Inputs const& member : asked)
    {
        snapshots.push_back(*member.snapshot);
        situations.push_back(*member.situation);
        situations.back().route = nullptr;  // not owned: a share the inputs' goals job held
        if (alone)
            snapshots.back().groupSize = 0;
        else
            situations.back().routeMoves = false;
        if (leftNode)
            situations.back().remembered.shut.push_back(leftNode);
        if (serviceLeft)
            std::erase_if(situations.back().servicePlaces, [serviceLeft](WorldTravel::WantedService const& place)
                          { return place.Entry == serviceLeft; });
        contexts.push_back(data.Context(Planner::JobTravel(route, snapshots.back().route)));
        contexts.back().weights =
            Planner::Goals::RouteWeightsFor(Planner::Goals::Prepare(snapshots.back(), situations.back()));
    }
    for (size_t i = 0; i < count; ++i)
    {
        members.push_back({&snapshots[i], &contexts[i], &situations[i],
                           Planner::GroupRoute::MemberSearch(graph, snapshots[i].route, route, count),
                           i < 8 && ((away >> i) & 1), i < 8 && ((asker >> i) & 1)});
        members.back().person = asked[i].person;
        if (asked[i].person && asked[i].pinNode && personReach > 0.0f)
            members.back().pin = {asked[i].pinNode, snapshots[i].position, personReach};
    }
    Planner::GoalRoute::Depth depth;
    Planner::FarTaste::Numbers numbers = Planner::FarTaste::FIRST_NUMBERS;
    std::vector<uint32> seenZones;
    if (farLane && !alone && data.zones)
    {
        // GR24e: a member under nozonedraw holds the group's zone draws
        bool const noZoneDraw =
            std::any_of(situations.begin(), situations.end(),
                        [](Planner::Goals::Situation const& situation) { return situation.noZoneDraw; });
        numbers.draws = Planner::GoalRoute::DrawsFor(noZoneDraw, data.crowding ? &data.crowding->zoneDraws : nullptr);
        for (Planner::Goals::Situation const& situation : situations)
            seenZones.insert(seenZones.end(), situation.seenZones.begin(), situation.seenZones.end());
        std::sort(seenZones.begin(), seenZones.end());
        seenZones.erase(std::unique(seenZones.begin(), seenZones.end()), seenZones.end());
        depth.farPlaces = Planner::GoalRoute::LIVE_FAR_PLACES;
        depth.taste = &numbers;
        depth.zones = data.zones.get();
        depth.seenZones = seenZones;
    }
    Planner::NodeRoute::Meter meter;
    Planner::GroupRoute::Plan const plan =
        Planner::GroupRoute::Build(graph, *data.nodes, members, depth, &meter, true, held, heldFar);
    // Logic cost LG5: count rows, one call per build, the count in the time field (the rows are kept once found)
    if (PerfMonitor::IsEnabled())
    {
        static PerformanceData* const searchesRow =
            sPerfMonitor.acquire(PERF_MON_TOTAL, "planner qgroup route searches");
        static PerformanceData* const expandedRow =
            sPerfMonitor.acquire(PERF_MON_TOTAL, "planner qgroup route expanded");
        static PerformanceData* const listedRow = sPerfMonitor.acquire(PERF_MON_TOTAL, "planner qgroup route listed");
        searchesRow->Record(meter.searches);
        expandedRow->Record(meter.expanded);
        listedRow->Record(meter.listedRead);
    }
    return plan;
}

Figures FiguresOf(Planner::GroupRoute::MemberRoute const& route) { return {route.worth, route.minutes, route.idle}; }

// Each of the bots as a member of a group of them, without figures: its level, its best friendship with another of
// them, its sociability and its seat as `reader` sees it (DungeonAsk::SeatSeenBy). A map thread (the friend view, the
// traits): `reader` is the bot whose thread it is, null on the world thread
std::vector<Planner::QuestGroupRules::Member> SocialOf(std::vector<uint64> const& everyone,
                                                       std::vector<uint8> const& levels, Player const* reader)
{
    std::vector<Planner::QuestGroupRules::Member> members(everyone.size());
    std::shared_ptr<FriendRules::FriendView const> const view = Friends::View();
    for (size_t i = 0; i < everyone.size(); ++i)
    {
        uint32 const counter = ObjectGuid(everyone[i]).GetCounter();
        members[i].level = i < levels.size() ? levels[i] : 0;
        if (Player* player = ObjectAccessor::FindConnectedPlayer(ObjectGuid(everyone[i])))
            members[i].seat = DungeonAsk::SeatSeenBy(player, reader);
        for (auto const& [partner, score] : view->Of(counter))
            for (size_t j = 0; j < everyone.size(); ++j)
                if (j != i && ObjectGuid(everyone[j]).GetCounter() == partner)
                    members[i].friendScore = std::max(members[i].friendScore, score);
        if (std::optional<TraitRules::BotTraits> const traits = BotTraitMgr::instance().Find(counter))
            members[i].sociability = TraitRules::Unit(*traits, TraitRules::Trait::Sociability);
    }
    return members;
}
}  // namespace QuestGroupDetail

namespace
{
// A member's group mapping goes only while it still names this group: one that joined another group meanwhile keeps
// the newer one
void EraseMapping(std::unordered_map<uint64, uint32>& memberGroup, uint64 member, uint32 group)
{
    auto const mapped = memberGroup.find(member);
    if (mapped != memberGroup.end() && mapped->second == group)
        memberGroup.erase(mapped);
}
}  // namespace

QuestGroupBoard::QuestGroupBoard() : _state(std::make_unique<State>()) {}

QuestGroupBoard::~QuestGroupBoard() = default;

QuestGroupBoard::Share QuestGroupBoard::Write(uint32 group, uint64 member, std::vector<uint64> roster, uint8 known,
                                              uint8 away, bool atBreak, Planner::Snapshot const& snapshot,
                                              Planner::Goals::Situation const& situation, uint32 asker, bool person,
                                              bool joinReview)
{
    Share share;
    if (!group || std::find(roster.begin(), roster.end(), member) == roster.end())
        return share;
    Inputs inputs{std::make_shared<Planner::Snapshot const>(snapshot),
                  std::make_shared<Planner::Goals::Situation const>(situation)};
    // Groups and guilds WS17b: what the shared plan reads of the member, without its place, an open counter or its
    // running order's node (QuestGroupKey); the objectives' counts come from the published quest index
    std::shared_ptr<Planner::QuestIndex const> const quests = Planner::QuestsReady() ? Planner::Quests() : nullptr;
    uint64 key = Planner::QuestGroupKey::InputsKey(snapshot, situation, quests.get());
    // Groups-2 GR14: a person's place is its plan's pin, so its nearest node is part of what the plan reads
    if (person)
    {
        inputs.person = true;
        TravelGraph const& graph = TravelGraph::Instance();
        std::vector<uint32> const nearest =
            graph.NearestNodes(snapshot.position.map, snapshot.position.x, snapshot.position.y, snapshot.position.z, 1);
        inputs.pinNode = nearest.empty() ? 0 : graph.GetNode(nearest.front()).id;
        key = (key ^ (static_cast<uint64>(inputs.pinNode) + 1)) * 0x100000001b3ull;
    }

    std::vector<Inputs> asked;  // the job's inputs in roster order, when one goes out
    std::vector<uint64> jobRoster;
    uint8 jobAway = 0;
    uint8 jobAsker = 0;      // WS20f2: the purpose asker (bit i: jobRoster[i])
    bool leftOut = false;    // WSL3g-fix: a member waited out is left out of the job (still the group's)
    uint32 jobReviewed = 0;  // WS13c: the members whose break the job reviews (bit i: jobRoster[i])
    uint32 jobPriced = 0;    // GC21: the members a person's ask wants priced, weighed too and judged by nothing
    std::vector<uint8> jobLevels;
    bool moving = false;
    float followReach = 0.0f;
    uint32 leftNode = 0;
    uint32 serviceLeft = 0;  // WS18g: the service place a failed trip left (State::Entry::serviceLeft)
    Planner::UnderWay held;
    std::optional<Planner::QuestOrder> heldFar;
    uint64 job = 0;
    uint64 token = 0;
    uint64 inputSeq = 0;
    {
        std::lock_guard<std::mutex> lock(_state->mutex);
        State::Entry& entry = _state->groups[group];
        if (!entry.token || entry.roster != roster)
        {
            // A new roster: the members gone leave, the plan goes; a job out keeps its flag until it answers (never two
            // at once) and publishes nothing (its token). A member gone keeps its mapping when it already belongs to
            // another group
            for (auto it = entry.members.begin(); it != entry.members.end();)
                if (std::find(roster.begin(), roster.end(), it->first) == roster.end())
                {
                    EraseMapping(_state->memberGroup, it->first, group);
                    _state->DropWork(it->first);
                    entry.stop.members.erase(it->first);
                    entry.events.Gone(it->first);
                    it = entry.members.erase(it);
                }
                else
                    ++it;
            entry.token = ++_state->ids;
            entry.roster = roster;
            entry.published.reset();
            ++entry.inputSeq;
            entry.away = 0;
            entry.moving = false;
            entry.stop.hold.Reset();
            entry.stop.Over();
            entry.ending = false;
            entry.turn.wanted = false;
            for (auto& [guid, mate] : entry.members)
            {
                mate.NewRoster();
                mate.price.reset();
                mate.priceAsked = false;
                mate.pricing = 0;
                mate.offMap = false;
                mate.offMapSince = 0;
            }
        }
        _state->memberGroup[member] = group;
        if (asker)
            entry.asker = asker;
        State::Member& own = entry.members[member];  // element references outlive the map's rehashes
        bool const joined = !own.since;
        if (!own.since)
        {
            own.since = std::max<uint32>(getMSTime(), 1);
            entry.events.Came(member);  // WS17c: a stop that ended before it came is not its row
        }
        // WS13b: who is away, by the writer's view of the members it judges; a change marks the plan old, and a member
        // back is waited for again at its next absence. MD4a: one it does not judge keeps the board's mark, a death's
        // across a new roster too
        entry.deathNoted = false;
        uint8 kept = entry.away;
        for (size_t i = 0; i < roster.size() && i < 8; ++i)
        {
            uint8 const bit = static_cast<uint8>(1u << i);
            auto const mate = entry.members.find(roster[i]);
            if (mate == entry.members.end())
                continue;
            if (known & ~away & bit)
                mate->second.died = false;
            if (mate->second.died)
                kept |= bit;
        }
        _state->SetAway(entry, static_cast<uint8>((kept & ~known) | (away & known)), member);
        bool const selfAway = own.away;
        // A job that fetches a new share (ShareWaiting asked it) marks nothing old: its walk since the last write would
        // ask the next plan, whose share the others fetch with their walks, without end (run 2: a pair at its camp went
        // through four versions in 12 s). Its inputs are still the newest the next job reads, and its own next moment
        // counts what changed since the key last counted
        bool const fetch = own.shareAsked;
        own.shareAsked = false;
        share.fetch = fetch;
        // An away member's own write keeps the inputs it had: its needs hold the stop it left (WS13b)
        bool const keep = own.inputs.snapshot && selfAway;
        // Groups-guilds WS16d-3: a new danger entry marks the plan old on a fetch too. The entry a judgement writes
        // just after the write that asked the plan comes with the fetch of that plan, and the stop it makes a party
        // stop stayed unmarked until the member's next own moment, the order's end (WSL3c review, WS16d-3 run 6). An
        // entry changes only at a judgement, a clear or a lapse, so this asks no plan without end
        uint64 const dangerKey = Planner::QuestGroupKey::DangerKey(situation);
        bool const dangerNew = own.inputs.snapshot && own.dangerKey != dangerKey;
        if (!own.inputs.snapshot || (!keep && (dangerNew || (!fetch && own.key != key))))
        {
            ++entry.inputSeq;
            own.key = key;
            own.dangerKey = dangerKey;
        }
        if (!keep)
        {
            own.inputs = std::move(inputs);
            own.writtenKey = key;
        }
        // WS13c: a break asks one review of the member, made by a job that reads its inputs from now on (the rule
        // compares at a join and at the natural breaks only, WS.34); an away member is reviewed once it is back.
        // GR16d: a company member at its join too (`joinReview`)
        if (((atBreak && !own.atBreak) || (joined && joinReview && !person)) && !own.reviewSeq && !own.leaving)
        {
            ++entry.inputSeq;
            own.reviewSeq = entry.inputSeq;
        }
        own.atBreak = atBreak;

        // A member the plan left out reads its version too, so ShareWaiting asks it no fetch it cannot have
        own.shared = false;
        own.asked = 0;
        own.askedKey = 0;
        if (Published const* published = entry.published.get())
        {
            own.asked = published->version;
            own.askedEvents = published->events;
            own.askedAway = false;
            for (size_t i = 0; i < published->roster.size() && i < published->shares.size(); ++i)
                if (published->roster[i] == member)
                {
                    share.route = published->shares[i];
                    share.version = published->version;
                    share.inputSeq = published->inputSeq;
                    own.shared = true;
                    own.askedStop = published->stopNumber;
                    own.askedAway = (published->away >> i) & 1;
                    if (share.route)
                    {
                        static std::vector<SharedFrom> const NONE;
                        own.askedKey = Planner::QuestGroupKey::ShareKey(
                            share.route->orders, published->wait, published->waitNode, published->away,
                            i < published->sharedFrom.size() ? published->sharedFrom[i] : NONE);
                        share.change = !own.held                     ? Share::Change::First
                                       : own.askedKey == own.heldKey ? Share::Change::Same
                                                                     : Share::Change::Changed;
                    }
                }
        }

        // The members waited for until the plan moved on stay out while they are away
        if (entry.Complete() && !entry.turn.inFlight &&
            (!entry.published || entry.published->inputSeq < entry.inputSeq))
        {
            for (uint64 guid : roster)
            {
                State::Member const& mate = entry.members[guid];
                if (!mate.inputs.snapshot || mate.LeftOut())
                {
                    leftOut = leftOut || (mate.inputs.snapshot && mate.LeftOut());
                    continue;
                }
                if ((mate.away || entry.stop.members[guid].partyAway) && jobRoster.size() < 8)
                    jobAway |= static_cast<uint8>(1u << jobRoster.size());
                if (entry.asker && ObjectGuid(guid).GetCounter() == entry.asker && jobRoster.size() < 8)
                    jobAsker |= static_cast<uint8>(1u << jobRoster.size());
                if (mate.reviewSeq && !mate.away && !mate.leaving && !mate.inputs.person && jobRoster.size() < 32)
                    jobReviewed |= 1u << jobRoster.size();
                if (mate.priceAsked && !mate.inputs.person && jobRoster.size() < 32)
                    jobPriced |= 1u << jobRoster.size();
                jobRoster.push_back(guid);
                jobLevels.push_back(static_cast<uint8>(mate.inputs.snapshot->level));
                asked.push_back(mate.inputs);
            }
            if (!jobRoster.empty())
            {
                job = ++_state->ids;
                entry.turn.Launch(job);
                // GC21: an ask is open while this job carries it; a member left out of it can be asked again
                for (auto& [guid, mate] : entry.members)
                {
                    auto const at = std::find(jobRoster.begin(), jobRoster.end(), guid);
                    if (mate.priceAsked && at != jobRoster.end() && ((jobPriced >> (at - jobRoster.begin())) & 1u))
                        mate.pricing = job;
                    mate.priceAsked = false;
                }
                ++entry.jobs;
                token = entry.token;
                inputSeq = entry.inputSeq;
                moving = entry.moving;
                followReach = entry.followReach;
                leftNode = entry.stop.hold.Left();
                held = {entry.stop.hold.Held().word, entry.stop.hold.Held().node};
                serviceLeft = entry.serviceLeftEnds == entry.stopEnds ? entry.serviceLeft : 0;
                // WS18h: the held far stop leads while a present member is short of it (GoalApply::FAR_ARRIVED_YARDS:
                // a member's trip ends there); once all are there the plan is the place's own
                if (entry.stop.heldFar && held.node && entry.stop.heldFar->node == held.node)
                    for (size_t i = 0; i < asked.size(); ++i)
                    {
                        auto const& at = asked[i].snapshot->position;
                        bool const away = i < 8 && ((jobAway >> i) & 1);
                        if (!away && (at.map != entry.stop.heldFar->mapId ||
                                      std::hypot(at.x - entry.stop.heldFar->x, at.y - entry.stop.heldFar->y) >
                                          Planner::GoalApply::FAR_ARRIVED_YARDS))
                            heldFar = entry.stop.heldFar;
                    }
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
    // WS13c: the members reviewed as the one rule counts them (friendships, traits: read here, on the map thread)
    std::vector<Planner::QuestGroupRules::Member> social;
    Planner::QuestGroupRules::Tuning const tuning = QuestGroupConfigStorage();
    if (jobReviewed || jobPriced)
        social = SocialOf(jobRoster, jobLevels, ObjectAccessor::FindConnectedPlayer(ObjectGuid(member)));
    bool const posted = Planner::Pool().Post(
        [this, group, job, token, inputSeq, moving, leftOut, leftNode, held, heldFar, serviceLeft, jobAway, jobAsker,
         jobReviewed, jobPriced, tuning, followReach, jobRoster = std::move(jobRoster), asked = std::move(asked),
         social = std::move(social), data = std::move(data), route = std::move(route)]
        {
            auto const started = std::chrono::steady_clock::now();
            std::shared_ptr<Published> published;
            try
            {
                if (data.quests && data.nodes)
                {
                    size_t const count = asked.size();
                    // WS17c: the stop the hold left stays behind the group until the next one is over, and the held
                    // stop leads the route while the members' needs list it
                    // WS20f2 (WS.84): a build that gives no plan (bad input, data not ready) is no answer (`failed`)
                    // and ends nothing; only a plan of every member whose shares give no member on its map an order
                    // ends the group (GroupRoute::NoPlan); WSL3g-fix: not while a member waited out is left out
                    Planner::GroupRoute::Plan plan =
                        BuildMembers(data, route, asked, leftNode, held, false, jobAway, serviceLeft, true,
                                     heldFar ? &*heldFar : nullptr, jobAsker,
                                     followReach > 0.0f ? followReach : static_cast<float>(tuning.PersonReachYards));
                    if (plan.members.size() == count)
                    {
                        published = std::make_shared<Published>();
                        published->inputSeq = inputSeq;
                        published->roster = jobRoster;
                        published->away = jobAway;
                        published->moved = moving;
                        published->noPlan = Planner::GroupRoute::NoPlan(plan, leftOut);
                        for (size_t i = 0; i < count && i < 8; ++i)
                            if (plan.members[i].offMap)
                                published->offMap |= static_cast<uint8>(1u << i);
                        // WS13b: a wait when no present member has own work at the first stop and away members do
                        // (WS18g: the first stop past a service stop in front)
                        bool presentWork = false;
                        uint32 awayWork = 0;
                        size_t const firstStop = FirstStop(plan.route.orders);
                        published->stopMap =
                            firstStop < plan.route.orders.size() ? plan.route.orders[firstStop].mapId : plan.map;
                        for (size_t i = 0; i < count; ++i)
                        {
                            Planner::GroupRoute::MemberRoute const& own = plan.members[i].route;
                            // WS20f2: a member off the plan's map has no work there, its share is the trip
                            if (plan.members[i].offMap || own.help.size() <= firstStop || own.help[firstStop])
                                continue;
                            if ((jobAway >> i) & 1)
                                ++awayWork;
                            else
                                presentWork = true;
                        }
                        // WS18h: a far stop's work is the trip: the present members have it until the plan leads
                        // elsewhere (all there: the place's own plan) or the trip fails
                        if (firstStop < plan.route.orders.size() &&
                            plan.route.orders[firstStop].stop == Planner::QuestStopKind::Far &&
                            std::popcount(static_cast<uint32>(jobAway)) < static_cast<int>(count))
                            presentWork = true;
                        published->presentWork = presentWork;
                        published->awayWork = awayWork != 0;
                        if (held.node && FirstNode(&plan.route) != held.node)
                            for (Planner::GroupRoute::MemberShare const& member : plan.members)
                                for (size_t o = 0; o < member.route.orders.size(); ++o)
                                    if (member.route.orders[o].node == held.node && o < member.route.help.size() &&
                                        !member.route.help[o])
                                        published->gaveWay = held.node;
                        published->tuning = tuning;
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
                            own->yellowTakes = member.yellowTakes;  // WS20c: the log's accept and drop read its own
                            own->safeVisits = member.safeVisits;    // PY18a: the sick gate reads its own share
                            own->worth = member.route.worth;
                            for (size_t f = 0; f < own->farRoutes.size() && f < member.farShares.size(); ++f)
                            {
                                own->farRoutes[f].orders = member.farShares[f].orders;
                                own->farRoutes[f].worth = member.farShares[f].worth;
                            }
                            published->shares.push_back(std::move(own));
                            // WS13d: the quests shared to it, their holders by guid
                            std::vector<SharedFrom>& from = published->sharedFrom.emplace_back();
                            for (Planner::GroupRoute::SharedQuest const& shared : member.shares)
                                if (shared.from < jobRoster.size())
                                    from.push_back({shared.quest, jobRoster[shared.from]});
                        }
                        // WS13c, the one rule at the members' breaks: each one's rate on this plan beside its own
                        // route's, built the same way from the same prices; only the one that falls shortest leaves
                        // GR16d (plan 3.4(c)): a company's members (a person is among them) by their share's
                        // figure at the person (QuestGroupRules::AtPerson)
                        bool const company =
                            std::any_of(asked.begin(), asked.end(), [](Inputs const& one) { return one.person; });
                        // GC21: the members a person's ask wants priced are weighed too, and judged by nothing
                        uint32 const jobWeighed = jobReviewed | jobPriced;
                        if (jobWeighed && social.size() == count)
                        {
                            published->figures = social;
                            published->margins.assign(count, 0.0f);
                            for (size_t i = 0; i < count; ++i)
                            {
                                if (!((jobWeighed >> i) & 1u))
                                    continue;
                                Planner::GroupRoute::Plan const alone =
                                    BuildMembers(data, route, {asked[i]}, 0, {}, true);
                                if (alone.members.size() != 1)
                                    continue;
                                published->figures[i].shared =
                                    company ? Planner::QuestGroupRules::AtPerson(FiguresOf(plan.members[i].route))
                                            : FiguresOf(plan.members[i].route);
                                published->figures[i].alone = FiguresOf(alone.members[0].route);
                                published->margins[i] =
                                    Planner::QuestGroupRules::Margin(published->figures[i], tuning, count);
                                published->weighed |= 1u << i;
                                published->reviewed |= jobReviewed & (1u << i);
                            }
                            published->leaver =
                                Planner::QuestGroupRules::Leaver(published->figures, published->reviewed, tuning);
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
    bool const dropped = entry.token != token;
    entry.turn.Answer(job, dropped);
    // GC21: an answer, also an empty one, closes the asks its job carried; one made while it was out stays
    for (auto& [guid, mate] : entry.members)
        if (mate.pricing == job)
            mate.pricing = 0;
    if (dropped)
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
    for (size_t i = 0; i < published->roster.size() && i < published->figures.size(); ++i)
        if ((published->weighed >> i) & 1u)
            entry.members[published->roster[i]].price = published->figures[i];
    // WS20f2 (WS.84): a member off this plan's map is away by map from now (Leaving: AwayUse), back on it present
    uint32 const offNow = std::max<uint32>(getMSTime(), 1);
    for (size_t i = 0; i < published->roster.size() && i < 8; ++i)
    {
        State::Member& mate = entry.members[published->roster[i]];
        bool const off = (published->offMap >> i) & 1;
        if (off && !mate.offMap)
            mate.offMapSince = offNow;
        if (!off)
            mate.offMapSince = 0;
        mate.offMap = off;
    }
    // No plan, no group: the world thread ends its purpose (Update), once
    if (published->noPlan && !entry.ending)
    {
        entry.ending = true;
        _state->noPlanEnds.push_back(group);
        _endsDue.store(static_cast<uint32>(_state->noPlanEnds.size()), std::memory_order_relaxed);
    }
    // WS17c (WS.48): the held stop. This plan renews its facts at the stop and ends it when it leads elsewhere (done)
    // or the wait or the bound is over, and its own first stop is held when none is; an end that holds no new stop (the
    // plan leads to the stop just left: its job was asked before that end) asks the next plan
    // WS18g: a service stop in front is a visit on the way; the hold reads the stop behind it
    // CN.71: with a visit in front for a lesson alone, no stop is held until a later plan has none
    Planner::QuestOrder const* first = nullptr;
    bool const lesson = published->route && !published->route->orders.empty() &&
                        published->route->orders.front().stop == Planner::QuestStopKind::Service &&
                        !published->route->orders.front().urgent;
    if (published->route)
        if (size_t const at = FirstStop(published->route->orders); at < published->route->orders.size())
            first = &published->route->orders[at];
    uint32 const waitBefore = entry.stop.hold.WaitFromMs();
    if (published->gaveWay && published->gaveWay == entry.stop.hold.Held().node)
        ++entry.gaveWay;
    Planner::QuestGroupRules::Hold::Change const change =
        entry.stop.hold.Plan(first, published->presentWork, published->awayWork, std::max<uint32>(getMSTime(), 1),
                             published->tuning, !moving, lesson);
    // A lesson visit that ends the stop is the next plan itself
    State::EndStop(entry, change,
                   !change.taken && !(lesson && change.ended == Planner::QuestGroupRules::StopEnd::Done));
    entry.stopTurns += change.turned ? 1 : 0;
    if (change.taken)
    {
        if (first && first->stop == Planner::QuestStopKind::Far)
            entry.stop.heldFar = *first;
        else
            entry.stop.heldFar.reset();
    }
    // A plan asked before its stop was over leads to the stop just left: that one's number
    bool const late = first && !lesson && !entry.stop.hold.Held().node;
    published->stopNumber = entry.stopEnds + entry.stopTurns + (late ? 0 : 1);
    if (change.reopened)
        ++entry.inputSeq;  // the stop left is open again: the next plan may lead there
    if (moving)
    {
        // The wait ended (the hold's `waited`): this plan left the members waited for out
        entry.moving = false;
        entry.events.Move();
    }
    else if (published->wait && !entry.moving && entry.stop.hold.WaitFromMs() &&
             entry.stop.hold.WaitFromMs() != waitBefore)
    {
        // A wait's first plan: the hold started its clock; a plan of the same wait keeps it (its members wrote its row)
        ++entry.waits;
        // A member away in it writes no wait row
        std::vector<uint64> away;
        for (size_t i = 0; i < published->roster.size() && i < 8; ++i)
            if ((published->away >> i) & 1)
                away.push_back(published->roster[i]);
        entry.events.Wait(published->waitNode, published->wait, away);
    }
    published->events = entry.events.Last();
    // WS13d: the shares this plan names wait for holder and recipient to stand together (GiveShares), in place of the
    // older plan's; a quest a member was offered once in this group is not shared to it again
    std::vector<State::PendingShare>& pending = _state->pendingShares;
    std::erase_if(pending, [group](State::PendingShare const& share) { return share.group == group; });
    for (size_t i = 0; i < published->roster.size() && i < published->sharedFrom.size(); ++i)
    {
        auto const own = entry.members.find(published->roster[i]);
        for (SharedFrom const& from : published->sharedFrom[i])
            if (own == entry.members.end() || std::find(own->second.offered.begin(), own->second.offered.end(),
                                                        from.quest) == own->second.offered.end())
                pending.push_back({group, published->roster[i], from.holder, from.quest});
    }
    _sharesDue.store(static_cast<uint32>(pending.size()), std::memory_order_relaxed);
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
    if (((entry.away ^ away) & known) || entry.deathNoted)
        return true;
    // WS17c: the held stop's clocks (the wait for away members, the bound): an end makes the plan old
    Planner::QuestGroupRules::Hold::Change const change =
        entry.stop.hold.Tick(std::max<uint32>(getMSTime(), 1), QuestGroupConfigStorage());
    if (change.ended != Planner::QuestGroupRules::StopEnd::None)
    {
        State::EndStop(entry, change, true);
        return true;
    }
    auto const own = entry.members.find(member);
    if (own == entry.members.end() || own->second.shareAsked)
        return false;
    // GC21: a wanted plan reaches a member now, not at its own next moment (also before the first plan)
    bool const due = entry.turn.wanted && entry.turn.Due(entry.Complete());
    if (!due && (!entry.published || own->second.asked >= entry.published->version))
        return false;
    own->second.shareAsked = true;
    return true;
}

void QuestGroupBoard::NoteDeath(uint64 member)
{
    if (!_members.load(std::memory_order_relaxed))
        return;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    State::Entry* const entry = _state->EntryOf(member, &own);
    if (!entry)
        return;
    own->died = true;
    size_t const at = std::find(entry->roster.begin(), entry->roster.end(), member) - entry->roster.begin();
    if (at >= entry->roster.size() || at >= 8 || own->away)
        return;
    _state->SetAway(*entry, static_cast<uint8>(entry->away | (1u << at)), member);
    entry->deathNoted = true;
}

bool QuestGroupBoard::IsAway(uint64 member)
{
    if (!_members.load(std::memory_order_relaxed))
        return false;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    return _state->EntryOf(member, &own) && own->away;
}

bool QuestGroupBoard::NoteNoOptions(uint64 member)
{
    if (!_members.load(std::memory_order_relaxed))
        return false;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    State::Entry* entry = _state->EntryOf(member, &own);
    if (!entry || !own || entry->ending || !own->inputs.snapshot)
        return false;
    if (own->noOptionsAsked && own->noOptionsKey == own->writtenKey)
        return false;
    own->noOptionsAsked = true;
    own->noOptionsKey = own->writtenKey;
    ++entry->inputSeq;
    return true;
}

QuestGroupBoard::Leave QuestGroupBoard::Leaving(uint64 member, bool activity, uint32 goalStartedMs,
                                                std::optional<uint32> ownTrip)
{
    Leave leave;
    if (!_members.load(std::memory_order_relaxed))
        return leave;
    std::lock_guard<std::mutex> lock(_state->mutex);
    auto const group = _state->memberGroup.find(member);
    if (group == _state->memberGroup.end())
        return leave;
    auto const found = _state->groups.find(group->second);
    if (found == _state->groups.end())
        return leave;
    State::Entry& entry = found->second;
    auto const own = entry.members.find(member);
    if (own == entry.members.end() || own->second.leaving || !own->second.since)
        return leave;
    State::Member& state = own->second;
    Planner::QuestGroupRules::Tuning const& tuning = QuestGroupConfigStorage();
    uint32 const now = getMSTime();
    // PY15c: not judged while it waits, so an open review is read afterwards
    if (Planner::QuestGroupRules::LeaveWaits(state.killedMs, now))
        return leave;

    // An activity leaves at once, when it was chosen as a member (a goal of before the join is not the group's choice);
    // groups-2 GR26b: a trip of its own to another continent than the group's stop, whenever it was chosen
    Planner::QuestGroupRules::Verdict const ownGoal = Planner::QuestGroupRules::OwnGoal(
        activity, static_cast<int32>(goalStartedMs - state.since) >= 0, ownTrip, entry.StopMap());
    if (ownGoal != Planner::QuestGroupRules::Verdict::Stay)
        leave.word = Planner::QuestGroupRules::Word(ownGoal);
    // An interlude keeps the member up to AwaySeconds, by the board's view of when it went away; WS20f2 (WS.84): so
    // does a member off its plan's map (AwayUse), from that plan's publish
    else if (uint32 const since = state.away ? state.awaySince : state.offMapSince;
             Planner::QuestGroupRules::AwayUse(
                 state.away ? Planner::QuestGroupRules::Use::Interlude : Planner::QuestGroupRules::Use::Quest,
                 state.offMap) == Planner::QuestGroupRules::Use::Interlude &&
             since)
    {
        leave.awaySeconds = getMSTimeDiff(since, now) / IN_MILLISECONDS;
        if (leave.awaySeconds >= tuning.AwaySeconds)
            leave.word = Planner::QuestGroupRules::Word(Planner::QuestGroupRules::Verdict::Away);
    }
    // The one rule at its break: the first plan whose job reviewed it
    if (!leave.word && state.reviewSeq)
    {
        Published const* published = entry.published.get();
        if (!published || published->inputSeq < state.reviewSeq)
            return leave;
        for (size_t i = 0; i < published->roster.size() && i < 32; ++i)
        {
            if (published->roster[i] != member || !((published->reviewed >> i) & 1u))
                continue;
            leave.reviewed = true;
            leave.shared = published->figures[i].shared.Rate();
            leave.alone = published->figures[i].alone.Rate();
            leave.margin = published->margins[i];
            if (published->leaver == static_cast<int>(i))
                leave.word = Planner::QuestGroupRules::Word(Planner::QuestGroupRules::Verdict::Rate);
            // One that fails behind the leaver is reviewed again on the plan made without it
            else if (Planner::QuestGroupRules::Shortfall(published->figures[i], tuning, published->figures.size()) >
                     0.0f)
                return Leave{};
        }
        // A plan that could not review it (left out, its own build failed) ends the review: the next break asks again
        state.reviewSeq = 0;
    }
    if (leave.word)
        state.leaving = true;
    return leave;
}

char const* QuestGroupBoard::LeavesApart(uint64 member, uint32 map)
{
    if (!_members.load(std::memory_order_relaxed))
        return nullptr;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    State::Entry const* const entry = _state->EntryOf(member, &own);
    if (!entry || own->leaving || !Planner::QuestGroupRules::Apart(map, entry->StopMap()))
        return nullptr;
    own->leaving = true;
    return Planner::QuestGroupRules::Word(Planner::QuestGroupRules::Verdict::Apart);
}

bool QuestGroupBoard::JoinsApart(Player* newcomer, Player* other, Group* group) const
{
    auto const ownTrip = [](Player* bot) -> std::optional<uint32>
    {
        PlayerbotAI* const ai = GET_PLAYERBOT_AI(bot);
        Planner::GoalApply::BotGoals const* const goals = ai ? ai->planner.goals.get() : nullptr;
        return goals ? Planner::QuestGroupRules::OwnTripMap(goals->slot.Query()) : std::nullopt;
    };
    uint32 const here = newcomer->GetMapId();
    std::optional<uint32> const own = ownTrip(newcomer);
    if (!group)
        return Planner::QuestGroupRules::JoinsApart(own, std::nullopt, here) ||
               Planner::QuestGroupRules::JoinsApart(ownTrip(other), std::nullopt, here);
    if (!own)
        return false;
    std::optional<uint32> stop;
    {
        std::lock_guard<std::mutex> lock(_state->mutex);
        if (auto const found = _state->groups.find(group->GetGUID().GetCounter()); found != _state->groups.end())
            stop = found->second.StopMap();
    }
    return Planner::QuestGroupRules::JoinsApart(own, stop, here);
}

bool QuestGroupBoard::FollowReach(uint32 group, float yards)
{
    // A company's member asked before its first plan (a person's "follow me" at the join) makes the entry: its first
    // Write keeps the reach (a new roster resets the plan, not the reach), and the company's end forgets it
    if (!group)
        return false;

    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Entry& entry = _state->groups[group];
    if (entry.followReach != yards)
    {
        entry.followReach = yards;
        ++entry.inputSeq;
    }
    return true;
}

uint64 QuestGroupBoard::NewPlan(uint32 group)
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    return ++_state->groups[group].inputSeq;
}

bool QuestGroupBoard::HasFollowReach(uint32 group) const
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    auto const found = _state->groups.find(group);
    return found != _state->groups.end() && found->second.followReach > 0.0f;
}

QuestGroupBoard::Review QuestGroupBoard::CompanyReview(uint64 member)
{
    Review review;
    if (!_members.load(std::memory_order_relaxed))
        return review;
    std::lock_guard<std::mutex> lock(_state->mutex);
    auto const group = _state->memberGroup.find(member);
    if (group == _state->memberGroup.end())
        return review;
    auto const found = _state->groups.find(group->second);
    if (found == _state->groups.end())
        return review;
    State::Entry& entry = found->second;
    auto const own = entry.members.find(member);
    if (own == entry.members.end())
        return review;
    State::Member& state = own->second;
    review.stays = !state.companyNo;
    Published const* published = entry.published.get();
    if (!state.reviewSeq || !published || published->inputSeq < state.reviewSeq)
        return review;
    Planner::QuestGroupRules::Tuning const& tuning = QuestGroupConfigStorage();
    for (size_t i = 0; i < published->roster.size() && i < 32; ++i)
    {
        if (published->roster[i] != member || !((published->reviewed >> i) & 1u))
            continue;
        // As Leaving: one that fails behind the leaver is reviewed again on a later plan; its verdict holds till then
        bool const leaver = published->leaver == static_cast<int>(i);
        if (!leaver &&
            Planner::QuestGroupRules::Shortfall(published->figures[i], tuning, published->figures.size()) > 0.0f)
            return review;
        review.reviewed = true;
        review.shared = published->figures[i].shared.Rate();
        review.alone = published->figures[i].alone.Rate();
        review.margin = published->margins[i];
        state.companyNo = leaver;
    }
    // A plan that could not review it ends the review: the next break asks again
    state.reviewSeq = 0;
    review.stays = !state.companyNo;
    return review;
}

bool QuestGroupBoard::MateOf(uint64 member, Planner::QuestGroupRules::Member& out)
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
    auto const own = found->second.members.find(member);
    if (own == found->second.members.end() || !own->second.price)
        return false;
    out.shared = own->second.price->shared;
    out.alone = own->second.price->alone;
    return true;
}

void QuestGroupBoard::AskPrice(uint32 group)
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    auto const found = _state->groups.find(group);
    if (found == _state->groups.end())
        return;  // no write yet: its members' first plan comes by itself, the next ask marks them
    State::Entry& entry = found->second;
    bool asked = false;
    for (auto& [guid, mate] : entry.members)
        if (!mate.price && !mate.away && !mate.inputs.person && !mate.priceAsked && !mate.pricing)
        {
            mate.priceAsked = true;
            asked = true;
        }
    if (!asked)
        return;
    ++entry.inputSeq;
    entry.turn.Want();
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
    state.heldKey = state.askedKey;
    state.heldNode = firstNode;
    state.heldMs = std::max<uint32>(getMSTime(), 1);
    if (newer)
    {
        took.version = state.held;
        took.node = firstNode;
        // WS13b, WS17c: a present member writes each stop over, wait and move once, also one whose plans skipped them
        if (!state.askedAway)
            took.events = entry->second.events.Rows(member, state.heldEvents, state.askedEvents);
        state.heldEvents = state.askedEvents;
    }
    return took;
}

void QuestGroupBoard::NoteOrderFailed(uint64 member, uint32 node)
{
    if (!_members.load(std::memory_order_relaxed) || !node)
        return;
    std::lock_guard<std::mutex> lock(_state->mutex);
    auto const group = _state->memberGroup.find(member);
    if (group == _state->memberGroup.end())
        return;
    auto const found = _state->groups.find(group->second);
    if (found == _state->groups.end())
        return;
    State::Entry& entry = found->second;
    auto const own = entry.members.find(member);
    if (own == entry.members.end() || own->second.away)
        return;  // an away member's end is not the group's
    State::EndStop(entry, entry.stop.hold.Failed(node, std::max<uint32>(getMSTime(), 1), QuestGroupConfigStorage()),
                   true);
}

void QuestGroupBoard::NoteServiceFailed(uint64 member, uint32 entry)
{
    if (!_members.load(std::memory_order_relaxed) || !entry)
        return;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    State::Entry* const group = _state->EntryOf(member, &own);
    if (!group || own->away)
        return;  // an away member's end is not the group's
    group->serviceLeft = entry;
    group->serviceLeftEnds = group->stopEnds;
    ++group->inputSeq;
}

uint64 QuestGroupBoard::ReadShare(uint64 member) const
{
    if (!_members.load(std::memory_order_relaxed))
        return 0;
    std::lock_guard<std::mutex> lock(_state->mutex);
    auto const group = _state->memberGroup.find(member);
    if (group == _state->memberGroup.end())
        return 0;
    auto const found = _state->groups.find(group->second);
    if (found == _state->groups.end())
        return 0;
    auto const own = found->second.members.find(member);
    if (own == found->second.members.end() || !own->second.shared)
        return 0;
    return uint64(group->second) << 32 | own->second.askedStop;
}

void QuestGroupBoard::Forget(uint32 group, uint32 code)
{
    PLAYERBOT_CHECK_WORLD_THREAD("QuestGroupBoard::Forget");
    std::vector<std::pair<uint64, bool>> roster;  // each member, and whether it left by its own verdict (Leaving)
    {
        std::lock_guard<std::mutex> lock(_state->mutex);
        auto const it = _state->groups.find(group);
        if (it == _state->groups.end())
            return;
        for (uint64 guid : it->second.roster)
        {
            auto const member = it->second.members.find(guid);
            roster.emplace_back(guid, member != it->second.members.end() && member->second.leaving);
        }
        for (auto const& [guid, member] : it->second.members)
        {
            EraseMapping(_state->memberGroup, guid, group);
            _state->DropWork(guid);
        }
        _state->groups.erase(it);
        _members.store(static_cast<uint32>(_state->memberGroup.size()), std::memory_order_relaxed);
        std::erase_if(_state->pendingShares,
                      [group](State::PendingShare const& share) { return share.group == group; });
        _sharesDue.store(static_cast<uint32>(_state->pendingShares.size()), std::memory_order_relaxed);
    }
    // The roster the board last had: a member that left by its own verdict ends with the group it left; WS.44: the end
    // is said by the members still in it, one that left said its leave (WSL3c review)
    for (auto const& [guid, left] : roster)
    {
        Player* member = ObjectAccessor::FindConnectedPlayer(ObjectGuid(guid));
        if (!member)
            continue;
        EventLog::Emit(member, EventLog::EventType::QuestGroup, "ended", group, static_cast<int64>(code));
        if (!left)
            WorldLog::Decision(member, WorldLogFormat::DecisionKind::QGroup, "end", "purpose_end",
                               static_cast<float>(code), {}, group);
    }
}

void QuestGroupBoard::Update()
{
    PLAYERBOT_CHECK_WORLD_THREAD("QuestGroupBoard::Update");
    std::vector<FormAnswer> answers;
    std::vector<FormAnswer> again;
    uint32 const now = getMSTime();
    if (_sharesDue.load(std::memory_order_relaxed) && getMSTimeDiff(_state->lastShareCheck, now) >= SHARE_CHECK_MS)
        GiveShares(now);
    // WS20f2 (WS.84): no plan, no group. The purpose ends (`Purpose ended` and `QuestGroup ended`, code 7 no_plan; its
    // release: `GroupLeave purpose_end`) outside the board's lock (the end forgets the board's entry)
    if (_endsDue.load(std::memory_order_relaxed))
    {
        std::vector<uint32> ends;
        {
            std::lock_guard<std::mutex> lock(_state->mutex);
            ends.swap(_state->noPlanEnds);
            _endsDue.store(0, std::memory_order_relaxed);
        }
        std::shared_ptr<GroupPurposeMgr::View const> const view = GroupPurposeMgr::Instance().CurrentView();
        // WS20f3: an end skipped (the view shows no questing purpose of the group) or refused ends nothing: the group
        // is no longer ending, so a later plan without an order ends it and a no-option answer asks again
        std::vector<uint32> unended;
        for (uint32 const group : ends)
        {
            auto const purpose = view->byGroup.find(group);
            if (purpose == view->byGroup.end() || purpose->second.kind != Kind::Questing)
            {
                unended.push_back(group);
                continue;
            }
            LOG_INFO("playerbots", "Quest group: {} ends, its plan gives no member on its map an order", group);
            if (!GroupPurposeMgr::Instance().End(purpose->second.asker, GroupPurposeRules::EndReason::NoPlan))
                unended.push_back(group);
        }
        if (!unended.empty())
        {
            std::lock_guard<std::mutex> lock(_state->mutex);
            for (uint32 const group : unended)
                if (auto const it = _state->groups.find(group); it != _state->groups.end())
                    it->second.ending = false;
        }
    }
    if (getMSTimeDiff(_state->lastPlanCheck, now) >= PLAN_CHECK_MS)
        CheckPlans(now);
    {
        if (!_state->answersWaiting.load(std::memory_order_acquire) &&
            !_state->againWaiting.load(std::memory_order_acquire) &&
            getMSTimeDiff(_state->lastPrune, now) < PAIR_PRUNE_MS)
            return;
        std::lock_guard<std::mutex> lock(_state->formMutex);
        answers.swap(_state->answers);
        again.swap(_state->again);
        _state->answersWaiting.store(false, std::memory_order_relaxed);
        _state->againWaiting.store(false, std::memory_order_relaxed);
        if (getMSTimeDiff(_state->lastPrune, now) >= PAIR_PRUNE_MS)
        {
            _state->lastPrune = now;
            _state->pairs.Prune(static_cast<uint32>(GameTime::GetGameTime().count()), QuestGroupConfigStorage());
        }
    }
    // An ask again waits for the group's board (its members' inputs after the join) until its deadline
    std::vector<FormAnswer> kept;
    for (FormAnswer const& retry : again)
    {
        if (static_cast<int32>(retry.againUntil - now) <= 0)
            continue;
        Player* newcomer = ObjectAccessor::FindConnectedPlayer(ObjectGuid(retry.newcomer));
        Player* member = ObjectAccessor::FindConnectedPlayer(ObjectGuid(retry.other));
        if (!newcomer || !member || !member->GetGroup())
            continue;
        if (!Ask(newcomer, member, retry.trigger, nullptr, &retry))
            kept.push_back(retry);
    }
    for (FormAnswer const& answer : answers)
        Apply(answer);
    if (!kept.empty())
    {
        std::lock_guard<std::mutex> lock(_state->formMutex);
        _state->again.insert(_state->again.end(), kept.begin(), kept.end());
        _state->againWaiting.store(true, std::memory_order_release);
    }
}

void QuestGroupBoard::CheckPlans(uint32 now)
{
    _state->lastPlanCheck = now;
    std::shared_ptr<GroupPurposeMgr::View const> const view = GroupPurposeMgr::Instance().CurrentView();
    uint32 const seconds = QuestGroupConfigStorage().PlanSeconds;
    // GR3a: a purpose restored at a start (GroupPurposeMgr::Load) whose group the board never planned stayed for hours;
    // the bound ends it whatever kept the plan out. Only groups with a member online count (a stored group whose bots
    // are offline keeps its purpose, WS.7)
    std::vector<std::pair<uint32, uint32>> due;  // group, asker
    std::unordered_map<uint32, Planner::QuestGroupRules::PlanBound> kept;
    for (auto const& [id, purpose] : view->byGroup)
    {
        if (!id || purpose.kind != Kind::Questing || purpose.state != GroupPurposeRules::State::Ready)
            continue;
        Group* group = sGroupMgr->GetGroupByGUID(id);
        bool online = false;
        for (GroupReference* ref = group ? group->GetFirstMember() : nullptr; ref && !online; ref = ref->next())
            online = ref->GetSource() && ref->GetSource()->IsInWorld();
        if (!online)
            continue;
        bool planned = false;
        {
            std::lock_guard<std::mutex> lock(_state->mutex);
            auto const entry = _state->groups.find(id);
            planned = entry != _state->groups.end() && entry->second.published;
        }
        auto const known = _state->planBounds.find(id);
        Planner::QuestGroupRules::PlanBound bound =
            known != _state->planBounds.end() ? known->second : Planner::QuestGroupRules::PlanBound{};
        if (bound.Due(planned, now, seconds * IN_MILLISECONDS))
            due.emplace_back(id, purpose.asker);
        if (bound.since)
            kept.emplace(id, bound);
    }
    _state->planBounds.swap(kept);
    for (auto const& [id, asker] : due)
    {
        LOG_INFO("playerbots", "Quest group: {} ends, no board plan for {} s", id, seconds);
        GroupPurposeMgr::Instance().End(asker, GroupPurposeRules::EndReason::NoPlan);
    }
}
