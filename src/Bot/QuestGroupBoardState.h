/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_QUESTGROUPBOARDSTATE_H
#define PLAYERBOTS_QUESTGROUPBOARDSTATE_H

// What the quest group board's files share; only they include this header

#include <algorithm>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "AwarenessRules.h"
#include "DungeonAsk.h"
#include "FriendRules.h"
#include "GoalInterface.h"
#include "GroupRoute.h"
#include "NewRpgInfo.h"
#include "PlannerQuestInternal.h"
#include "PlannerRouteCost.h"
#include "PlannerSnapshot.h"
#include "Player.h"
#include "QuestFieldExec.h"
#include "QuestGroupBoard.h"
#include "QuestGroupRules.h"
#include "Timer.h"
#include "TravelGraph.h"

using Planner::QuestGroupRules::Answer;
using Planner::QuestGroupRules::Figures;

namespace QuestGroupDetail
{
// A member's plan inputs as its goals job had them: immutable copies, shared with the group's jobs that read them
struct Inputs
{
    std::shared_ptr<Planner::Snapshot const> snapshot;
    std::shared_ptr<Planner::Goals::Situation const> situation;
    bool person = false;  // groups-2 GR14: a company's person (QuestGroupBoard::Write)
    uint32 pinNode = 0;   // its place's nearest node (playerbots_travelnode.id; 0: none, no pin)
};

constexpr uint32 AGAIN_MS = 30 * IN_MILLISECONDS;  // an ask again waits this long for the group's board
constexpr uint8 AGAIN_TRIES = 3;
constexpr uint32 PAIR_PRUNE_MS = 60 * IN_MILLISECONDS;

// WS13d: a quest a member's share takes from another member (GroupRoute::SharedQuest, the holder by its guid)
struct SharedFrom
{
    uint32 quest = 0;
    uint64 holder = 0;
};
// Holder and recipient stand together within the awareness help distance; the waiting shares are looked at once a
// second (a share waits for a place, not for a moment of the planner)
constexpr float SHARE_YARDS = 30.0f;
constexpr uint32 SHARE_CHECK_MS = IN_MILLISECONDS;
// Groups-2 GR3b: the questing groups without a board plan are looked at this often (CheckPlans)
constexpr uint32 PLAN_CHECK_MS = 5 * IN_MILLISECONDS;

size_t FirstStop(std::vector<Planner::QuestOrder> const& orders);
uint32 FirstNode(Planner::Goals::RoutePlan const* route);
Planner::GroupRoute::Plan BuildMembers(Planner::QuestJobData const& data, Planner::RouteCostInputs const& route,
                                       std::vector<Inputs> const& asked, uint32 leftNode, Planner::UnderWay const& held,
                                       bool alone, uint8 away = 0, uint32 serviceLeft = 0, bool farLane = false,
                                       Planner::QuestOrder const* heldFar = nullptr, uint8 asker = 0,
                                       float personReach = 0.0f);
Figures FiguresOf(Planner::GroupRoute::MemberRoute const& route);
std::vector<Planner::QuestGroupRules::Member> SocialOf(std::vector<uint64> const& everyone,
                                                       std::vector<uint8> const& levels, Player const* reader);
}  // namespace QuestGroupDetail

using namespace QuestGroupDetail;

// WS13c: an evaluation job's answer for the world thread: the newcomer, the side it would join (a lone bot or a group
// with the roster the job read), the one rule's answer and the newcomer's figures
struct QuestGroupBoard::FormAnswer
{
    uint64 asker = 0;
    uint64 newcomer = 0;
    uint64 other = 0;  // the lone side's bot (0: a group's)
    uint32 group = 0;  // the group side's id (0: a lone bot)
    std::vector<uint64> roster;
    Trigger trigger = Trigger::Tap;
    bool built = false;  // the shared plan was made
    Answer answer = Answer::Gain;
    Figures shared;
    Figures alone;
    float step = 0.0f;  // the bar the newcomer's gain had to pass less 1, a share of its own rate (JoinBar)
    int fit = 0;        // WS17d: the newcomer's fit points with the group, which moved that bar (SeatFit.h)
    Inputs lone;        // the newcomer's own inputs, kept for an ask again
    uint8 tries = 0;    // asks again before this one
    uint32 againUntil = 0;
    // A Member answer: the first member below its own stay test, its figures (the refusal row's m_ values)
    Figures memberShared;
    Figures memberAlone;
};

