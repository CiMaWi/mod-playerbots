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
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <variant>

#include "AcceptQuestAction.h"
#include "AiFactory.h"
#include "AwarenessRules.h"
#include "BotKind.h"
#include "BotTraitMgr.h"
#include "BotWatch.h"
#include "Chat.h"
#include "DungeonAsk.h"
#include "Event.h"
#include "EventLog.h"
#include "FriendMgr.h"
#include "FriendRules.h"
#include "FriendsConfig.h"
#include "GameTime.h"
#include "GoalInterface.h"
#include "GoalModel.h"
#include "GoalsJobInputs.h"
#include "Group.h"
#include "GroupMgr.h"
#include "GroupPurposeMgr.h"
#include "GroupRoute.h"
#include "Log.h"
#include "NewRpgInfo.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "PlannerBotState.h"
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
#include "QuestGroupConfig.h"
#include "QuestGroupKey.h"
#include "QuestGroupRules.h"
#include "QuestPackets.h"
#include "RandomPlayerbotMgr.h"
#include "StringFormat.h"
#include "TestConstraints.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "TraitRules.h"
#include "TravelGraph.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldPacket.h"
#include "WorldSession.h"

namespace
{
using GroupPurposeRules::Kind;
using GroupPurposeRules::Purpose;
// WS20f2 (WS.84): the purpose's end word is the rule's cause
static_assert(GroupPurposeRules::END_WORDS[static_cast<size_t>(GroupPurposeRules::EndReason::NoPlan)] ==
              std::string_view(Planner::QuestGroupRules::NO_PLAN_CAUSE));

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
    bool person = false;  // groups-2 GR14: a company's person (QuestGroupBoard::Write)
    uint32 pinNode = 0;   // its place's nearest node (playerbots_travelnode.id; 0: none, no pin)
};

// A roster member's name for the console (its guid while it is offline)
std::string NameOfGuid(uint64 guid)
{
    if (Player const* player = ObjectAccessor::FindConnectedPlayer(ObjectGuid(guid)))
        return player->GetName();
    return std::to_string(ObjectGuid(guid).GetCounter());
}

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
                                       bool alone, uint8 away = 0, uint32 serviceLeft = 0, bool farLane = false,
                                       Planner::QuestOrder const* heldFar = nullptr, uint8 asker = 0,
                                       float personReach = 0.0f)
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
        // GR24e: a member under nodraw holds the group's zone draws
        bool const noDraw = std::any_of(situations.begin(), situations.end(),
                                        [](Planner::Goals::Situation const& situation) { return situation.noDraw; });
        numbers.draws = Planner::GoalRoute::DrawsFor(noDraw, data.crowding ? &data.crowding->zoneDraws : nullptr);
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

using Planner::QuestGroupRules::Answer;
using Planner::QuestGroupRules::Figures;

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

// WS13c: a bot as one side of a forming ask: it may form (QuestGroupBoard::MayForm), lives, is in no battleground, and
// is either lone without a live purpose of its own or a member of a questing group (`group`, else null). The bot's
// group is read: its own map thread, or the world thread while no map update runs
bool FreeToQuest(Player* bot, Group*& group)
{
    group = nullptr;
    if (!bot || !bot->IsInWorld() || !bot->IsAlive() || bot->InBattleground() || bot->InArena())
        return false;
    if (!QuestGroupBoard::MayForm(GET_PLAYERBOT_AI(bot)))
        return false;
    std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
    Group* own = bot->GetGroup();
    if (!own)
        return !purpose;
    if (own->isRaidGroup() || !purpose || purpose->kind != Kind::Questing ||
        purpose->group != own->GetGUID().GetCounter())
        return false;
    group = own;
    return true;
}

// The group's online members, sorted guids: the roster every member's board entry keeps (AwayViewOf's order)
std::vector<uint64> OnlineRoster(Group* group)
{
    std::vector<uint64> roster;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        if (Player* member = ref->GetSource())
            roster.push_back(member->GetGUID().GetRawValue());
    std::sort(roster.begin(), roster.end());
    return roster;
}

// A member's group mapping goes only while it still names this group: one that joined another group meanwhile keeps
// the newer one
void EraseMapping(std::unordered_map<uint64, uint32>& memberGroup, uint64 member, uint32 group)
{
    auto const mapped = memberGroup.find(member);
    if (mapped != memberGroup.end() && mapped->second == group)
        memberGroup.erase(mapped);
}

char const* TriggerWord(QuestGroupBoard::Trigger trigger)
{
    switch (trigger)
    {
        case QuestGroupBoard::Trigger::Friend:
            return "friend";
        case QuestGroupBoard::Trigger::Left:
            return "left";
        case QuestGroupBoard::Trigger::Sight:
            return "sight";
        case QuestGroupBoard::Trigger::Spawn:
            return "spawn";
        default:
            return "tap";
    }
}

// Groups and guilds WS18d (WS.58): whether the bot quests, its running order a quest's; `logToo`: or a quest of its
// log still open (the asker at its planner moment, whose last order may just have ended). The bot's map thread
bool Questing(Player* bot, bool logToo)
{
    PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
    auto const* doing = ai ? std::get_if<NewRpgInfo::DoQuest>(&ai->rpgInfo.data) : nullptr;
    if (doing && doing->order)
        return true;
    if (!logToo)
        return false;
    for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
        if (uint32 const quest = bot->GetQuestSlotQuestId(slot);
            quest && bot->GetQuestStatus(quest) == QUEST_STATUS_INCOMPLETE)
            return true;
    return false;
}

// A join is a moment of every member's planner (WS.34): the moment `group` (reason opportunity_group) and a plan asked
void MarkGroupMoment(Group* group)
{
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        if (Player* member = ref->GetSource())
            if (PlayerbotAI* ai = GET_PLAYERBOT_AI(member))
            {
                ai->planner.AskPlan(Planner::ASK_SITUATION);
                if (ai->planner.goals)
                    ai->planner.goals->group = true;
            }
}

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
}  // namespace