// A published shared plan: the inputs it answers, its roster (sorted guids), the group's route and each member's
// projection in roster order (GroupRoute::Plan::members)
struct QuestGroupBoard::Published
{
    uint32 version = 0;  // set at the publish: the entry's count of plans
    uint64 inputSeq = 0;
    std::vector<uint64> roster;
    std::shared_ptr<Planner::Goals::RoutePlan const> route;
    std::vector<std::shared_ptr<Planner::Goals::RoutePlan const>> shares;
    // WS13d: per member in roster order, the quests its share takes from another member (GiveShares gives them)
    std::vector<std::vector<SharedFrom>> sharedFrom;
    // WS13b: the members away when its job was asked (bit i: roster[i]); a wait: the away members with work at the
    // first stop while no present member has any there (0: no wait), and that stop; moved: the job left the members
    // waited for out
    uint8 away = 0;
    uint32 wait = 0;
    uint32 waitNode = 0;
    bool moved = false;
    // Set at the publish: the newest of the group's events (Entry::events), so a member that took no plan of a wait, of
    // its move or of a stop's end still writes each once
    uint32 events = 0;
    // Set at the publish (CN.70): the number of the group's stop this plan leads to, the count of its stops over and
    // turned from (Entry::stopTurns) before that one plus one. A new roster goes on counting, so its members keep their
    // orders
    uint32 stopNumber = 0;
    // WS17c: whether a present member, and an away one, has own work at its first stop (the hold's facts), the clocks
    // its job read
    bool presentWork = false;
    bool awayWork = false;
    Planner::QuestGroupRules::Tuning tuning;
    // WS17c (a test fact, `qgroup check gaveway`): the stop held when its job was asked, when the plan's first stop is
    // another while a member's own orders still lead there later (GroupRoute::Build keeps a listed held stop first)
    uint32 gaveWay = 0;
    // WS13c: the members whose break its job reviewed (bit i: roster[i]), each one's figures as the one rule counts
    // them (shared, alone, margin) in roster order, and the one of them that leaves by the rule (-1: none)
    uint32 reviewed = 0;
    // GC21: the members its job weighed (figures and margin): those reviewed and those a person's ask wanted priced
    uint32 weighed = 0;
    std::vector<Planner::QuestGroupRules::Member> figures;
    std::vector<float> margins;
    int leaver = -1;
    // WS20f2 (WS.84): the members off the plan's map (bit i: roster[i], GroupRoute::MemberShare::offMap), and no plan:
    // no member on its map has an order (GroupRoute::NoPlan), the group ends
    uint8 offMap = 0;
    bool noPlan = false;
    // Groups-2 GR26b: the map its first stop lies on (FirstStop), the plan's own map without one
    std::optional<uint32> stopMap;
};

struct QuestGroupBoard::State
{
    struct Member : Planner::QuestGroupRules::AwayMarks
    {
        Inputs inputs;
        uint64 key = 0;           // InputsKey of the inputs it last marked the plan old with
        uint64 dangerKey = 0;     // and their DangerKey
        uint32 asked = 0;         // the version of the share its newest job read (0: none)
        uint32 held = 0;          // the version of the share in the plan it took last
        uint32 heldNode = 0;      // that plan's first stop
        uint32 heldMs = 0;        // when it took it (getMSTime, never 0; `qgroup check stop=mine`)
        bool shareAsked = false;  // ShareWaiting asked its plan for a newer share; the next Write clears it
        // GC21 (GC.15): its figures with a newcomer in, kept from the last job that weighed it until the roster
        // changes; a person's ask wants them (`priceAsked`), and the job that carries it (`pricing`, its id)
        std::optional<Planner::QuestGroupRules::Member> price;
        bool priceAsked = false;
        uint64 pricing = 0;
        // WS13b: `away` by the board's view, `awaySince` (getMSTime, 0: present; WS13c's leave reads it) and whether
        // a wait for it ended (`waitedOut`: the plan moved on, left out of the jobs until it is back): AwayMarks
        // The plan its newest job read: whether it held a share of it, whether the member was away in it and the
        // group's events then (Published::events); the event it wrote its rows up to
        bool shared = false;
        uint32 askedStop = 0;  // that share's stop number (Published::stopNumber)
        uint64 askedKey = 0;   // LI19: its QuestGroupKey::ShareKey, and the one of the plan it took last
        uint64 heldKey = 0;
        bool askedAway = false;
        uint32 askedEvents = 0;
        uint32 heldEvents = 0;
        // WS13c: its first write (getMSTime, never 0): a goal started since was chosen as a member; the review its
        // break asked (the entry's inputSeq then, 0: none), whether its last write was at a break (a break asks one
        // review, however many writes it takes to plan it), and a leave said (it says nothing more)
        uint32 since = 0;
        uint64 reviewSeq = 0;
        uint32 killedMs = 0;  // PY15c: the group's last kill that began a leave wait (QuestGroupRules::KillStamp)
        bool atBreak = false;
        bool leaving = false;
        // Map chunks 2 MD4a: it died (NoteDeath) and no write saw it alive since: away across a new roster too, which
        // no member beyond its reach could tell again
        bool died = false;
        bool companyNo = false;  // groups-2 GR16d: a company member's last review found it the leaver (CompanyReview)
        // WS13d: the quests it was offered in this group (by a share named for it or with its party): each once
        std::vector<uint32> offered;
        // WS20f2 (WS.84): off the newest plan's map since then (getMSTime, never 0; 0: on it), away by map
        // (QuestGroupRules::AwayUse); the inputs key of its last write and the key its no-option answer asked a plan
        // for (NoteNoOptions: once per inputs)
        bool offMap = false;
        uint32 offMapSince = 0;
        uint64 writtenKey = 0;
        uint64 noOptionsKey = 0;
        bool noOptionsAsked = false;
    };
    // A member's part of the group's held stop. Over (the stop's end, a new roster) drops or keeps each field:
    struct MemberAtStop
    {
        // Dropped, WS17f (WS.50): its party wait began then (getMSTime, never 0; 0: none)
        uint32 partyWaitMs = 0;
        // Dropped: such a wait marked it away (missing at the spot): left out of the side until its look reaches the
        // spot or the stop ends (Member::away in the jobs; the members' views of who is away do not clear it)
        bool partyAway = false;
        // Kept, WS18h: its rest wait at the stop `restNode` (QuestGroupRules::RestStepOf; another node starts it clean)
        Planner::QuestGroupRules::RestWait restWait;
        // Kept: the key of `restWait`
        uint32 restNode = 0;
        // Dropped, WS19a (WS.71): its place of the stop at `placeNode` as its last empty look at the spot read it
        // (PublishPlace)
        std::vector<Planner::QuestFieldExec::PlaceNode> place;
        // Dropped: the key of `place`
        uint32 placeNode = 0;

        void Over()
        {
            partyWaitMs = 0;
            partyAway = false;
            place.clear();
            placeNode = 0;
        }
    };
    // Groups and guilds WS17c (WS.48): what the group knows of its held stop. The counts that outlive a stop are the
    // entry's
    struct HeldStop
    {
        // Kept, it ends its stop itself: the stop, its wait's clock and the stop it left (shut in every member's memory
        // until the next stop is over); a new roster resets it
        Planner::QuestGroupRules::Hold hold;
        // Dropped, WS17f (WS.49): the point the group works the stop around, set by the first member to arrive, moved
        // only while idle
        Planner::QuestFieldExec::Spot spot;
        // Kept until the next stop is taken (Publish), WS18h (WS.66): the stop's order when the hold took it as a far
        // stop (the group's trip); the jobs lead there while it is held and a present member is short of it
        std::optional<Planner::QuestOrder> heldFar;
        // Kept, each with its own Over; one goes with its member of the entry
        std::unordered_map<uint64, MemberAtStop> members;