namespace QuestShare
{
// Why a member of the sharer's group on its map does not take a shared quest: the core's push checks in their order
// (WorldSession::HandlePushQuestToParty, whose answers go to the sharer's client), the game's take check split by the
// part that fails; null when the push offers it to the member. A bot no client plays has no log limit (the fork's
// "no limit" mark, questing WQ40), so `log_full` is a player's; its own limits are the quest log's rule (log_rule)
char const* ShareRefusal(Player* member, Quest const* quest)
{
    if (!member->SatisfyQuestStatus(quest, false))
        return "have";
    if (member->GetQuestStatus(quest->GetQuestId()) == QUEST_STATUS_COMPLETE)
        return "finished";
    if (!member->CanTakeQuest(quest, false))
    {
        if (!member->SatisfyQuestLevel(quest, false))
            return "level";
        if (!member->SatisfyQuestPreviousQuest(quest, false) || !member->SatisfyQuestPrevChain(quest, false))
            return "prerequisite";
        return "cant_take";
    }
    if (!member->SatisfyQuestLog(false))
        return "log_full";
    if (member->GetDivider())
        return "busy";
    return nullptr;
}

// World thread: the holder shares the quest with its group as a player does: the core's push offers it to each member
// on its map, and each bot it offered it to accepts by its own check (AcceptQuestShareAction: the game's take and the
// quest log's rule). Rows: `decision:share given` on the holder (value the members on its map, ref the quest) and, on
// each bot member, `taken` (reason `named`: its plan named the share, `party`: offered with the party) or `refused`
// with the reason (ShareRefusal's, or `log_rule`: the bot's own accept, the quest log's rule, refused). Answers the
// members on its map (guids)
std::vector<uint64> GiveShare(Player* holder, uint32 questId, uint64 named)
{
    std::vector<uint64> reached;
    Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
    Group* group = holder->GetGroup();
    if (!quest || !group || !holder->CanShareQuest(questId))
        return reached;
    std::vector<std::pair<Player*, char const*>> members;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member || member == holder || !member->IsInMap(holder))
            continue;
        members.emplace_back(member, ShareRefusal(member, quest));
    }
    WorldLog::Decision(holder, WorldLogFormat::DecisionKind::Share, "given", "plan", static_cast<float>(members.size()),
                       {}, questId);
    WorldPacket packet(CMSG_PUSHQUESTTOPARTY);
    packet << questId;
    WorldPackets::Quest::PushQuestToParty push(std::move(packet));
    push.Read();
    holder->GetSession()->HandlePushQuestToParty(push);
    for (auto const& [member, refusal] : members)
    {
        uint64 const guid = member->GetGUID().GetRawValue();
        reached.push_back(guid);
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(member);
        if (!botAI)
            continue;  // a player's client answers its own offer
        char const* why = refusal;
        if (!why && member->GetDivider() == holder->GetGUID())
        {
            WorldPacket offer(CMSG_PUSHQUESTTOPARTY);
            offer << questId;
            AcceptQuestShareAction accept(botAI);
            accept.Execute(Event("accept quest share", offer, holder));
        }
        if (!why && member->FindQuestSlot(questId) >= member->GetQuestLogSize())
            why = "log_rule";
        if (why)
            WorldLog::Decision(member, WorldLogFormat::DecisionKind::Share, "refused", why, 0.0f, {}, questId);
        else
        {
            // WS20c (WS.81): the value is the receiver's yellow count, the one its log rule read
            Planner::Goals::RoutePlan const* const applied =
                botAI->planner.goals && botAI->planner.goals->plan ? &botAI->planner.goals->plan->route : nullptr;
            WorldLog::Decision(member, WorldLogFormat::DecisionKind::Share, "taken", guid == named ? "named" : "party",
                               applied ? static_cast<float>(applied->yellowTakes) : 0.0f, {}, questId);
        }
    }
    LOG_INFO("playerbots", "Quest group: {} shared quest {} with {} members", holder->GetName(), questId,
             members.size());
    return reached;
}
}  // namespace QuestShare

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
    // WS17c: whether a present member, and an away one, has own work at its first stop (the hold's facts), the clocks
    // its job read; set at the publish: the group's count of held stops over, the last one's node and its StopEnd code
    bool presentWork = false;
    bool awayWork = false;
    Planner::QuestGroupRules::Tuning tuning;
    uint32 stopEnds = 0;
    uint32 lastEndNode = 0;
    uint8 lastEndCode = 0;
    // WS17c (a test fact, `qgroup check gaveway`): the stop held when its job was asked, when the plan's first stop is
    // another while a member's own orders still lead there later (GroupRoute::Build keeps a listed held stop first)
    uint32 gaveWay = 0;
    // WS13c: the members whose break its job reviewed (bit i: roster[i]), each one's figures as the one rule counts
    // them (shared, alone, margin) in roster order, and the one of them that leaves by the rule (-1: none)
    uint32 reviewed = 0;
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
        // WS13b: `away` by the board's view, `awaySince` (getMSTime, 0: present; WS13c's leave reads it) and whether
        // a wait for it ended (`waitedOut`: the plan moved on, left out of the jobs until it is back): AwayMarks
        // WS17f (WS.50): its party wait at the held stop began then (getMSTime, never 0; 0: none), and whether such a
        // wait marked it away (missing at the spot): left out of the side until its look reaches the spot or the stop
        // ends (Member::away in the jobs; the members' views of who is away do not clear it)
        uint32 partyWaitMs = 0;
        bool partyAway = false;
        // WS18h: its rest wait at the stop `restNode` (QuestGroupRules::RestStepOf; a new stop starts clean)
        Planner::QuestGroupRules::RestWait restWait;
        uint32 restNode = 0;
        // WS19a (WS.71): its place of the held stop at `placeNode` as its last empty look at the spot read it
        // (MoveSpotOn); cleared with the stop and a new roster
        std::vector<Planner::QuestFieldExec::PlaceNode> place;
        uint32 placeNode = 0;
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
        // WS17c: the stop ends as its newest job read them (count, the last one's node and code) and the count it wrote
        // its `stop_over` rows for (a member away at an end writes none for it)
        uint32 askedEnds = 0;
        uint32 askedEndNode = 0;
        uint8 askedEndCode = 0;
        uint32 heldEnds = 0;
        // WS13c: its first write (getMSTime, never 0): a goal started since was chosen as a member; the review its
        // break asked (the entry's inputSeq then, 0: none), whether its last write was at a break (a break asks one
        // review, however many writes it takes to plan it), and a leave said (it says nothing more)
        uint32 since = 0;
        uint64 reviewSeq = 0;
        bool atBreak = false;
        bool leaving = false;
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
        uint64 inFlight = 0;  // the job out (its id), 0: none
        uint32 versions = 0;
        uint32 jobs = 0;
        uint32 dropped = 0;        // answers for an older roster, not published
        uint32 failed = 0;         // builds that gave no plan (members on two maps, data not ready)
        float followReach = 0.0f;  // groups-2 GR20: the person's pin reach since it asked to be followed; 0: tuning
        std::shared_ptr<Published const> published;
        // WS13b: who is away (bit i: roster[i]); the count of waits and the last one's stop; `moving`: the wait lasted
        // WaitSeconds (the hold's `waited`), the next plan leaves the members waited for out
        uint8 away = 0;
        uint32 waits = 0;
        uint32 moves = 0;
        uint32 waitCount = 0;  // the last wait's members waited for
        uint32 waitNode = 0;
        bool moving = false;
        // Groups and guilds WS17c (WS.48): the group's held stop, its wait's clock and the stop it left (shut in every
        // member's memory until the next stop is over); the count of stops over, the last one's node and StopEnd code
        Planner::QuestGroupRules::Hold hold;
        uint32 stopEnds = 0;
        uint32 endNode = 0;
        uint8 endCode = 0;
        uint32 gaveWay = 0;  // the plans that moved the held stop off the front with own work there (never reset)
        uint32 endMs = 0;    // when the last stop ended (getMSTime, never 0)
        // WS18g: the service place a member's trip failed at (creature entry) and the stopEnds count then: left out
        // of the plans until the next held stop is over
        uint32 serviceLeft = 0;
        uint32 serviceLeftEnds = 0;
        // WS18h (WS.66): the order of the held stop when the hold took it as a far stop (the group's trip); the jobs
        // lead there while it is held and a present member is short of it
        std::optional<Planner::QuestOrder> heldFar;
        // WS17f (WS.49): the point the group works its held stop around, set by the first member to arrive, moved
        // only while idle; cleared with the stop (EndStop) and a new roster
        Planner::QuestFieldExec::Spot spot;
        // WS20f2 (WS.84): the group's purpose asker (characters.guid, the members' writes name it) and whether a plan
        // was no plan: the group's end is asked once (Update ends its purpose)
        uint32 asker = 0;
        bool ending = false;

        // Groups-2 GR26b: the map of the group's stop; none before its first plan
        std::optional<uint32> StopMap() const { return hold.StopMap(published ? published->stopMap : std::nullopt); }
    };

    // WS17c: the hold's answer. A stop over is written as `stop_over` by every present member at its next take (a
    // member away then writes none), and asks the next plan unless the plan that ended it holds the next stop
    // (`replan`). Waited: the next plan leaves the away members out (WS13b's move), and they write neither the wait
    // nor the move
    static void EndStop(Entry& entry, Planner::QuestGroupRules::Hold::Change const& change, bool replan)
    {
        if (change.ended == Planner::QuestGroupRules::StopEnd::None)
            return;
        entry.spot.Clear();
        for (auto& [guid, mate] : entry.members)
        {
            mate.partyWaitMs = 0;
            mate.partyAway = false;
            mate.place.clear();
            mate.placeNode = 0;
        }
        ++entry.stopEnds;
        entry.endMs = std::max<uint32>(getMSTime(), 1);
        entry.endNode = change.endedNode;
        entry.endCode = static_cast<uint8>(change.ended);
        if (replan)
            ++entry.inputSeq;
        bool const waited = change.ended == Planner::QuestGroupRules::StopEnd::Waited;
        if (waited)
            entry.moving = true;
        for (auto& [guid, mate] : entry.members)
            if (mate.away)
            {
                mate.heldEnds = entry.stopEnds;
                if (waited)
                {
                    mate.waitedOut = true;
                    mate.heldWaits = entry.waits;
                    mate.heldMoves = entry.moves + 1;
                }
            }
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
        bool const busy = !entry.spot.Idle(now);
        entry.spot.Release(member);
        if (busy && entry.spot.Idle(now))
            MarkWork(entry, causer);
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
            entry.hold.Reset();
            entry.spot.Clear();
            entry.ending = false;
            for (auto& [guid, mate] : entry.members)
            {
                mate.NewRoster();
                mate.offMap = false;
                mate.offMapSince = 0;
                mate.partyWaitMs = 0;
                mate.partyAway = false;
                mate.place.clear();
                mate.placeNode = 0;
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
            own.heldEnds = entry.stopEnds;  // WS17c: a stop that ended before it came is not its row
        }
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
                bool const wentAway = gone && !mate.away;
                mate.Seen(gone, now);
                if (wentAway)
                    _state->ReleaseSpot(entry, roster[i], member);  // WS17f: an away member's busy mark lapses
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
        if (Published const* published = entry.published.get())
        {
            own.asked = published->version;
            own.askedWaits = published->waits;
            own.askedMoves = published->moves;
            own.askedWaitNode = published->lastWaitNode;
            own.askedWaitCount = published->lastWaitCount;
            own.askedEnds = published->stopEnds;
            own.askedEndNode = published->lastEndNode;
            own.askedEndCode = published->lastEndCode;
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
                if (!mate.inputs.snapshot || mate.LeftOut())
                {
                    leftOut = leftOut || (mate.inputs.snapshot && mate.LeftOut());
                    continue;
                }
                if ((mate.away || mate.partyAway) && jobRoster.size() < 8)
                    jobAway |= static_cast<uint8>(1u << jobRoster.size());
                if (entry.asker && ObjectGuid(guid).GetCounter() == entry.asker && jobRoster.size() < 8)
                    jobAsker |= static_cast<uint8>(1u << jobRoster.size());
                if (mate.reviewSeq && !mate.away && !mate.leaving && !mate.inputs.person && jobRoster.size() < 32)
                    jobReviewed |= 1u << jobRoster.size();
                jobRoster.push_back(guid);
                jobLevels.push_back(static_cast<uint8>(mate.inputs.snapshot->level));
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
                followReach = entry.followReach;
                leftNode = entry.hold.Left();
                held = {entry.hold.Held().word, entry.hold.Held().node};
                serviceLeft = entry.serviceLeftEnds == entry.stopEnds ? entry.serviceLeft : 0;
                // WS18h: the held far stop leads while a present member is short of it (GoalApply::FAR_ARRIVED_YARDS:
                // a member's trip ends there); once all are there the plan is the place's own
                if (entry.heldFar && held.node && entry.heldFar->node == held.node)
                    for (size_t i = 0; i < asked.size(); ++i)
                    {
                        auto const& at = asked[i].snapshot->position;
                        bool const away = i < 8 && ((jobAway >> i) & 1);
                        if (!away && (at.map != entry.heldFar->mapId ||
                                      std::hypot(at.x - entry.heldFar->x, at.y - entry.heldFar->y) >
                                          Planner::GoalApply::FAR_ARRIVED_YARDS))
                            heldFar = entry.heldFar;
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
    if (jobReviewed)
        social = SocialOf(jobRoster, jobLevels, ObjectAccessor::FindConnectedPlayer(ObjectGuid(member)));
    bool const posted = Planner::Pool().Post(
        [this, group, job, token, inputSeq, moving, leftOut, leftNode, held, heldFar, serviceLeft, jobAway, jobAsker,
         jobReviewed, tuning, followReach, jobRoster = std::move(jobRoster), asked = std::move(asked),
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
                        if (jobReviewed && social.size() == count)
                        {
                            published->figures = social;
                            published->margins.assign(count, 0.0f);
                            for (size_t i = 0; i < count; ++i)
                            {
                                if (!((jobReviewed >> i) & 1u))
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
                                published->reviewed |= 1u << i;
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
    Planner::QuestOrder const* first = nullptr;
    if (published->route)
        if (size_t const at = FirstStop(published->route->orders); at < published->route->orders.size())
            first = &published->route->orders[at];
    uint32 const waitBefore = entry.hold.WaitFromMs();
    if (published->gaveWay && published->gaveWay == entry.hold.Held().node)
        ++entry.gaveWay;
    Planner::QuestGroupRules::Hold::Change const change =
        entry.hold.Plan(first, published->presentWork, published->awayWork, std::max<uint32>(getMSTime(), 1),
                        published->tuning, !moving);
    State::EndStop(entry, change, !change.taken);
    if (change.taken)
    {
        if (first && first->stop == Planner::QuestStopKind::Far)
            entry.heldFar = *first;
        else
            entry.heldFar.reset();
    }
    if (change.reopened)
        ++entry.inputSeq;  // the stop left is open again: the next plan may lead there
    if (moving)
    {
        // The wait ended (the hold's `waited`): this plan left the members waited for out
        entry.moving = false;
        ++entry.moves;
    }
    else if (published->wait && !entry.moving && entry.hold.WaitFromMs() && entry.hold.WaitFromMs() != waitBefore)
    {
        // A wait's first plan: the hold started its clock; a plan of the same wait keeps it (its members wrote its row)
        ++entry.waits;
        entry.waitNode = published->waitNode;
        entry.waitCount = published->wait;
        // A member away in it writes no wait row
        for (size_t i = 0; i < published->roster.size() && i < 8; ++i)
            if ((published->away >> i) & 1)
                entry.members[published->roster[i]].heldWaits = entry.waits;
    }
    published->waits = entry.waits;
    published->moves = entry.moves;
    published->lastWaitNode = entry.waitNode;
    published->lastWaitCount = entry.waitCount;
    published->stopEnds = entry.stopEnds;
    published->lastEndNode = entry.endNode;
    published->lastEndCode = entry.endCode;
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
    if ((entry.away ^ away) & known)
        return true;
    // WS17c: the held stop's clocks (the wait for away members, the bound): an end makes the plan old
    Planner::QuestGroupRules::Hold::Change const change =
        entry.hold.Tick(std::max<uint32>(getMSTime(), 1), QuestGroupConfigStorage());
    if (change.ended != Planner::QuestGroupRules::StopEnd::None)
    {
        State::EndStop(entry, change, true);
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
    if (found == _state->groups.end() || !found->second.published)
        return false;
    Published const& published = *found->second.published;
    for (size_t i = 0; i < published.roster.size() && i < published.figures.size(); ++i)
        if (published.roster[i] == member)
        {
            out.shared = published.figures[i].shared;
            out.alone = published.figures[i].alone;
            return true;
        }
    return false;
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
    state.heldMs = std::max<uint32>(getMSTime(), 1);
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
        // WS17c: the held stop over, once per present member (the last end since its last take)
        if (state.askedEnds > state.heldEnds)
        {
            if (!state.askedAway)
            {
                took.stopOverNode = state.askedEndNode;
                took.stopOverCode = state.askedEndCode;
            }
            state.heldEnds = state.askedEnds;
        }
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
    State::EndStop(entry, entry.hold.Failed(node, std::max<uint32>(getMSTime(), 1), QuestGroupConfigStorage()), true);
}

QuestGroupBoard::RestHold QuestGroupBoard::NoteRestWait(uint64 member, uint32 node, bool mateRests)
{
    RestHold answer;
    if (!_members.load(std::memory_order_relaxed) || !node)
        return answer;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    State::Entry* const entry = _state->EntryOf(member, &own);
    if (!entry || own->away)
        return answer;
    if (own->restNode != node)
    {
        own->restNode = node;
        own->restWait = {};
    }
    Planner::QuestGroupRules::RestAnswer const step = Planner::QuestGroupRules::RestStepOf(
        own->restWait, mateRests, std::max<uint32>(getMSTime(), 1), QuestGroupConfigStorage());
    answer.hold = step.step == Planner::QuestGroupRules::RestStep::Hold;
    answer.begun = step.begun;
    answer.over = step.step == Planner::QuestGroupRules::RestStep::Over;
    return answer;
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

// WS17f: the member's board entry and its own state, under the mutex; null when it has none
QuestGroupBoard::State::Entry* QuestGroupBoard::State::EntryOf(uint64 member, Member** own)
{
    auto const group = memberGroup.find(member);
    if (group == memberGroup.end())
        return nullptr;
    auto const found = groups.find(group->second);
    if (found == groups.end())
        return nullptr;
    auto const mate = found->second.members.find(member);
    if (mate == found->second.members.end())
        return nullptr;
    *own = &mate->second;
    return &found->second;
}

QuestGroupBoard::SpotView QuestGroupBoard::ReadSpot(uint64 member, uint32 node, float x, float y, float z, float atX,
                                                    float atY, bool found)
{
    SpotView view;
    if (!_members.load(std::memory_order_relaxed) || !node)
        return view;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    State::Entry* const entry = _state->EntryOf(member, &own);
    if (!entry || own->away || entry->hold.Held().node != node)
        return view;
    Planner::QuestFieldExec::Spot& spot = entry->spot;
    if (!spot.set || spot.node != node)
    {
        if (!found)
            return view;  // nothing in sight yet: the order's own look and walk
        spot.Arrive(node, x, y, z);
        view.set = true;
        _state->MarkWork(*entry, member);  // LG17: the members on their way walk to the spot now
    }
    _state->ReleaseSpot(*entry, member, member);
    // WS17f (WS.50): a member a party wait marked away is back at the spot; the plan counts it again
    if (own->partyAway && std::hypot(atX - spot.x, atY - spot.y) <= AwarenessRules::STRENGTH.helpYards)
    {
        own->partyAway = false;
        ++entry->inputSeq;
    }
    view.on = true;
    view.idle = spot.Idle(getMSTime());
    view.waiting = own->partyWaitMs != 0;
    view.x = spot.x;
    view.y = spot.y;
    view.z = spot.z;
    view.at = spot.at;
    return view;
}

bool QuestGroupBoard::MoveSpot(uint64 member, uint32 node, float x, float y, float z)
{
    if (!_members.load(std::memory_order_relaxed) || !node)
        return false;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    State::Entry* const entry = _state->EntryOf(member, &own);
    if (!entry || own->away || entry->hold.Held().node != node || entry->spot.node != node)
        return false;
    entry->spot.MoveTo(x, y, z);
    entry->spot.Busy(member, getMSTime());
    _state->MarkWork(*entry, member);  // LG17
    return true;
}

Planner::QuestFieldExec::SpotChoice QuestGroupBoard::MoveSpotOn(
    uint64 member, uint32 node, uint32 at, std::vector<Planner::QuestFieldExec::PlaceNode> const& place,
    uint32 leftUntilMs, float atX, float atY)
{
    using Planner::QuestFieldExec::PlaceNode;
    Planner::QuestFieldExec::SpotChoice choice;  // Stay
    if (!_members.load(std::memory_order_relaxed) || !node)
        return choice;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    State::Entry* const entry = _state->EntryOf(member, &own);
    if (!entry || own->away || entry->hold.Held().node != node)
        return choice;
    Planner::QuestFieldExec::Spot& spot = entry->spot;
    if (!spot.set || spot.node != node || spot.at != at)
        return choice;
    own->place = place;
    own->placeNode = node;
    // The place: the nodes the present members published for this stop, each once
    std::vector<PlaceNode> nodes;
    for (auto const& [guid, mate] : entry->members)
        if (!mate.away && !mate.partyAway && mate.placeNode == node)
            for (PlaceNode const& one : mate.place)
                if (std::none_of(nodes.begin(), nodes.end(),
                                 [&one](PlaceNode const& known) { return known.node == one.node; }))
                    nodes.push_back(one);
    uint32 const now = getMSTime();
    std::vector<Planner::QuestFieldExec::Candidate> none;
    choice = Planner::QuestFieldExec::SpotAnswer(none, spot, atX, atY, spot.Idle(now),
                                                 AwarenessRules::STRENGTH.helpYards, nodes, now);
    if (choice.word == Planner::QuestFieldExec::SpotWord::Next)
    {
        spot.MoveOn({choice.node, choice.x, choice.y, choice.z, true}, leftUntilMs, now);
        _state->MarkWork(*entry, member);  // LG17
    }
    return choice;
}

bool QuestGroupBoard::TakeWork(uint64 member)
{
    if (!_state->workCount.load(std::memory_order_acquire))
        return false;
    std::lock_guard<std::mutex> lock(_state->mutex);
    if (!_state->workDue.erase(member))
        return false;
    _state->workCount.store(static_cast<uint32>(_state->workDue.size()), std::memory_order_release);
    return true;
}

void QuestGroupBoard::NoteSpotBusy(uint64 member, uint32 node)
{
    if (!_members.load(std::memory_order_relaxed) || !node)
        return;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    State::Entry* const entry = _state->EntryOf(member, &own);
    if (entry && !own->away && entry->spot.set && entry->spot.node == node)
        entry->spot.Busy(member, getMSTime());
}

void QuestGroupBoard::NoteSpotRelease(uint64 member)
{
    if (!_members.load(std::memory_order_relaxed))
        return;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    if (State::Entry* const entry = _state->EntryOf(member, &own))
    {
        _state->ReleaseSpot(*entry, member, member);
        own->partyWaitMs = 0;  // a wait belongs to the order that stood at the stop: one back later waits anew
    }
}

QuestGroupBoard::PartyWait QuestGroupBoard::NotePartyWait(uint64 member, uint32 node,
                                                          std::vector<uint64> const& missing)
{
    PartyWait wait;
    if (!_members.load(std::memory_order_relaxed) || !node)
        return wait;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    State::Entry* const entry = _state->EntryOf(member, &own);
    if (!entry || own->away || entry->hold.Held().node != node)
        return wait;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (!own->partyWaitMs)
    {
        own->partyWaitMs = now;
        wait.begun = true;
        return wait;
    }
    if (!Planner::QuestGroupRules::PartyWaitOver(own->partyWaitMs, now, QuestGroupConfigStorage()))
        return wait;
    for (uint64 guid : missing)
    {
        auto const mate = entry->members.find(guid);
        if (mate == entry->members.end() || mate->second.away || mate->second.partyAway)
            continue;
        mate->second.partyAway = true;
        _state->ReleaseSpot(*entry, guid, member);
        wait.over = true;
    }
    // One mark a wait: a member still short waits anew under the plan made for those there. With nobody left to mark
    // (none missing, or all marked) the clock stays over, so no new wait begins and no row repeats: the member stands
    // until those at the spot hold, the plan drops the stop or the hold's bound ends it
    if (wait.over)
    {
        own->partyWaitMs = 0;
        ++entry->inputSeq;
    }
    return wait;
}

void QuestGroupBoard::NotePartyReady(uint64 member)
{
    if (!_members.load(std::memory_order_relaxed))
        return;
    std::lock_guard<std::mutex> lock(_state->mutex);
    State::Member* own = nullptr;
    if (_state->EntryOf(member, &own))
        own->partyWaitMs = 0;
}

bool QuestGroupBoard::ReadShare(uint64 member) const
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
    return own != found->second.members.end() && own->second.shared;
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

bool QuestGroupBoard::MayForm(PlayerbotAI* botAI)
{
    if (!botAI || botAI->GetMaster() ||
        !TestConstraints::FormsQuestGroups(botAI->testConstraints, QuestGroupConfigStorage().FreeForming))
        return false;
    Player* bot = botAI->GetBot();
    // WS20f2 (WS.84): a bot under way on its own far trip neither asks nor is asked (a member's trip to its group's
    // stop is its near route's share, not a far goal)
    if (Planner::GoalApply::BotGoals const* goals = botAI->planner.goals.get())
        if (!Planner::QuestGroupRules::FreeOfFarTrip(Planner::GoalApply::IsFarRoute(goals->slot.Query()),
                                                     goals->route.running.has_value()))
            return false;
    // The planner's own test of a bot that plays free (PlannerIndexes ListedInWho): the persistent flag in a living
    // world, the manager's answer otherwise
    return bot && (BotKind::LivingWorld() ? botAI->IsPersistentBot() : sRandomPlayerbotMgr.IsRandomBot(bot));
}

bool QuestGroupBoard::InInterlude(Player* bot)
{
    PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
    if (!ai)
        return false;
    Planner::GoalApply::BotGoals const* goals = ai->planner.goals.get();
    // Groups-guilds WS18g (WS.65): an errand trip under the Quest route goal is the member's share of its group's
    // service stop, with the group; a goal of an interlude kind (a sick bot's errand) and a lone bot's trip stay away
    bool const groupService = goals && goals->slot.Query().kind == Planner::Goals::GoalKind::Quest &&
                              goals->route.running && goals->route.running->stop == Planner::QuestStopKind::Service;
    if (ai->rpgInfo.GetStatus() == RPG_ERRANDS && !groupService)
        return true;
    return goals && Planner::QuestGroupRules::Classify(goals->slot.Query().kind, false, false) ==
                        Planner::QuestGroupRules::Use::Interlude;
}

bool QuestGroupBoard::AskBotsSeen(Player* bot, Trigger cause, Planner::GoalsInputs const* inputs, Player* tapper,
                                  std::string_view* gate)
{
    // WS.70: a lone bot waiting at the node it saw empty (nothing found since) is the spawn trigger's
    // (AskSpawnMate), asker or asked: it learns the respawn there and asks by it, or moves on and is seen again
    auto const awaitsRespawn = [](Player* player)
    {
        PlayerbotAI* const ai = GET_PLAYERBOT_AI(player);
        auto const* doing = ai ? std::get_if<NewRpgInfo::DoQuest>(&ai->rpgInfo.data) : nullptr;
        return doing && doing->order && Planner::QuestFieldExec::EmptyHolds(*doing->order);
    };
    bool const sight = cause == Trigger::Sight;
    if (sight && awaitsRespawn(bot))
        return false;
    // The cheap gates first: a free lone bot, alive, not in an interlude, questing; then the look
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI || !MayForm(botAI) || bot->GetGroup() || !bot->IsInWorld() || !bot->IsAlive() || InInterlude(bot) ||
        !Questing(bot, true))
        return false;
    namespace Rules = Planner::QuestGroupRules;
    QuestGroupConfig const& config = QuestGroupConfigStorage();
    // The AI's look is the sight distance's: an AskYards above it reaches no farther
    float const reach = static_cast<float>(config.AskYards);
    uint32 const level = bot->GetLevel();
    Rules::Seat const mine = DungeonAsk::SeatOf(bot);
    struct Candidate
    {
        Rules::Partner rank;
        Player* player;
    };
    std::vector<Candidate> candidates;
    // WS19f (WS.74): the gate of the player seen that came farthest, by stage (0: nobody seen)
    uint8 stage = 0;
    auto const failed = [gate, &stage](uint8 at, std::string_view word)
    {
        if (gate && at > stage)
        {
            stage = at;
            *gate = word;
        }
    };
    // A lone questing bot, or a member of a questing group with a free seat (the group seen through its nearest
    // member), on the bot's map within reach and the level gap, free to quest. O(the players in sight)
    auto const consider = [&](Player* other)
    {
        if (!other || other == bot || !other->IsInWorld() || other->GetMap() != bot->GetMap())
            return;
        float const yards = bot->GetDistance(other);
        uint32 const otherLevel = other->GetLevel();
        Group* group = nullptr;
        if (yards > reach)
            return failed(1, "reach");
        if ((otherLevel > level ? otherLevel - level : level - otherLevel) > config.LevelGap)
            return failed(2, "level");
        if (!FreeToQuest(other, group))
            return failed(3, "free");
        // Before the seats: neither side may be on a trip of its own to another continent (groups-2 GR26b)
        if (JoinsApart(bot, other, group))
            return failed(4, "apart");
        int fit = 0;
        if (group)
        {
            if (GroupPurposeMgr::BotSeats(group) >= MAX_MEMBERS)
                return failed(4, "full");
            std::vector<Rules::Seat> seats;
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                if (Player* member = ref->GetSource())
                    seats.push_back(DungeonAsk::SeatSeenBy(member, bot));  // a member on another map: its class
            fit = Rules::Fit(mine, seats, config);
        }
        else
        {
            if (!Questing(other, false) || (sight && awaitsRespawn(other)))
                return failed(4, "lone");
            fit = Rules::Fit(DungeonAsk::SeatOf(other), std::span<Rules::Seat const>(&mine, 1), config);
        }
        uint64 const side = group ? group->GetGUID().GetRawValue() : other->GetGUID().GetRawValue();
        Rules::Partner const rank{fit, yards, side};
        auto const seen = std::find_if(candidates.begin(), candidates.end(),
                                       [side](Candidate const& known) { return known.rank.guid == side; });
        if (seen == candidates.end())
            candidates.push_back({rank, other});
        else if (yards < seen->rank.yards)
            *seen = {rank, other};
    };
    // At a tap the tapper is a candidate, in sight or not
    consider(tapper);
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("nearest friendly players")->Get())
        consider(ObjectAccessor::GetPlayer(*bot, guid));
    if (candidates.empty())
        return false;
    // Only the pairs that may be asked now: one refused or asking neighbour does not keep the bot from the others
    uint64 const self = bot->GetGUID().GetRawValue();
    uint32 const now = static_cast<uint32>(GameTime::GetGameTime().count());
    {
        std::lock_guard<std::mutex> lock(_state->formMutex);
        std::erase_if(candidates, [this, self, now, &config](Candidate const& candidate)
                      { return !_state->pairs.MayAsk(self, candidate.rank.guid, now, config); });
    }
    if (candidates.empty())
        failed(5, "pair");
    // WS17d (WS.51), WS.63: the best fit, then the nearest, then the lower guid; the first that is asked
    std::sort(candidates.begin(), candidates.end(),
              [](Candidate const& a, Candidate const& b) { return Rules::BetterPartner(a.rank, b.rank); });
    for (Candidate const& candidate : candidates)
    {
        std::string_view refused;
        if (Ask(bot, candidate.player, cause, inputs, nullptr, gate ? &refused : nullptr))
            return true;
        failed(6, refused);  // the best candidate's refusal
    }
    return false;
}

void QuestGroupBoard::AskSpawnMate(Player* bot, Player* partner) { Ask(bot, partner, Trigger::Spawn, nullptr); }

void QuestGroupBoard::ClearAsked(Player* bot)
{
    uint64 const self = bot->GetGUID().GetRawValue();
    Group const* group = bot->GetGroup();
    uint64 const groupGuid = group ? group->GetGUID().GetRawValue() : 0;
    std::lock_guard<std::mutex> lock(_state->formMutex);
    _state->pairs.Clear(self);
    if (groupGuid)
        _state->pairs.Clear(groupGuid);
}

void QuestGroupBoard::AtMoment(Player* bot, Planner::GoalsInputs const& inputs)
{
    if (!MayForm(GET_PLAYERBOT_AI(bot)))
        return;
    // The friend trigger first, then the sight trigger when it asked nobody: one ask a moment
    auto const askFriend = [this, bot, &inputs]()
    {
        if (Group const* group = bot->GetGroup(); group && GroupPurposeMgr::BotSeats(group) >= MAX_MEMBERS)
            return false;
        std::shared_ptr<FriendRules::FriendView const> const view = Friends::View();
        std::vector<std::pair<uint32, uint32>> const& pairs = view->Of(bot->GetGUID().GetCounter());
        if (pairs.empty())
            return false;
        std::shared_ptr<Planner::WhoSnapshot const> const who = Planner::Who();
        if (!who)
            return false;
        uint32 const friendScore = sPlayerbotAIConfig.Friends.FriendScore;
        uint32 const levelGap = QuestGroupConfigStorage().LevelGap;
        uint32 const level = bot->GetLevel();
        for (auto const& [partner, score] : pairs)
        {
            if (score < friendScore)
                continue;
            // Online in the bot's zone and instance within the level gap, by the crowding pass's who (up to one pass
            // old; Ask reads the bots themselves)
            Planner::WhoEntry const* entry = who->Find(partner);
            if (!entry || entry->zoneId != bot->GetZoneId() || entry->mapId != bot->GetMapId() ||
                entry->instanceId != bot->GetInstanceId())
                continue;
            uint32 const gap = entry->level > level ? entry->level - level : level - entry->level;
            if (gap > levelGap)
                continue;
            Player* other = ObjectAccessor::GetPlayer(bot->GetMap(), ObjectGuid::Create<HighGuid::Player>(partner));
            if (other && Ask(bot, other, Trigger::Friend, &inputs))
                return true;
        }
        return false;
    };
    if (!askFriend())
        AskBotsSeen(bot, Trigger::Sight, &inputs);
}

bool QuestGroupBoard::Ask(Player* asker, Player* candidate, Trigger trigger, Planner::GoalsInputs const* askerInputs,
                          FormAnswer const* again, std::string_view* gate)
{
    auto const refuse = [gate](std::string_view word)
    {
        if (gate)
            *gate = word;
        return false;
    };
    if (!asker || !candidate || asker == candidate || asker->GetMap() != candidate->GetMap())
        return refuse("free");
    Group* askerGroup = nullptr;
    Group* candidateGroup = nullptr;
    if (!FreeToQuest(asker, askerGroup) || !FreeToQuest(candidate, candidateGroup))
        return refuse("free");
    // WS16d-2 (WS.41): a bot in an interlude neither asks nor is asked, a refusal that writes nothing, so the pair is
    // asked again at its next moment (PairMemory::TakeAsk; a player going to sell does not join at the camp)
    bool const interlude = InInterlude(asker) || InInterlude(candidate);
    // Two groups never merge, and a member's own group is no ask
    if (askerGroup && candidateGroup)
        return refuse("groups");
    // The lone bot is the newcomer; of two lone bots the asker, the other being a group of one
    Player* const newcomer = askerGroup ? candidate : asker;
    Player* const other = askerGroup ? asker : candidate;
    Group* const group = askerGroup ? askerGroup : candidateGroup;
    // An ask again is about a group (a lone side's inputs are read on its map thread only)
    if (again && (!group || newcomer != asker))
        return refuse("again");
    // Groups-2 GR26b (GR.19): a refusal that writes nothing and takes no ask, as an interlude's
    if (JoinsApart(newcomer, other, group))
        return refuse("apart");
    uint64 const self = newcomer->GetGUID().GetRawValue();
    uint64 const side = group ? group->GetGUID().GetRawValue() : other->GetGUID().GetRawValue();
    uint32 const ref = group ? group->GetGUID().GetCounter() : other->GetGUID().GetCounter();
    Planner::QuestGroupRules::Tuning const tuning = QuestGroupConfigStorage();
    uint32 const now = static_cast<uint32>(GameTime::GetGameTime().count());

    // The side's members in roster order: a group's from its board (a group whose members have not all written yet is
    // asked later), a lone bot's built here
    std::vector<uint64> roster;
    std::vector<Inputs> inputs;
    std::vector<uint8> levels;
    bool const full = group && GroupPurposeMgr::BotSeats(group) >= MAX_MEMBERS;
    if (group && !full)
    {
        std::lock_guard<std::mutex> lock(_state->mutex);
        auto const found = _state->groups.find(group->GetGUID().GetCounter());
        if (found == _state->groups.end())
            return refuse("board");
        if (found->second.roster != OnlineRoster(group))
            return refuse("roster");
        for (uint64 guid : found->second.roster)
        {
            auto const member = found->second.members.find(guid);
            if (member == found->second.members.end() || !member->second.inputs.snapshot)
                return refuse("inputs");
            roster.push_back(guid);
            inputs.push_back(member->second.inputs);
            levels.push_back(static_cast<uint8>(member->second.inputs.snapshot->level));
        }
    }
    {
        std::lock_guard<std::mutex> lock(_state->formMutex);
        if (!_state->pairs.TakeAsk(self, side, now, tuning, interlude))
            return refuse(interlude ? "interlude" : "pair");
        ++_state->asks;
    }
    // WS18d: the ask taken, on the asker with its cause, ref the other side (the lone bot or the group); an ask again
    // is the dropped yes's own ask
    if (!again)
        WorldLog::Decision(asker, WorldLogFormat::DecisionKind::QGroup, "ask", TriggerWord(trigger), 0.0f, {},
                           askerGroup ? newcomer->GetGUID().GetCounter() : ref);
    // A full group and the level gap are answered here, before any plan is built (QuestGroupRules::Join's order)
    if (!group)
        levels.push_back(static_cast<uint8>(other->GetLevel()));
    uint8 const level = static_cast<uint8>(newcomer->GetLevel());
    bool const gap = std::any_of(levels.begin(), levels.end(), [level, &tuning](uint8 member)
                                 { return (member > level ? member - level : level - member) > tuning.LevelGap; });
    if (full || gap)
    {
        Answer const answer = full ? Answer::Full : Answer::Gap;
        WorldLog::Decision(newcomer, WorldLogFormat::DecisionKind::QGroup, "refused",
                           Planner::QuestGroupRules::Word(answer), 0.0f, {}, ref);
        std::lock_guard<std::mutex> lock(_state->formMutex);
        _state->pairs.Refused(self, side, now);
        ++_state->refused;
        return true;
    }

    // The lone bots' inputs, as their goals jobs take them (one map: the asker's thread updates both)
    auto const own = [](Player* bot, Planner::GoalsInputs const* given)
    {
        if (given)
            return Inputs{std::make_shared<Planner::Snapshot const>(given->snapshot),
                          std::make_shared<Planner::Goals::Situation const>(given->situation)};
        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        Planner::GoalsInputs built = Planner::GoalsInputsOf(ai, bot, ai->planner.stateVersion, getMSTime());
        return Inputs{std::make_shared<Planner::Snapshot const>(std::move(built.snapshot)),
                      std::make_shared<Planner::Goals::Situation const>(std::move(built.situation))};
    };
    if (!group)
    {
        roster.push_back(other->GetGUID().GetRawValue());
        inputs.push_back(own(other, nullptr));
    }
    inputs.push_back(again ? again->lone : own(newcomer, newcomer == asker ? askerInputs : nullptr));

    // Each member of the group as it would be: its level, its best friendship with another member, its sociability
    std::vector<uint64> everyone = roster;
    everyone.push_back(self);
    levels.push_back(level);
    std::vector<Planner::QuestGroupRules::Member> members = SocialOf(everyone, levels, asker);

    FormAnswer answer;
    answer.asker = asker->GetGUID().GetRawValue();
    answer.newcomer = self;
    answer.other = group ? 0 : other->GetGUID().GetRawValue();
    answer.group = group ? group->GetGUID().GetCounter() : 0;
    answer.roster = group ? roster : std::vector<uint64>{};
    answer.trigger = trigger;
    std::span<Planner::QuestGroupRules::Member const> const asked(members.data(), members.size() - 1);
    answer.step = Planner::QuestGroupRules::JoinBar(members.back(), asked, tuning) - 1.0f;
    answer.fit = Planner::QuestGroupRules::FitOf(members.back(), asked, tuning);
    answer.lone = inputs.back();
    answer.tries = again ? static_cast<uint8>(again->tries + 1) : 0;

    // The evaluation job (a planner worker): the shared plan with the newcomer, then the newcomer's own route; the
    // members' own routes only when its gain passes, since the one rule answers the gain first
    Planner::QuestJobData data = Planner::QuestJobDataNow();
    Planner::RouteCostInputs route = Planner::RouteCostInputsNow();
    bool const posted = Planner::Pool().Post(
        [this, answer = std::move(answer), members = std::move(members), inputs = std::move(inputs),
         data = std::move(data), route = std::move(route), tuning]() mutable
        {
            auto const started = std::chrono::steady_clock::now();
            try
            {
                size_t const count = inputs.size();
                if (data.quests && data.nodes)
                {
                    Planner::GroupRoute::Plan const shared = BuildMembers(data, route, inputs, 0, {}, false);
                    if (shared.members.size() == count)
                    {
                        answer.built = true;
                        for (size_t i = 0; i < count; ++i)
                            members[i].shared = FiguresOf(shared.members[i].route);
                        auto const aloneOf = [&](size_t i)
                        {
                            Planner::GroupRoute::Plan const own = BuildMembers(data, route, {inputs[i]}, 0, {}, true);
                            return own.members.size() == 1 ? FiguresOf(own.members[0].route) : Figures{};
                        };
                        Planner::QuestGroupRules::Member& newcomer = members.back();
                        newcomer.alone = aloneOf(count - 1);
                        std::span<Planner::QuestGroupRules::Member const> const side(members.data(), count - 1);
                        // The members' own routes still zero: each passes its stay test, so the answer is the gain's
                        answer.answer = Planner::QuestGroupRules::Join(newcomer, false, side, tuning);
                        if (answer.answer == Answer::Join)
                        {
                            for (size_t i = 0; i + 1 < count; ++i)
                                members[i].alone = aloneOf(i);
                            answer.answer = Planner::QuestGroupRules::Join(newcomer, false, side, tuning);
                        }
                        for (size_t i = 0; answer.answer == Answer::Member && i + 1 < count; ++i)
                            if (!Planner::QuestGroupRules::Stays(members[i], tuning, count))
                            {
                                answer.memberShared = members[i].shared;
                                answer.memberAlone = members[i].alone;
                                break;
                            }
                        answer.shared = newcomer.shared;
                        answer.alone = newcomer.alone;
                    }
                }
            }
            catch (...)
            {
                answer.built = false;
            }
            {
                std::lock_guard<std::mutex> lock(_state->formMutex);
                _state->answers.push_back(std::move(answer));
                _state->answersWaiting.store(true, std::memory_order_release);
            }
            if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "planner qgroup ask"))
                row->Record(static_cast<uint64>(std::max<long long>(
                    std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started)
                        .count(),
                    0)));
        });
    std::lock_guard<std::mutex> lock(_state->formMutex);
    if (posted)
        ++_state->jobs;
    else
    {
        ++_state->dropped;
        _state->pairs.Release(self, side);  // no answer comes: the pair may be asked again at once
    }
    return true;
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

void QuestGroupBoard::GiveShares(uint32 now)
{
    _state->lastShareCheck = now;
    std::vector<State::PendingShare> pending;
    {
        std::lock_guard<std::mutex> lock(_state->mutex);
        pending = _state->pendingShares;
    }
    // (member, quest): offered, or nothing more to give (a share given reaches every member on the holder's map)
    std::vector<std::pair<uint64, uint32>> settled;
    auto const isSettled = [&settled](uint64 member, uint32 quest)
    { return std::find(settled.begin(), settled.end(), std::make_pair(member, quest)) != settled.end(); };
    for (State::PendingShare const& share : pending)
    {
        if (isSettled(share.recipient, share.quest))
            continue;
        Player* recipient = ObjectAccessor::FindConnectedPlayer(ObjectGuid(share.recipient));
        Player* holder = ObjectAccessor::FindConnectedPlayer(ObjectGuid(share.holder));
        Group* group = recipient ? recipient->GetGroup() : nullptr;
        if (!holder || !group || holder->GetGroup() != group || group->GetGUID().GetCounter() != share.group ||
            !recipient->IsInWorld() || !holder->IsInWorld() ||
            recipient->FindQuestSlot(share.quest) < recipient->GetQuestLogSize() ||
            holder->FindQuestSlot(share.quest) >= holder->GetQuestLogSize())
        {
            settled.emplace_back(share.recipient, share.quest);
            continue;
        }
        if (!holder->IsWithinDistInMap(recipient, SHARE_YARDS))
            continue;
        for (uint64 member : QuestShare::GiveShare(holder, share.quest, share.recipient))
            settled.emplace_back(member, share.quest);
        settled.emplace_back(share.recipient, share.quest);
    }
    if (settled.empty())
        return;
    std::lock_guard<std::mutex> lock(_state->mutex);
    std::erase_if(_state->pendingShares,
                  [&isSettled](State::PendingShare const& share) { return isSettled(share.recipient, share.quest); });
    for (auto const& [member, quest] : settled)
    {
        auto const group = _state->memberGroup.find(member);
        if (group == _state->memberGroup.end())
            continue;
        auto const entry = _state->groups.find(group->second);
        if (entry == _state->groups.end())
            continue;
        auto const own = entry->second.members.find(member);
        if (own != entry->second.members.end() &&
            std::find(own->second.offered.begin(), own->second.offered.end(), quest) == own->second.offered.end())
            own->second.offered.push_back(quest);
    }
    _sharesDue.store(static_cast<uint32>(_state->pendingShares.size()), std::memory_order_relaxed);
}

void QuestGroupBoard::Apply(FormAnswer const& answer)
{
    auto const count = [this](uint32 State::* counter)
    {
        std::lock_guard<std::mutex> lock(_state->formMutex);
        ++((*_state).*counter);
    };
    // WS18d (WS.63): the ask's pair is settled once, as the answer comes: a refusal stamps it for AskSeconds; a yes,
    // joined or dropped below (an ask again is a new pair's ask), lets it be asked again at once
    bool const refusal = !answer.built || answer.answer != Answer::Join;
    {
        uint64 const side =
            answer.group ? ObjectGuid::Create<HighGuid::Group>(answer.group).GetRawValue() : answer.other;
        std::lock_guard<std::mutex> lock(_state->formMutex);
        if (refusal)
            _state->pairs.Refused(answer.newcomer, side, static_cast<uint32>(GameTime::GetGameTime().count()));
        else
            _state->pairs.Release(answer.newcomer, side);
    }
    Player* newcomer = ObjectAccessor::FindConnectedPlayer(ObjectGuid(answer.newcomer));
    if (!newcomer)
        return count(&State::dropped);
    float const alone = answer.alone.Rate();
    float const shared = answer.shared.Rate();
    // A Member refusal names the member below its stay test in place of the step (five alternatives at most)
    bool const member = answer.built && answer.answer == Answer::Member;
    WorldLogFormat::Alternatives figures{{"alone", alone}, {"shared", shared}, {"fit", static_cast<float>(answer.fit)}};
    if (member)
    {
        figures.Add({"m_alone", answer.memberAlone.Rate()});
        figures.Add({"m_shared", answer.memberShared.Rate()});
    }
    else
        figures.Add({"step", answer.step});
    float const value = alone > 0.0f ? shared / alone : 0.0f;
    uint32 const ref = answer.group ? answer.group : ObjectGuid(answer.other).GetCounter();
    if (refusal)
    {
        WorldLog::Decision(newcomer, WorldLogFormat::DecisionKind::QGroup, "refused",
                           answer.built ? Planner::QuestGroupRules::Word(answer.answer) : "no_plan", value, figures,
                           ref);
        return count(&State::refused);
    }

    // The yes holds only while both sides are as the job read them; a side that joined a group or a group that changed
    // is asked again, a few times within AGAIN_MS
    Group* lone = nullptr;
    if (!FreeToQuest(newcomer, lone) || lone)
        return count(&State::dropped);
    auto const askAgain = [this, &answer](Player* member)
    {
        std::lock_guard<std::mutex> lock(_state->formMutex);
        ++_state->dropped;
        if (!member || answer.tries >= AGAIN_TRIES)
            return;
        FormAnswer retry = answer;
        retry.asker = answer.newcomer;
        retry.other = member->GetGUID().GetRawValue();
        retry.againUntil = getMSTime() + AGAIN_MS;
        _state->again.push_back(std::move(retry));
        _state->againWaiting.store(true, std::memory_order_release);
    };
    Group* joined = nullptr;
    if (!answer.group)
    {
        Player* other = ObjectAccessor::FindConnectedPlayer(ObjectGuid(answer.other));
        Group* otherGroup = nullptr;
        if (!other || other->GetMap() != newcomer->GetMap() || !FreeToQuest(other, otherGroup))
            return count(&State::dropped);
        if (otherGroup)
            return askAgain(other);
        if (JoinsApart(newcomer, other, nullptr))  // a trip begun while the job ran
            return count(&State::dropped);
        // The asker forms the group and holds the game's leader flag, which decides nothing (WS.23)
        std::vector<Player*> const bots = answer.asker == answer.newcomer ? std::vector<Player*>{newcomer, other}
                                                                          : std::vector<Player*>{other, newcomer};
        std::string const refused = Form(bots);
        if (!refused.empty())
        {
            LOG_DEBUG("playerbots", "Quest group: {} and {} not formed, {}", bots[0]->GetName(), bots[1]->GetName(),
                      refused);
            return count(&State::dropped);
        }
        joined = newcomer->GetGroup();
    }
    else
    {
        Group* group = sGroupMgr->GetGroupByGUID(answer.group);
        Purpose const* purpose = group ? GroupPurposeMgr::Instance().ByGroup(answer.group) : nullptr;
        if (!group || !purpose || purpose->kind != Kind::Questing ||
            !GroupPurposeMgr::Instance().HasLivePurpose(answer.group) || group->isRaidGroup())
            return count(&State::dropped);
        // Grown or changed since the job read it: asked again (a full group answers full then)
        if (GroupPurposeMgr::BotSeats(group) >= MAX_MEMBERS || OnlineRoster(group) != answer.roster)
        {
            Player* member = nullptr;
            for (GroupReference* ref = group->GetFirstMember(); ref && !member; ref = ref->next())
                member =
                    ref->GetSource() && ref->GetSource()->GetMap() == newcomer->GetMap() ? ref->GetSource() : nullptr;
            return askAgain(member);
        }
        // One member at least on the newcomer's map (no `near`: an empty macro of the Windows headers)
        bool close = false;
        for (GroupReference* ref = group->GetFirstMember(); ref && !close; ref = ref->next())
            close = ref->GetSource() && ref->GetSource()->GetMap() == newcomer->GetMap();
        if (!close || JoinsApart(newcomer, nullptr, group) || !group->AddMember(newcomer))
            return count(&State::dropped);
        joined = group;
        uint32 const members = group->GetMembersCount();
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            if (Player* member = ref->GetSource())
                EventLog::Emit(member, EventLog::EventType::QuestGroup, "joined", answer.group,
                               static_cast<int64>(members));
        LOG_INFO("playerbots", "Quest group: {} joined {} ({} members)", newcomer->GetName(), answer.group, members);
    }
    if (!joined)
        return count(&State::dropped);
    WorldLog::Decision(newcomer, WorldLogFormat::DecisionKind::QGroup, "join", TriggerWord(answer.trigger), value,
                       figures, joined->GetGUID().GetCounter());
    // WS.44: each member already in says who came (value the members now, ref the newcomer)
    for (GroupReference* ref = joined->GetFirstMember(); ref; ref = ref->next())
        if (Player* member = ref->GetSource(); member && member != newcomer)
            WorldLog::Decision(member, WorldLogFormat::DecisionKind::QGroup, "joined", TriggerWord(answer.trigger),
                               static_cast<float>(joined->GetMembersCount()), {}, newcomer->GetGUID().GetCounter());
    MarkGroupMoment(joined);
    count(&State::joins);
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
    QuestGroupBoard& board = Instance();
    {
        std::lock_guard<std::mutex> lock(board._state->formMutex);
        handler->PSendSysMessage("QGROUP forming: asks {} jobs {} joins {} declined {} dropped {} pairs {} asking {}",
                                 board._state->asks, board._state->jobs, board._state->joins, board._state->refused,
                                 board._state->dropped, board._state->pairs.Stamped(), board._state->pairs.InFlight());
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
            "QGROUP check: usage check <bot> [members=N] [version=V] [held=yes|no] [shared=yes|no] [loot=free|other] "
            "[stop=N|mine] [gaveway=N]");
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
    // WS13d: the shares the published plan names (recipient<quest@holder) and those waiting for holder and recipient
    // to stand together (recipient<quest@holder:yards apart, -1 when one is not on the other's map)
    std::string shares;
    if (published)
        for (size_t i = 0; i < published->roster.size() && i < published->sharedFrom.size(); ++i)
            for (SharedFrom const& from : published->sharedFrom[i])
                shares += Acore::StringFormat("{}{}<{}@{}", shares.empty() ? "" : ",", NameOfGuid(published->roster[i]),
                                              from.quest, NameOfGuid(from.holder));
    std::string waiting;
    for (State::PendingShare const& share : board._state->pendingShares)
    {
        if (share.group != id)
            continue;
        Player* recipient = ObjectAccessor::FindConnectedPlayer(ObjectGuid(share.recipient));
        Player* holder = ObjectAccessor::FindConnectedPlayer(ObjectGuid(share.holder));
        int32 const yards =
            recipient && holder && recipient->IsInMap(holder) ? static_cast<int32>(recipient->GetDistance(holder)) : -1;
        waiting += Acore::StringFormat("{}{}<{}@{}:{}", waiting.empty() ? "" : ",", NameOfGuid(share.recipient),
                                       share.quest, NameOfGuid(share.holder), yards);
    }
    std::string_view const loot = !group ? "-" : group->GetLootMethod() == FREE_FOR_ALL ? "free" : "other";
    std::string const facts = Acore::StringFormat(
        "group {} members {} inputs {} version {} node {} stops {} jobs {} out {} dropped {} failed {} held {} away {} "
        "waits {} waiting {} left {} stop {} ends {} shares {} due {} loot {}",
        id, members, written, version, node, published && published->route ? published->route->orders.size() : 0,
        entry ? entry->jobs : 0, entry && entry->inFlight ? 1 : 0, entry ? entry->dropped : 0,
        entry ? entry->failed : 0, held.empty() ? "-" : held, entry ? static_cast<uint32>(entry->away) : 0,
        entry ? entry->waits : 0, entry && entry->hold.WaitFromMs() ? 1 : 0, entry ? entry->hold.Left() : 0,
        entry ? entry->hold.Held().node : 0, entry ? entry->stopEnds : 0, shares.empty() ? "-" : shares,
        waiting.empty() ? "-" : waiting, loot);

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
        // WS17c: the group's held stop is node N, or (mine) the one the member's last plan taken begins at. The check
        // reads the board when the runner gets to the row (about 2 s late): a member whose stop ended after its last
        // take (present or away), and that has not taken the next share yet, still holds the stop just over
        else if (key == "stop" && !value.empty())
        {
            uint32 const stop = entry ? entry->hold.Held().node : 0;
            uint32 mine = 0;
            bool between = false;
            if (entry)
                if (auto const it = entry->members.find(self); it != entry->members.end())
                {
                    mine = it->second.heldNode;
                    between = mine && mine == entry->endNode && it->second.heldMs &&
                              entry->endMs - it->second.heldMs < 0x80000000u;  // the end came after its take
                }
            if (value == "mine" ? (!stop || stop != mine) && !between : std::to_string(stop) != value)
                gap(Acore::StringFormat("stop {} (its own {})", stop, mine));
        }
        // WS17c fix round: no plan moved the held stop off the front while a member's own orders still led there
        else if (key == "gaveway")
        {
            uint32 const gave = entry ? entry->gaveWay : 0;
            if (std::to_string(gave) != value)
                gap(Acore::StringFormat("gaveway {} not {}", gave, value));
        }
        else if (key == "loot" && (value == "free" || value == "other"))
        {
            if (loot != value)
                gap(Acore::StringFormat("loot {} not {}", loot, value));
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

// Groups and guilds WS18i (WS.67): `group show [bot] [members=N]`, the bot's group for the watcher: group id and age
// (since the board's first write of a member), leader, each member's level, class, spec, yards from the viewer's bot
// and state, the purpose and its state, the held stop and its kind, the shared quests. The bot is the first word, else
// the selected player, else the watched bot. With members=N it answers with one `FIXTURE check` row only (the
// scenario runner reads that prefix)
bool QuestGroupBoard::HandleShowCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("QuestGroupBoard::HandleShowCommand");
    std::vector<std::string_view> const words = GroupPurposeRules::Words(args ? args : "");
    Player* bot = nullptr;
    size_t first = 0;
    if (!words.empty() && words.front().find('=') == std::string_view::npos)
    {
        std::string const name(words.front());
        bot = ObjectAccessor::FindPlayerByName(name);
        first = 1;
        if (!bot)
        {
            handler->SendErrorMessage("GROUP show: {} is not online", name);
            return false;
        }
    }
    else
    {
        bot = handler->getSelectedPlayer();
        if (!bot)
            bot = BotWatch::WatchedBotOf(handler->GetPlayer());
        if (!bot)
        {
            handler->SendErrorMessage("GROUP show: usage show [bot] [members=N] (or select or watch a bot)");
            return false;
        }
    }

    Group const* group = bot->GetGroup();
    if (!group)
    {
        handler->PSendSysMessage("GROUP show {}: not in a group", bot->GetName());
        return true;
    }
    uint32 const id = group->GetGUID().GetCounter();
    uint32 const now = getMSTime();

    std::string const prefix = Acore::StringFormat("GROUP show {}:", bot->GetName());
    uint32 members = 0;
    std::vector<std::string> roster;
    std::string stopText = "none";
    std::string shares;
    uint32 ageMs = 0;
    {
        QuestGroupBoard& board = Instance();
        std::lock_guard<std::mutex> lock(board._state->mutex);
        auto const found = board._state->groups.find(id);
        State::Entry const* entry = found != board._state->groups.end() ? &found->second : nullptr;
        if (entry)
        {
            for (auto const& [guid, mate] : entry->members)
                if (mate.since && now - mate.since > ageMs)
                    ageMs = now - mate.since;
            if (entry->hold.Held().node)
                stopText = Acore::StringFormat("{} kind {} held {} ms", entry->hold.Held().node,
                                               entry->heldFar ? "far" : "quest",
                                               entry->hold.Held().begunMs ? now - entry->hold.Held().begunMs : 0);
            if (Published const* published = entry->published.get())
                for (size_t i = 0; i < published->roster.size() && i < published->sharedFrom.size(); ++i)
                    for (SharedFrom const& from : published->sharedFrom[i])
                        shares +=
                            Acore::StringFormat("{}{}<{}@{}", shares.empty() ? "" : ",",
                                                NameOfGuid(published->roster[i]), from.quest, NameOfGuid(from.holder));
        }
        for (Group::MemberSlot const& slot : group->GetMemberSlots())
        {
            ++members;
            Player* member = ObjectAccessor::FindConnectedPlayer(slot.guid);
            if (!member)
            {
                roster.push_back(Acore::StringFormat("{} {} offline", prefix, slot.name));
                continue;
            }
            bool const away = entry && entry->members.count(slot.guid.GetRawValue()) &&
                              entry->members.at(slot.guid.GetRawValue()).away;
            char const* state = !member->IsAlive()    ? "dead"
                                : InInterlude(member) ? "errand"
                                : away                ? "away"
                                                      : "questing";
            std::string const yards =
                member->IsInMap(bot) ? std::to_string(static_cast<int32>(member->GetDistance(bot))) : std::string("-");
            roster.push_back(Acore::StringFormat("{} {} level {} class {} spec {} yd {} state {}", prefix, slot.name,
                                                 member->GetLevel(), member->getClass(),
                                                 AiFactory::GetPlayerSpecName(member), yards, state));
        }
    }
    std::string purposeText = "none";
    if (GroupPurposeRules::Purpose const* purpose = GroupPurposeMgr::Instance().ByGroup(id))
        purposeText = Acore::StringFormat("{} state {}", GroupPurposeRules::KindWord(purpose->kind),
                                          GroupPurposeRules::StateWord(purpose->state));
    std::string const age = ageMs ? Acore::StringFormat("{}s", ageMs / 1000) : std::string("-");
    std::string const leader = NameOfGuid(group->GetLeaderGUID().GetRawValue());

    // members=N answers as the board's check does: one verdict row, the facts in it
    uint32 want = 0;
    bool wanted = false;
    for (size_t i = first; i < words.size(); ++i)
    {
        std::string_view const word = words[i];
        if (word.rfind("members=", 0) != 0)
        {
            handler->SendErrorMessage("GROUP show: unknown {}", std::string(word));
            return false;
        }
        wanted = true;
        want = static_cast<uint32>(std::strtoul(std::string(word.substr(8)).c_str(), nullptr, 10));
    }
    std::string const facts =
        Acore::StringFormat("group {} age {} leader {} members {} purpose {} stop {} shares {}", id, age, leader,
                            members, purposeText, stopText, shares.empty() ? "-" : shares);
    if (wanted)
    {
        std::string const reply = want == members
                                      ? Acore::StringFormat("FIXTURE check {}: ok, {}", bot->GetName(), facts)
                                      : Acore::StringFormat("FIXTURE check {}: gap, members {} not {}; {}",
                                                            bot->GetName(), members, want, facts);
        LOG_INFO("playerbots", "{}", reply);
        handler->SendSysMessage(reply);
        return true;
    }
    handler->PSendSysMessage("{} {}", prefix, facts);
    for (std::string const& line : roster)
        handler->SendSysMessage(line);
    return true;
}

bool QuestGroupAssist::LookOwns(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    if (botAI->GetState() != BOT_STATE_NON_COMBAT || bot->IsInCombat() || !bot->GetGroup())
        return false;
    auto const* const quest = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    if (!quest || !quest->order || bot->GetMap()->Instanceable())
        return false;
    std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
    return purpose && GroupPurposeRules::MembersPlayFree(purpose->kind);
}