        void Over()
        {
            spot.Clear();
            for (auto& [guid, mate] : members)
                mate.Over();
        }
    };
    // WS13d: a share the group's published plan names, waiting for holder and recipient to stand together
    struct PendingShare
    {
        uint32 group = 0;
        uint64 recipient = 0;
        uint64 holder = 0;
        uint32 quest = 0;
    };
    struct Entry
    {
        uint64 token = 0;  // new with each roster: a job asked for another roster publishes nothing
        std::vector<uint64> roster;
        std::unordered_map<uint64, Member> members;
        uint64 inputSeq = 0;  // the newest inputs' count (writes that only fetch a share do not count)
        Planner::QuestGroupRules::PlanTurn turn;  // the job out; a plan wanted (GC21)
        uint32 versions = 0;
        uint32 jobs = 0;
        uint32 dropped = 0;        // answers for an older roster, not published
        uint32 failed = 0;         // builds that gave no plan (members on two maps, data not ready)
        float followReach = 0.0f;  // groups-2 GR20: the person's pin reach since it asked to be followed; 0: tuning
        std::shared_ptr<Published const> published;
        // WS13b: who is away (bit i: roster[i]); the count of waits; `moving`: the wait lasted WaitSeconds (the hold's
        // `waited`), the next plan leaves the members waited for out
        uint8 away = 0;
        uint32 waits = 0;
        bool moving = false;
        // Groups and guilds WS17c (WS.48): the group's held stop; the count of stops over and the last one's node
        HeldStop stop;
        uint32 stopEnds = 0;
        // CN.71: the stops a plan of a lesson visit led to and a later plan did not, before any was held
        // (QuestGroupRules::Hold::Change::turned): an order given for one is not the next stop's
        uint32 stopTurns = 0;
        uint32 endNode = 0;
        uint32 gaveWay = 0;  // the plans that moved the held stop off the front with own work there (never reset)
        uint32 endMs = 0;    // when the last stop ended (getMSTime, never 0)
        // WS18g: the service place a member's trip failed at (creature entry) and the stopEnds count then: left out
        // of the plans until the next held stop is over
        uint32 serviceLeft = 0;
        uint32 serviceLeftEnds = 0;
        // The stops over, waits and moves its members write rows for, each at its next take (Taken)
        Planner::QuestGroupRules::GroupEvents events;
        // WS20f2 (WS.84): the group's purpose asker (characters.guid, the members' writes name it) and whether a plan
        // was no plan: the group's end is asked once (Update ends its purpose)
        uint32 asker = 0;
        bool ending = false;
        bool deathNoted = false;  // MD4a: a death made the plan old and no member wrote since (ShareWaiting)

        // Every member has written or is away (one that went away before its first write is left out of the plan):
        // the job may go out
        bool Complete() const
        {
            return std::all_of(roster.begin(), roster.end(),
                               [this](uint64 guid)
                               {
                                   auto const it = members.find(guid);
                                   return it != members.end() && (it->second.inputs.snapshot || it->second.away);
                               });
        }

        // The place of the stop at `node`: the nodes its present members published for it, once for each quest
        std::vector<Planner::QuestFieldExec::PlaceNode> PlaceAt(uint32 node) const
        {
            using Planner::QuestFieldExec::PlaceNode;
            std::vector<PlaceNode> nodes;
            for (auto const& [guid, mate] : members)
            {
                auto const there = stop.members.find(guid);
                if (!mate.away && there != stop.members.end() && !there->second.partyAway &&
                    there->second.placeNode == node)
                    nodes.insert(nodes.end(), there->second.place.begin(), there->second.place.end());
            }
            auto const key = [](PlaceNode const& one) { return std::pair(one.node, one.quest); };
            std::sort(nodes.begin(), nodes.end(),
                      [&key](PlaceNode const& a, PlaceNode const& b) { return key(a) < key(b); });
            nodes.erase(std::unique(nodes.begin(), nodes.end(),
                                    [&key](PlaceNode const& a, PlaceNode const& b) { return key(a) == key(b); }),
                        nodes.end());
            return nodes;
        }

        // Groups-2 GR26b: the map of the group's stop; none before its first plan
        std::optional<uint32> StopMap() const
        {
            return stop.hold.StopMap(published ? published->stopMap : std::nullopt);
        }
    };

    // WS17c: the hold's answer. A stop over is written as `stop_over` by every present member at its next take (a
    // member away then writes none), and asks the next plan unless the plan that ended it holds the next stop
    // (`replan`). Waited: the next plan leaves the away members out (WS13b's move), and they write neither the wait
    // nor the move
    static void EndStop(Entry& entry, Planner::QuestGroupRules::Hold::Change const& change, bool replan)
    {
        if (change.ended == Planner::QuestGroupRules::StopEnd::None)
            return;
        entry.stop.Over();
        ++entry.stopEnds;
        entry.endMs = std::max<uint32>(getMSTime(), 1);
        entry.endNode = change.endedNode;
        if (replan)
            ++entry.inputSeq;
        bool const waited = change.ended == Planner::QuestGroupRules::StopEnd::Waited;
        if (waited)
            entry.moving = true;
        std::vector<uint64> away;
        for (auto& [guid, mate] : entry.members)
            if (mate.away)
            {
                away.push_back(guid);
                if (waited)
                    mate.waitedOut = true;
            }
        entry.events.StopOver(change.endedNode, change.ended, away);
    }

    // WS17f: the member's entry and own state (`own`), under `mutex`; null: none
    Entry* EntryOf(uint64 member, Member** own);

    // Logic cost LG17, under `mutex`: the spot moved or freed, so every other present member's order reads a changed
    // spot at its next look: each gets one wake (TakeWork). The member that caused it acts on it in its own check
    void MarkWork(Entry const& entry, uint64 causer)
    {
        for (auto const& [guid, mate] : entry.members)
            if (guid != causer && !mate.away)
                workDue.insert(guid);
        workCount.store(static_cast<uint32>(workDue.size()), std::memory_order_release);
    }
    // The member's busy mark lapses; a spot this leaves idle may move, which the others' looks read
    void ReleaseSpot(Entry& entry, uint64 member, uint64 causer)
    {
        uint32 const now = getMSTime();
        bool const busy = !entry.stop.spot.Idle(now);
        entry.stop.spot.Release(member);
        if (busy && entry.stop.spot.Idle(now))
            MarkWork(entry, causer);
    }
    // WS13b, under `mutex`: who is away (bit i: the roster's i-th); a change marks the plan old
    void SetAway(Entry& entry, uint8 away, uint64 causer)
    {
        if (away == entry.away)
            return;
        uint32 const now = std::max<uint32>(getMSTime(), 1);
        for (size_t i = 0; i < entry.roster.size() && i < 8; ++i)
        {
            Member& mate = entry.members[entry.roster[i]];
            bool const gone = (away >> i) & 1;
            bool const wentAway = gone && !mate.away;
            mate.Seen(gone, now);
            if (wentAway)
                ReleaseSpot(entry, entry.roster[i], causer);  // WS17f: an away member's busy mark lapses
        }
        entry.away = away;
        ++entry.inputSeq;
    }
    // A member that leaves the entry takes its mark with it
    void DropWork(uint64 member)
    {
        if (workDue.erase(member))
            workCount.store(static_cast<uint32>(workDue.size()), std::memory_order_release);
    }

    std::mutex mutex;
    std::unordered_map<uint32, Entry> groups;
    std::unordered_map<uint64, uint32> memberGroup;
    uint64 ids = 0;                           // tokens and job ids
    std::unordered_set<uint64> workDue;       // LG17: the members whose wake waits (MarkWork)
    std::atomic<uint32> workCount{0};         // workDue's size: TakeWork's fast path
    std::vector<PendingShare> pendingShares;  // WS13d, under `mutex`
    std::vector<uint32> noPlanEnds;           // WS20f2: the groups to end (Update), under `mutex`
    uint32 lastShareCheck = 0;                // the world thread's
    // GR3b: the world thread's own (CheckPlans): the questing groups seen without a plan, their clocks
    uint32 lastPlanCheck = 0;
    std::unordered_map<uint32, Planner::QuestGroupRules::PlanBound> planBounds;

    // WS13c, forming (its own lock: asks come from every map thread, answers go to the world thread): the pairs asked
    // (a newcomer and the lone bot or group it was asked about), the answers waiting and the counters for the console
    std::mutex formMutex;
    Planner::QuestGroupRules::PairMemory pairs;
    std::vector<FormAnswer> answers;
    std::atomic<bool> answersWaiting{false};
    // A yes whose other side joined a group, or whose group changed, before the world thread applied it: the newcomer
    // asks that group again (the camp case: several bots ask one lone bot at once and only the first pairs with it)
    std::vector<FormAnswer> again;
    std::atomic<bool> againWaiting{false};
    uint32 lastPrune = 0;
    uint32 asks = 0;
    uint32 jobs = 0;
    uint32 joins = 0;
    uint32 refused = 0;
    uint32 dropped = 0;  // a yes that no longer held at the world thread (a side changed, went offline or away)
};

#endif
