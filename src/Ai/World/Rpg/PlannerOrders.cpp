/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "Awareness.h"
#include "BotTravel.h"
#include "ClassQuestRules.h"
#include "CompanyWishes.h"
#include "Creature.h"
#include "DungeonVisits.h"
#include "DungeonWishRules.h"
#include "FailedAttemptRules.h"
#include "FoodActions.h"
#include "FriendMgr.h"
#include "GameObject.h"
#include "GatherRules.h"
#include "GoalInterface.h"
#include "Group.h"
#include "InterludeInputs.h"
#include "Log.h"
#include "NewRpgInternal.h"
#include "NewRpgQuestCamp.h"
#include "NewRpgStatusEnd.h"
#include "NewRpgTriggers.h"
#include "NodeOffers.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerInternal.h"
#include "PlannerPool.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "QuestAway.h"
#include "QuestFieldExec.h"
#include "QuestFields.h"
#include "QuestGroupBoard.h"
#include "QuestLogWalk.h"
#include "QuestOrderWait.h"
#include "RouteService.h"
#include "StarterMgr.h"
#include "TestConstraints.h"
#include "TestProbe.h"
#include "Timer.h"
#include "TravelGraph.h"
#include "UpkeepNeedRules.h"
#include "WorldLog.h"

namespace Planner
{
namespace
{
// The tasks of the errand trip the bot's status holds, asked while that status ends
std::vector<WorldTravel::ErrandTask> TripTasks(PlayerbotAI* botAI)
{
    std::vector<WorldTravel::ErrandTask> tasks;
    if (auto const* errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data))
        for (NewRpgInfo::ErrandStop const& stop : errands->stops)
            tasks.insert(tasks.end(), stop.tasks.begin(), stop.tasks.end());
    return tasks;
}
}  // namespace

void OnStatusEnd(PlayerbotAI* botAI, StatusEnd::Outcome outcome, bool toIdle, char const* note)
{
    Planner::BotState& state = botAI->planner;
    // Planner PN24 (PN.32): a goal ended; an order's own end while the route holds orders asks none
    // (GoalApply::AsksAtStatusEnd), and the idle step asks it if the route gives no order (OwesAsk)
    bool const asks = state.goals ? GoalApply::StatusEndAsks(*state.goals, outcome, toIdle) : toIdle;
    if (asks)
        state.AskPlan(ASK_STATUS_END, Asker::StatusEnd);
    else if (toIdle)
    {
        asksHeld.fetch_add(1, std::memory_order_relaxed);
        CountRow("planner status end held");
    }
    if (state.goals)
    {
        bool const shutIn = ShutInHere(botAI, botAI->GetBot());
        GoalApply::NoteStatusEnd(*state.goals, outcome, toIdle, note, shutIn);
        // The interlude that holds the slot ended: a failure goes to the book (3.19 (6)); an errand that
        // finished reads the gear's wear and whether the favour it went for is still owed (once, only at that end)
        Goals::GoalKind const kind = state.goals->slot.Query().kind;
        // NQL4a: a trip's end changed what the plans before it priced; the held plan and a job still out are not used
        if (toIdle && GoalApply::EndChangesPlans(kind))
            ++state.stateVersion;
        if (kind == Goals::GoalKind::Errand || kind == Goals::GoalKind::BuyBag)
            state.goals->facts.repair = WorldTravel::RepairLevelOf(botAI->GetBot());
        if (kind == Goals::GoalKind::Errand && outcome == StatusEnd::Outcome::Finished)
            state.goals->facts.favourStays = FavourStays(botAI, state.goals->slot.Query().errand);
        GoalApply::NoteInterludeEnd(*state.goals, kind, outcome, ErrandNow(botAI->GetBot()),
                                    GoalApply::SpotFailed(outcome, note, shutIn), TripTasks(botAI));
        LogStrengthEnd(botAI, *state.goals);       // strength SG7: a buy trip's end row
        GoalApply::NoteStrengthEnd(*state.goals);  // strength SG6: a strength goal's end, however it ends
        // WPC29: the session's goal ended by its executor; the next plan, without its mark, goes on with the quests
        if (std::optional<GoalApply::SessionRun> const ended = GoalApply::NoteSessionEnd(*state.goals, toIdle))
        {
            LogSessionEnd(botAI, *ended, GoalApply::SessionEnd::LastStop);
            SituationChanged(botAI, Asker::StatusEnd);
        }
    }
}

namespace
{
// Questing-4 QU36: the quests the order expects a field objective of, each once
std::vector<uint32> FieldQuests(QuestOrder const& order)
{
    std::vector<uint32> quests;
    for (QuestOrderNeed const& need : order.expected)
        if (need.objective != ORDER_HAND_IN && need.objective != ORDER_TAKE)
            quests.push_back(need.quest);
    std::sort(quests.begin(), quests.end());
    quests.erase(std::unique(quests.begin(), quests.end()), quests.end());
    return quests;
}

// The nodes of the quest's open objectives as the route lists them (QuestFields::Needs over its one slot,
// NodeRoute::NodesOfNeed); none while the indexes build. Read at a report, once per set-aside round
std::vector<uint32> ListedNodes(Player* bot, uint32 questId)
{
    std::shared_ptr<QuestIndex const> const index = Quests();
    std::shared_ptr<NodeTargets const> const targets = Nodes();
    if (!index || !targets)
        return {};
    std::vector<QuestSlot> slots;
    FillSlots(bot, slots);
    std::erase_if(slots, [questId](QuestSlot const& slot) { return slot.quest != questId; });
    Group const* const group = bot->GetGroup();
    uint32 const groupSize = group ? group->GetMembersCount() : 1;
    uint8 const team = bot->GetTeamId() == TEAM_HORDE ? 1 : 0;
    std::vector<uint32> listed;
    QuestFields::Pricing pricing{};
    if (!group)
        pricing.party = LoneParty(bot);
    for (QuestFields::Need const& need : QuestFields::Needs(*index, slots, team, pricing, groupSize))
    {
        if (need.objective == QuestFields::HAND_IN || need.objective == QuestFields::TAKE)
            continue;
        std::vector<uint32> const nodes = NodeRoute::NodesOfNeed(*targets, need).nodes;
        listed.insert(listed.end(), nodes.begin(), nodes.end());
    }
    return listed;
}

// Planner-3 PVL1: whether the spawn's creature (object) stands alive (spawned) on the map
// (map-chunks MC16: the map's spawn-id lookups, copied under its lock; in the bot's chunk task they leave out the ones
// beyond its reach)
bool LiveCreature(Map* map, uint32 spawn)
{
    std::vector<Creature*> creatures;
    map->GetCreaturesBySpawnId(spawn, creatures);
    return std::any_of(creatures.begin(), creatures.end(),
                       [](Creature const* creature) { return creature->IsAlive(); });
}

bool SpawnedObject(Map* map, uint32 spawn)
{
    std::vector<GameObject*> objects;
    map->GetGameObjectsBySpawnId(spawn, objects);
    return std::any_of(objects.begin(), objects.end(), [](GameObject const* object) { return object->isSpawned(); });
}

// The sources of the quest's open objectives for this bot. `asTaken`: every objective counts as open, whatever its log
// says (a quest another member holds); none while the index builds
std::vector<QuestFields::NeedSource> OpenSources(Player* bot, uint32 questId, bool asTaken = false)
{
    std::shared_ptr<QuestIndex const> const index = Quests();
    if (!index)
        return {};
    std::vector<QuestSlot> slots;
    if (asTaken)
        slots.emplace_back().quest = questId;
    else
    {
        FillSlots(bot, slots);
        std::erase_if(slots, [questId](QuestSlot const& slot) { return slot.quest != questId; });
    }
    Group const* const group = bot->GetGroup();
    uint32 const groupSize = group ? group->GetMembersCount() : 1;
    uint8 const team = bot->GetTeamId() == TEAM_HORDE ? 1 : 0;
    std::vector<QuestFields::NeedSource> sources;
    QuestFields::Pricing pricing{};
    if (!group)
        pricing.party = LoneParty(bot);
    for (QuestFields::Need const& need : QuestFields::Needs(*index, slots, team, pricing, groupSize))
        if (need.objective != QuestFields::HAND_IN && need.objective != QuestFields::TAKE)
            sources.insert(sources.end(), need.sources.begin(), need.sources.end());
    return sources;
}

// Planner-3 PV6 (PV.2): the soonest return of the spawns of these sources at the nodes; none when no such spawn has a
// respawn time. Read once a look saw the nodes empty
std::optional<QuestAside::Respawn> SpawnsReturn(Player* bot, std::vector<QuestFields::NeedSource> const& sources,
                                                std::vector<uint32> const& nodes)
{
    std::shared_ptr<NodeTargets const> const targets = Nodes();
    if (!targets || sources.empty())
        return std::nullopt;
    time_t const now = GameTime::GetGameTime().count();
    std::optional<QuestAside::Respawn> best;
    for (uint32 const node : nodes)
        for (NodeMember const& member : targets->MembersOf(node))
        {
            if (std::none_of(sources.begin(), sources.end(), [&member](QuestFields::NeedSource const& source)
                             { return NodeKindOf(source.kind) == member.kind && source.entry == member.entry; }))
                continue;
            uint32 const spawn = static_cast<uint32>(member.key);
            bool const isObject = member.kind == NodeTargetKind::Object;
            uint32 full = 0;
            uint32 mapId = 0;
            if (isObject)
            {
                GameObjectData const* const data = sObjectMgr->GetGameObjectData(spawn);
                if (!data || data->spawntimesecs <= 0)
                    continue;
                full = static_cast<uint32>(data->spawntimesecs);
                mapId = data->mapid;
            }
            else
            {
                CreatureData const* const data = sObjectMgr->GetCreatureData(spawn);
                if (!data || !data->spawntimesecs)
                    continue;
                full = data->spawntimesecs;
                mapId = data->mapid;
            }
            time_t at = 0;
            bool alive = false;
            if (mapId == bot->GetMapId())
            {
                Map* const map = bot->GetMap();
                at = isObject ? map->GetGORespawnTime(spawn) : map->GetCreatureRespawnTime(spawn);
                alive = isObject ? SpawnedObject(map, spawn) : LiveCreature(map, spawn);
            }
            std::optional<QuestAside::Respawn> const one = QuestAside::SpawnReturn(alive, at, now, full);
            if (one && (!best || one->pendingMs < best->pendingMs))
                best = one;
        }
    return best;
}

// The same for the quest's open objectives at its listed nodes
std::optional<QuestAside::Respawn> ListedRespawn(Player* bot, uint32 questId, std::vector<uint32> const& listed)
{
    return SpawnsReturn(bot, OpenSources(bot, questId), listed);
}

// Planner PN34 (PN.50): the nodes of the order's field needs a look from where the bot stands covers, nearest first;
// none while the indexes or the graph build. Read at a report, once per emptiness
std::vector<uint32> NodesSeenByLook(Player* bot, QuestOrder const& order)
{
    std::shared_ptr<QuestIndex const> const index = Quests();
    std::shared_ptr<NodeTargets const> const targets = Nodes();
    TravelGraph const& graph = TravelGraph::Instance();
    if (!index || !targets || !graph.IsReady())
        return {};
    std::vector<uint32> const quests = FieldQuests(order);
    std::vector<QuestSlot> slots;
    FillSlots(bot, slots);
    std::erase_if(slots, [&quests](QuestSlot const& slot)
                  { return !std::binary_search(quests.begin(), quests.end(), slot.quest); });
    Group const* const group = bot->GetGroup();
    uint32 const groupSize = group ? group->GetMembersCount() : 1;
    uint8 const team = bot->GetTeamId() == TEAM_HORDE ? 1 : 0;
    QuestFields::Pricing pricing{};
    if (!group)
        pricing.party = LoneParty(bot);
    std::vector<QuestFields::Need> needs = QuestFields::Needs(*index, slots, team, pricing, groupSize);
    std::erase_if(needs,
                  [&order](QuestFields::Need const& need)
                  {
                      return need.objective == QuestFields::HAND_IN || need.objective == QuestFields::TAKE ||
                             std::none_of(order.expected.begin(), order.expected.end(),
                                          [&need](QuestOrderNeed const& one)
                                          { return one.quest == need.quest && one.objective == need.objective; });
                  });
    return NodeRoute::NeedNodesInSight(*targets, graph, needs, bot->GetMapId(), bot->GetPositionX(),
                                       bot->GetPositionY(), QuestFieldExec::REACH_YARDS,
                                       [bot](float x, float y, float z) { return bot->IsWithinLOS(x, y, z); });
}

// What the failed order's memory needs to know now (GoalApply::RememberOrder): a dry node holds until its first spawn
// is back (CN.24), a place not reached as long as travel refuses it, or the way to it that was given up at a creature
// (`wayBlocked`, planner-8 PQ14b)
GoalApply::FailedAt FailedAtOrder(PlayerbotAI* botAI, Player* bot, QuestOrderRun const& run, GoalApply::OrderFail cause,
                                  bool wayBlocked)
{
    QuestOrder const& order = run.order;
    GoalApply::FailedAt at = FailedNow(bot);
    at.wayBlocked = wayBlocked;
    if (cause == GoalApply::OrderFail::Unreached)
        TravelsEnd(botAI, order, at, getMSTimeDiff(run.startedAt, at.nowMs));
    if (cause == GoalApply::OrderFail::Dry && order.node)
        for (uint32 const quest : FieldQuests(order))
            if (std::optional<QuestAside::Respawn> const back = ListedRespawn(bot, quest, {order.node}))
            {
                std::uint64_t const endsMs = at.gameMs + back->pendingMs + QuestAside::RESPAWN_MARGIN_MS;
                at.endsMs = at.endsMs ? std::min(*at.endsMs, endsMs) : endsMs;
            }
    return at;
}

bool IsSetAside(Player* bot, GoalApply::BotGoals const& goals, uint32 quest)
{
    return FailureBook::LiveOf(goals.failures, {FailureBook::SubjectKind::Quest, quest},
                               FailureBook::Cause::GivesNothing, bot->GetLevel(), GameMs()) != nullptr;
}

// A quest set aside goes to the book, with its row: quest_field set_aside, its cause, the listed nodes or the stall
// ends, the quest
void NoteAside(Player* bot, GoalApply::BotGoals& goals, std::optional<QuestAside::Aside> const& aside)
{
    if (!aside)
        return;
    GoalApply::NoteQuestFailure(goals, aside->quest, FailureBook::Cause::GivesNothing, bot->GetLevel(), GameMs());
    if (WorldLog::Active())
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "set_aside",
                           QuestAside::CauseName(aside->cause), static_cast<float>(aside->count), {}, aside->quest);
}

// Planner-3 PV3 (PV.1): how the route's running order's end at the bot's spot is answered (GoalApply::SpotEnd), read
// before its node's memory: a refused start leaves the node alone. A walk given up at a creature (at.wayBlocked,
// planner-8 PQ14b) leaves its place, also where the search after it found the spot shut in
struct SpotAnswer
{
    GoalApply::SpotEnd end{GoalApply::SpotEnd::Counted};
    bool remember{true};
    bool healsFirst{false};  // CN24h
};

SpotAnswer AnswerSpot(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, QuestOrder const& order,
                      GoalApply::OrderFail cause, GoalApply::FailedAt const& failed, bool judged)
{
    bool const refused = cause == GoalApply::OrderFail::Unreached && !failed.wayBlocked && StartRefusedHere(botAI, bot);
    bool const shutIn = refused && ShutInHere(botAI, bot);
    GoalApply::BotSpot const at = SpotOf(bot);
    uint64 const gameMs = GameMs();
    bool const sameCamp = GoalApply::SameCamp(goals.spotEnds, order.node, at, failed.log, gameMs);
    GoalApply::SpotEnd const end =
        GoalApply::SpotEndOf(goals, cause, refused, order.node, at, failed.log, gameMs, shutIn);
    return {end, GoalApply::RemembersNode(end, judged), GoalApply::HealsFirst(cause, sameCamp, bot->GetHealthPct())};
}

// Planner-3 PV3: after the node's memory: the end of an order that ran goes to the count of ends in place (CN.69,
// EndInPlace), a refused start and a same danger end the route's run with its key free, and the same danger asks a
// plan. A hurt bot at the same camp again heals first, whether the run goes on or not
void EndAtSpot(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, QuestOrder const& order,
               SpotAnswer const& spot, uint64 log)
{
    if (spot.healsFirst)
        RestToFullAction::HealFirst(botAI, bot);
    if (GoalApply::CountsInPlace(spot.end))
    {
        if (GoalApply::EndInPlace(goals, order, NodesNow(bot, goals), SpotOf(bot), log, GameMs(), bot->GetLevel()))
            NoteStalled(bot, goals);  // the route goal's row
        return;
    }
    if (!GoalApply::EndsRunHere(spot.end))
        return;
    GoalApply::EndRunHere(goals);
    if (spot.end == GoalApply::SpotEnd::SameDanger)
        botAI->planner.AskPlan(ASK_SITUATION, Asker::OrderEnd);
}
}  // namespace

std::vector<QuestFieldExec::PlaceNode> StopPlace(Player* bot, QuestOrderRun const& run)
{
    // A node of the place is one the group could reach within the stop; a farther one is the planner's to choose
    constexpr float PLACE_YARDS = 200.0f;
    std::vector<QuestFieldExec::PlaceNode> place;
    TravelGraph const& graph = TravelGraph::Instance();
    if (!graph.IsReady())
        return place;
    for (uint32 const quest : FieldQuests(run.order))
    {
        std::vector<uint32> listed = ListedNodes(bot, quest);
        std::sort(listed.begin(), listed.end());
        listed.erase(std::unique(listed.begin(), listed.end()), listed.end());
        for (uint32 const id : listed)
        {
            uint32 const index = graph.IndexOfId(id);
            if (index == TravelGraph::NO_NODE)
                continue;
            TravelGraphNode const& at = graph.GetNode(index);
            if (at.mapId == bot->GetMapId() && std::hypot(at.x - run.order.x, at.y - run.order.y) <= PLACE_YARDS)
                place.push_back({id, at.x, at.y, at.z, true, quest});
        }
    }
    return place;
}

std::vector<QuestFieldExec::EmptyNote> EmptyInLook(Player* bot, QuestOrderRun const& run,
                                                   std::vector<QuestFieldExec::PlaceNode> const& open)
{
    constexpr std::uint64_t MAX_NOTE_MS = 60 * 60 * 1000;  // a note outlives no stop (getMSTime's clock wraps)
    std::vector<QuestFieldExec::PlaceNode> const seen =
        QuestFieldExec::EmptiedByLook(open, bot->GetPositionX(), bot->GetPositionY(), QuestFieldExec::REACH_YARDS);
    std::vector<std::pair<uint32, std::vector<QuestFields::NeedSource>>> known;  // by quest
    auto const sourcesOf = [bot, &known](uint32 quest) -> std::vector<QuestFields::NeedSource> const&
    {
        for (auto const& [held, sources] : known)
            if (held == quest)
                return sources;
        std::vector<QuestFields::NeedSource> sources = OpenSources(bot, quest);
        if (sources.empty())
            sources = OpenSources(bot, quest, true);
        return known.emplace_back(quest, std::move(sources)).second;
    };
    std::vector<QuestFieldExec::EmptyNote> notes;
    uint32 const now = getMSTime();
    for (std::size_t first = 0; first < seen.size();)
    {
        uint32 const node = seen[first].node;
        std::optional<std::uint64_t> backMs;
        for (; first < seen.size() && seen[first].node == node; ++first)
        {
            if (!seen[first].quest)
                continue;
            std::optional<QuestAside::Respawn> const back = SpawnsReturn(bot, sourcesOf(seen[first].quest), {node});
            if (back && (!backMs || back->pendingMs < *backMs))
                backMs = back->pendingMs;
        }
        std::uint64_t const noteMs =
            backMs ? *backMs + QuestAside::RESPAWN_MARGIN_MS : QuestFieldExec::QuickMs(run, QuestFieldExec::LOOK_MS);
        notes.push_back({node, now + static_cast<uint32>(std::min(noteMs, MAX_NOTE_MS))});
    }
    return notes;
}

void RememberEmpty(PlayerbotAI* botAI, QuestOrder const& order, uint32 at,
                   std::vector<QuestFieldExec::EmptyNote> const& seen)
{
    if (!botAI || seen.empty() || !botAI->planner.goals || !GoalApply::IsRouteOrder(*botAI->planner.goals, order))
        return;
    std::vector<uint32> nodes;
    for (QuestFieldExec::EmptyNote const& note : seen)
        nodes.push_back(note.node);
    // The spot's own node is not among them when its note still runs
    uint32 const held = std::find(nodes.begin(), nodes.end(), at) != nodes.end() ? at : 0;
    GoalApply::NoteSeenEmpty(*botAI->planner.goals, held, nodes, getMSTime());
}

namespace
{
// Awareness-8 BA12 (BA.3): the end of a route's order with field work counts for the creatures that shut its ways: the
// third in a row by the same creature writes its mark, and one more while the mark holds closes the order's node
void NoteCreatures(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, QuestOrderRun const& run,
                   GoalApply::CreatureSays says, GoalApply::FailedAt const& at)
{
    if (says == GoalApply::CreatureSays::Nothing)
        return;
    std::vector<uint32> const quests = FieldQuests(run.order);
    std::span<uint32 const> const creatures =
        says == GoalApply::CreatureSays::ShutBy ? std::span<uint32 const>(run.shutBy) : std::span<uint32 const>();
    std::vector<GoalApply::Marked> const marked = GoalApply::NoteShutBy(goals, quests, run.order.node, creatures, at);
    if (marked.empty())
        return;
    SettleFailures(bot, goals);
    LogCreatureMarks(bot, goals, "shut", marked);
    ++botAI->planner.stateVersion;  // a job out from before would list the nodes the mark closes
}

// Questing classic QC8 (QC.4): the order ended because targets of these quests were shut: a lone bot leaves them until
// it has a group or is two levels higher, with a row for each that it did not leave yet
void NoteCompany(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, std::vector<uint32> quests,
                 QuestOrderEnd end)
{
    std::erase_if(quests, [bot](uint32 quest) { return bot->GetQuestStatus(quest) != QUEST_STATUS_INCOMPLETE; });
    std::vector<uint32> const marked = GoalApply::NoteWantsCompany(goals, quests, bot->GetLevel(), GameMs());
    if (marked.empty())
        return;
    ++botAI->planner.stateVersion;  // a job out from before would list their needs
    if (!WorldLog::Active())
        return;
    for (uint32 const quest : marked)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "wants_company", QuestOrderEndName(end),
                           bot->GetGroup() ? static_cast<float>(bot->GetGroup()->GetMembersCount()) : 1.0f, {}, quest);
}
}  // namespace

void NoteKilledBy(PlayerbotAI* botAI, uint32 creature)
{
    Player* const bot = botAI->GetBot();
    if (!botAI->planner.goals || !bot)
        return;
    GoalApply::BotGoals& goals = *botAI->planner.goals;
    if (!goals.route.running || !GoalApply::RunsRoute(goals.slot.Query()))
        return;
    std::vector<uint32> const quests = FieldQuests(*goals.route.running);
    if (quests.empty())
        return;
    SettleFailures(bot, goals);
    std::vector<GoalApply::Marked> const marked =
        GoalApply::NoteKilledBy(goals, quests, goals.route.running->node, creature, FailedNow(bot));
    SettleFailures(bot, goals);
    if (marked.empty())
        return;
    LogCreatureMarks(bot, goals, "killed", marked);
    SituationChanged(botAI, Asker::NodeMemory);  // the order still runs: the next plan takes the bot elsewhere
}

void OnOrderEnd(PlayerbotAI* botAI, QuestOrderRun const& run, QuestOrderEnd end)
{
    QuestOrder const& order = run.order;
    bool const reached = run.arrivedAt != 0;
    bool const wayBlocked = end == QuestOrderEnd::Danger && run.wayBlocked;
    Planner::BotState& state = botAI->planner;
    Player* const bot = botAI->GetBot();
    if (!state.goals || !bot)
        return;
    GoalApply::BotGoals& goals = *state.goals;
    // Groups and guilds WS17f (WS.49): a member whose order ended left its stop: its busy mark on the spot lapses
    if (bot->GetGroup())
        QuestGroupBoard::Instance().NoteSpotRelease(bot->GetGUID().GetRawValue());
    bool const route = GoalApply::IsRouteOrder(goals, order);
    GoalApply::OrderFail const cause = GoalApply::FailOfEnd(end, reached, wayBlocked);
    GoalApply::FailedAt const at = route ? FailedAtOrder(botAI, bot, run, cause, wayBlocked) : FailedNow(bot);
    SpotAnswer const spot = route ? AnswerSpot(botAI, bot, goals, order, cause, at, run.judged) : SpotAnswer{};
    SettleFailures(bot, goals);
    if (GoalApply::EndRouteOrder(goals, order, end, at, reached, spot.remember))
        NoteStalled(bot, goals);  // the remembered node's row
    // Awareness-7 AZ13 (AZ.6): what the end says of the creatures that shut the order's ways
    if (route)
        NoteCreatures(botAI, bot, goals, run, GoalApply::CreatureSaysOf(end, wayBlocked, !run.shutBy.empty()), at);
    if (route && GoalApply::EndsShut(end, wayBlocked))
        NoteCompany(botAI, bot, goals, QuestFieldExec::ShutQuests(run), end);
    SettleFailures(bot, goals);
    // Groups and guilds WS17c (WS.48): a questing member's route order that ended without success (dry, time, danger,
    // unreached, a stall) at its group's held stop ends that stop (`failed`). A help order (no own need of the bot's
    // there) ends by its stay or its quiet, never done: its end is no failure of the stop, whose work is the members'
    // own (`done` once none is left)
    if (route && (state.purposeBits & STATE_PURPOSE_KIND_BIT) && !QuestFieldExec::HelpOnly(order) &&
        (end == QuestOrderEnd::Time || end == QuestOrderEnd::Dry || end == QuestOrderEnd::Danger ||
         end == QuestOrderEnd::Stall))
    {
        if (uint32 const vendor = GoalApply::WaitingShareFailed(order, GoalApply::FailOfEnd(end, reached)))
            QuestGroupBoard::Instance().NoteServiceFailed(bot->GetGUID().GetRawValue(), vendor);
        else
            QuestGroupBoard::Instance().NoteOrderFailed(bot->GetGUID().GetRawValue(), order.node);
    }
    if (route)
        EndAtSpot(botAI, bot, goals, order, spot, at.log);
    // Questing-4 QU36: a field quest the stall net ended ASIDE_STALLS orders of in one round is set aside
    if (route && end == QuestOrderEnd::Stall)
    {
        for (uint32 const quest : FieldQuests(order))
            if (!IsSetAside(bot, goals, quest))
                NoteAside(
                    bot, goals,
                    QuestAside::NoteStallEnd(goals.questRounds, quest, NewRpgInternal::QuestProgress(bot, quest)));
        SettleFailures(bot, goals);
    }
}

void OnServiceEnd(PlayerbotAI* botAI, StatusEnd::Outcome outcome)
{
    Planner::BotState& state = botAI->planner;
    Player* const bot = botAI->GetBot();
    if (!state.goals || !bot)
        return;
    GoalApply::BotGoals& goals = *state.goals;
    std::optional<QuestOrder> const& running = goals.route.running;
    // An errand trip under another goal (a sick bot's own errand) is not the route's service stop
    if (!GoalApply::RunsRoute(goals.slot.Query()) || !running || running->stop != QuestStopKind::Service ||
        (!running->services && !running->townAsked))
        return;
    QuestOrder const order = *running;
    if (outcome == StatusEnd::Outcome::Finished)
        EndService(botAI, bot, goals, order, true, TripTasks(botAI));
    else if (GoalApply::FailsOrder(outcome))
        EndService(botAI, bot, goals, order, false, TripTasks(botAI));
    else
        GoalApply::NoteOrderLeft(goals, order, outcome, SpotOf(bot));  // a take-over: the trip is given again
}

void OnOrderFailed(PlayerbotAI* botAI, QuestOrderRun const& run, StatusEnd::Outcome outcome, char const* note)
{
    QuestOrder const& order = run.order;
    bool const wayBlocked = outcome == StatusEnd::Outcome::Danger && GoalApply::SaysWayBlocked(note);
    Planner::BotState& state = botAI->planner;
    Player* const bot = botAI->GetBot();
    if (!state.goals || !bot)
        return;
    GoalApply::BotGoals& goals = *state.goals;
    GoalApply::NoteOrderLeft(goals, order, outcome, SpotOf(bot));  // a take-over: where the bot left its order
    if (bot->GetGroup())
        QuestGroupBoard::Instance().NoteSpotRelease(bot->GetGUID().GetRawValue());  // WS17f: as OnOrderEnd
    if (!GoalApply::FailsOrder(outcome))
        return;
    bool const route = GoalApply::IsRouteOrder(goals, order);
    GoalApply::OrderFail const cause = GoalApply::FailOfOutcome(outcome, wayBlocked);
    GoalApply::FailedAt const at = route ? FailedAtOrder(botAI, bot, run, cause, wayBlocked) : FailedNow(bot);
    SpotAnswer const spot = route ? AnswerSpot(botAI, bot, goals, order, cause, at, run.judged) : SpotAnswer{};
    SettleFailures(bot, goals);
    if (GoalApply::FailRouteOrder(goals, order, outcome, note, at, spot.remember))
        NoteStalled(bot, goals);  // the remembered node's row
    // Awareness-7 AZ13 (AZ.6): what the end says of the creatures that shut the order's ways
    if (route)
        NoteCreatures(botAI, bot, goals, run, GoalApply::CreatureSaysOf(outcome, wayBlocked, !run.shutBy.empty()), at);
    if (route && wayBlocked)
        NoteCompany(botAI, bot, goals, QuestFieldExec::PlaceQuests(order), QuestOrderEnd::Danger);
    SettleFailures(bot, goals);
    // WS17c: as an order's own failed end; a help order's fails no stop (OnOrderEnd)
    if (route && (state.purposeBits & STATE_PURPOSE_KIND_BIT) && !QuestFieldExec::HelpOnly(order))
    {
        if (uint32 const vendor = GoalApply::WaitingShareFailed(order, GoalApply::FailOfOutcome(outcome)))
            QuestGroupBoard::Instance().NoteServiceFailed(bot->GetGUID().GetRawValue(), vendor);
        else
            QuestGroupBoard::Instance().NoteOrderFailed(bot->GetGUID().GetRawValue(), order.node);
    }
    if (route)
        EndAtSpot(botAI, bot, goals, order, spot, at.log);
}

namespace
{
// A test's memory (RememberNode): the order's own end that remembers each cause (GoalApply::FailOfEnd)
struct RememberEnd
{
    std::string_view cause;
    QuestOrderEnd end;
    bool reached;
};
constexpr std::array<RememberEnd, 3> REMEMBER_ENDS{{{"dry", QuestOrderEnd::Dry, true},
                                                    {"danger", QuestOrderEnd::Danger, true},
                                                    {"unreached", QuestOrderEnd::Time, false}}};

constexpr std::string_view REMEMBER_EMPTY = "empty";  // questing-3 QT30: seen empty now, which no order's end says

RememberEnd const* RememberEndOf(std::string_view cause)
{
    auto const found = std::find_if(REMEMBER_ENDS.begin(), REMEMBER_ENDS.end(),
                                    [&](RememberEnd const& row) { return row.cause == cause; });
    return found == REMEMBER_ENDS.end() ? nullptr : &*found;
}
}  // namespace

void NoteDangerJudged(PlayerbotAI* botAI, QuestOrder const& order, DangerNode const& left, std::uint32_t own)
{
    Planner::BotState& state = botAI->planner;
    Player* const bot = botAI->GetBot();
    if (!state.goals || !bot || left.node != order.node)
        return;
    SettleFailures(bot, *state.goals);
    if (!GoalApply::NoteDanger(*state.goals, order, left, FailedNow(bot)))
        return;
    SettleFailures(bot, *state.goals);
    // WS20e2: LogDanger's row with the unhurt side's strength beside the fight's (`own`, ordinary creatures)
    constexpr float PER_CREATURE = 1000.0f;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "danger_mark", QuestOrderWordName(order.word),
                       static_cast<float>(left.node),
                       {{"strength", static_cast<float>(left.strength) / PER_CREATURE},
                        {"level", static_cast<float>(left.level)},
                        {"own", static_cast<float>(own) / PER_CREATURE}});
    ++state.stateVersion;  // a job out from before the entry would list the node for the bot alone
}

std::optional<DangerNode> DangerNow(PlayerbotAI* botAI, std::uint32_t node)
{
    if (!botAI->planner.goals || !botAI->GetBot())
        return std::nullopt;
    FailureBook::Entry const* const entry =
        FailureBook::JudgedAt(botAI->planner.goals->failures, node, botAI->GetBot()->GetLevel(), GameMs());
    return entry ? std::optional(GoalApply::DangerOf(*entry)) : std::nullopt;
}

bool NoteCreditAt(PlayerbotAI* botAI, std::uint32_t node, DangerNode const& taken)
{
    Planner::BotState& state = botAI->planner;
    Player* const bot = botAI->GetBot();
    if (!state.goals || !bot || !node)
        return false;
    GoalApply::BotGoals& goals = *state.goals;
    auto const holds = [&goals, bot, node]
    { return FailureBook::JudgedAt(goals.failures, node, bot->GetLevel(), GameMs()) != nullptr; };
    bool const before = holds();
    // Asked only for a mark that holds and does not name the node
    auto const holdsCreature = [node](uint32 creature)
    {
        std::shared_ptr<NodeTargets const> const targets = Nodes();
        return targets && NodeRoute::HoldsCreature(*targets, node, std::span<uint32 const>(&creature, 1));
    };
    GoalApply::NoteNodeSuccess(goals, node, taken, bot->GetLevel(), GameMs(), holdsCreature);
    SettleFailures(bot, goals);
    if (holds())
        return false;
    if (before)
        ++state.stateVersion;  // a plan out from before it would leave the node out
    return true;
}

void NoteLiving(PlayerbotAI* botAI, QuestOrderRun const& run, std::vector<QuestFieldExec::Candidate> const& seen)
{
    Planner::BotState& state = botAI->planner;
    Player* const bot = botAI->GetBot();
    if (!state.goals || !bot)
        return;
    FailureBook::Book& book = state.goals->failures;
    if (book.entries.empty() && state.goals->questRounds.empty())
        return;
    for (std::size_t need = 0; need < run.open.size(); ++need)
    {
        uint32 const quest = run.open[need].quest;
        if (std::none_of(seen.begin(), seen.end(),
                         [need](QuestFieldExec::Candidate const& one) { return one.need == need; }))
            continue;
        QuestAside::NoteAlive(state.goals->questRounds, quest, GameMs());
        FailureBook::Subject const subject{FailureBook::SubjectKind::Quest, quest};
        if (FailureBook::LiveOf(book, subject, FailureBook::Cause::TargetsDead, bot->GetLevel(), GameMs()))
        {
            FailureBook::SeenAlive(book, subject, GameMs());
            ++state.stateVersion;
        }
    }
    std::shared_ptr<NodeTargets const> targets;
    for (std::size_t i = 0; i < book.entries.size(); ++i)
    {
        FailureBook::Entry const& entry = book.entries[i];
        if (entry.cause != FailureBook::Cause::Dry ||
            FailureBook::PhaseOf(entry, bot->GetLevel(), GameMs()) != FailureBook::Phase::Live)
            continue;
        if (!targets && !(targets = Nodes()))
            return;
        std::span<NodeMember const> const members = targets->MembersOf(static_cast<uint32>(entry.subject.id));
        if (std::any_of(members.begin(), members.end(),
                        [&seen](NodeMember const& member)
                        {
                            return std::any_of(seen.begin(), seen.end(),
                                               [&member](QuestFieldExec::Candidate const& one)
                                               {
                                                   bool const object = one.kind == FieldKind::Object;
                                                   return one.spawn && one.spawn == member.key &&
                                                          object == (member.kind == NodeTargetKind::Object);
                                               });
                        }))
        {
            FailureBook::SeenAlive(book, FailureBook::Subject(entry.subject), GameMs());
            ++state.stateVersion;  // a plan out from before it would leave the node out
        }
    }
}

void NoteGiverSkipped(PlayerbotAI* botAI, ObjectGuid const& giver)
{
    Player* const bot = botAI->GetBot();
    if (!bot)
        return;
    GoalApply::BotGoals& goals = GoalsOf(botAI, bot);
    // The row names a skip of the held trip's own goal (pathing-3 PD.3: only the trip's end judges that giver)
    HeldTrip const* const trip = botAI->GetTravel().Trip();
    WorldObject const* const object = ObjectAccessor::GetWorldObject(*bot, giver);
    float const yards = trip && object ? object->GetExactDist(trip->dest) : -1.0f;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, "giver_skip",
                       yards >= 0.0f && yards <= INTERACTION_DISTANCE ? "goal" : "passed", yards);
    FailureBook::Failure failure;
    failure.subject = {FailureBook::SubjectKind::Giver, giver.GetRawValue()};
    failure.cause = FailureBook::Cause::GiverSkipped;
    failure.level = bot->GetLevel();
    failure.writtenMs = getMSTime();
    SettleFailures(bot, goals);
    GoalApply::NoteFailure(goals, failure, GameMs());
}

bool GiverRefused(PlayerbotAI* botAI, ObjectGuid const& giver)
{
    Player* const bot = botAI->GetBot();
    if (!botAI->planner.goals || !bot)
        return false;
    return FailureBook::RefusedBy(botAI->planner.goals->failures,
                                  {FailureBook::SubjectKind::Giver, giver.GetRawValue()},
                                  {bot->GetLevel(), FailureBook::Question::Work, false, {}}, GameMs()) != nullptr;
}

std::uint32_t GiverDueMs(PlayerbotAI* botAI)
{
    std::uint32_t due = QuestFieldExec::NOT_DUE;
    if (!botAI->planner.goals)
        return due;
    std::uint64_t const nowMs = GameMs();
    for (FailureBook::Entry const& entry : botAI->planner.goals->failures.entries)
        if (entry.subject.kind == FailureBook::SubjectKind::Giver)
            due = std::min(due, QuestFieldExec::GiverLeftMs(entry.untilMs, nowMs));
    return due;
}

void NoteGiverDone(PlayerbotAI* botAI, ObjectGuid const& giver)
{
    Player* const bot = botAI->GetBot();
    if (!botAI->planner.goals || !bot)
        return;
    FailureBook::Book& book = botAI->planner.goals->failures;
    FailureBook::Success(book, {FailureBook::SubjectKind::Giver, giver.GetRawValue()});
    // It stands there: the count of the times it was gone ends too
    std::uint64_t spawn = 0;
    if (Creature const* const creature = ObjectAccessor::GetCreature(*bot, giver))
        spawn = QuestAway::GiverId(false, creature->GetSpawnId());
    else if (GameObject const* const object = ObjectAccessor::GetGameObject(*bot, giver))
        spawn = QuestAway::GiverId(true, object->GetSpawnId());
    if (spawn)
        FailureBook::Success(book, {FailureBook::SubjectKind::Giver, spawn});
}

bool EndGiverSkips(PlayerbotAI* botAI, std::function<bool(ObjectGuid const&)> const& match)
{
    if (!botAI->planner.goals)
        return false;
    return FailureBook::OrderedToWhere(
               botAI->planner.goals->failures, [&match](std::uint64_t giver) { return match(ObjectGuid(giver)); },
               GameMs()) > 0;
}

void NoteGatherDanger(PlayerbotAI* botAI, std::uint32_t zone)
{
    Player* const bot = botAI->GetBot();
    if (!bot)
        return;
    GoalApply::BotGoals& goals = GoalsOf(botAI, bot);
    FailureBook::Failure failure;
    failure.subject = {FailureBook::SubjectKind::Zone, zone};
    failure.cause = FailureBook::Cause::GatherDanger;
    failure.level = bot->GetLevel();
    failure.writtenMs = getMSTime();
    SettleFailures(bot, goals);
    GoalApply::NoteFailure(goals, failure, GameMs());
}

std::vector<std::uint32_t> DangerZones(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    if (!botAI->planner.goals || !bot)
        return {};
    return FailureBook::ZonesRefused(botAI->planner.goals->failures, bot->GetLevel(), GameMs());
}

bool NoteEnderLook(PlayerbotAI* botAI, std::uint32_t quest, std::optional<std::uint64_t> holdMs, std::uint32_t& strikes)
{
    Player* const bot = botAI->GetBot();
    if (!botAI->planner.goals || !bot)
        return false;
    GoalApply::BotGoals& goals = *botAI->planner.goals;
    SettleFailures(bot, goals);
    QuestAway::Judged const judged = QuestAway::Judge(goals, quest, bot->GetLevel(), GameMs(), holdMs);
    SettleFailures(bot, goals);
    strikes = judged.strikes;
    return judged.verdict == QuestAway::Verdict::Away;
}

bool NoteGiverLook(PlayerbotAI* botAI, std::uint64_t giver, std::vector<std::uint32_t> const& quests,
                   std::optional<std::uint64_t> holdMs, std::uint32_t& strikes)
{
    Player* const bot = botAI->GetBot();
    if (!botAI->planner.goals || !bot)
        return false;
    GoalApply::BotGoals& goals = *botAI->planner.goals;
    SettleFailures(bot, goals);
    QuestAway::Judged const judged = QuestAway::JudgeGiver(goals, giver, quests, bot->GetLevel(), GameMs(), holdMs);
    SettleFailures(bot, goals);
    strikes = judged.strikes;
    return judged.verdict == QuestAway::Verdict::Away;
}

std::vector<std::uint32_t> HeldQuests(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    return botAI->planner.goals && bot ? QuestsNow(bot, *botAI->planner.goals).held : std::vector<std::uint32_t>{};
}

void ForgetFailures(PlayerbotAI* botAI)
{
    botAI->GetTravel().ResetFailures(StatusEnd::ResetEffect::Fresh);
    if (botAI->planner.goals)
        botAI->planner.goals->failures = {};
    ++botAI->planner.stateVersion;
    botAI->planner.AskPlan(ASK_OTHER, Asker::NodeMemory);
}

bool IsRememberCause(std::string_view cause) { return cause == REMEMBER_EMPTY || RememberEndOf(cause) != nullptr; }

bool RememberNode(PlayerbotAI* botAI, std::uint32_t node, std::string_view cause)
{
    RememberEnd const* const row = RememberEndOf(cause);
    Player* const bot = botAI->GetBot();
    if (!IsRememberCause(cause) || !node || !bot)
        return false;
    GoalApply::BotGoals& goals = GoalsOf(botAI, bot);
    QuestOrder order;
    order.node = node;
    if (!row)
        GoalApply::NoteEmpty(goals, node, getMSTime());
    else if (GoalApply::RememberOrder(goals, order, GoalApply::FailOfEnd(row->end, row->reached),
                                      StatusEnd::Outcome::TimedOut, QuestOrderEndName(row->end), FailedNow(bot)))
        NoteStalled(bot, goals);
    SettleFailures(bot, goals);
    ++botAI->planner.stateVersion;
    botAI->planner.AskPlan(ASK_OTHER, Asker::NodeMemory);
    return true;
}

bool PlannerFree(PlayerbotAI* botAI)
{
    return GoalApply::PlannerFree(!TestConstraints::GateOf(botAI->testConstraints).planner, botAI->planner.goals.get());
}

bool Owns(PlayerbotAI* botAI) { return GoalApply::Owns(botAI->KeepsPossessions(), PlannerFree(botAI)); }

PlanPlaces PlacesWithin(PlayerbotAI* botAI, std::vector<WorldTravel::SightPoint> const& areas)
{
    PlanPlaces found;
    GoalApply::BotGoals const* const goals = botAI->planner.goals.get();
    if (!Owns(botAI) || !goals || !goals->plan || !goals->plan->ranked.ok)
        return found;
    auto const count = [&](uint32 mapId, float x, float y, float z)
    {
        if (!mapId && x == 0.0f && y == 0.0f)
            return;
        ++found.places;
        found.within += FailedAttempts::InAnyArea(areas, {mapId, x, y, z}) ? 1 : 0;
    };
    std::vector<QuestOrder> const& orders = goals->plan->route.orders;
    for (std::size_t i = goals->route.next; i < orders.size(); ++i)
        count(orders[i].mapId, orders[i].x, orders[i].y, orders[i].z);
    for (Goals::Option const& option : goals->plan->ranked.options)
        if (option.kind != Goals::GoalKind::SickWait)
            count(option.place.map, option.place.x, option.place.y, option.place.z);
    return found;
}

bool HasElsewhere(PlayerbotAI* botAI, WorldTravel::SightPoint const& place)
{
    PlanPlaces const found = PlacesWithin(botAI, {place});
    return found.places > found.within;
}

void QuestTurnedReady(PlayerbotAI* botAI)
{
    Planner::BotState& state = botAI->planner;
    ++state.stateVersion;  // a job out from before the completion would answer the log without it
    state.AskPlan(ASK_OTHER, Asker::QuestReady);
}

bool NodeSeenEmpty(PlayerbotAI* botAI, QuestOrderRun& run)
{
    QuestOrder const& order = run.order;
    Planner::BotState& state = botAI->planner;
    if (!state.goals || !GoalApply::IsRouteOrder(*state.goals, order))
        return false;
    // PN34: the order's other need nodes in sight are empty as of now too (NoteSeenEmpty)
    Player* const looking = botAI->GetBot();
    std::vector<uint32> const inSight = looking ? NodesSeenByLook(looking, order) : std::vector<uint32>{};
    GoalApply::NoteSeenEmpty(*state.goals, order.node, inSight, getMSTime());
    // Questing-4 QU36, planner-3 PV6: a field quest whose every listed node the bot saw empty in one round waits for
    // its target's respawn, is held to a farther one, or after two respawn times is set aside
    if (Player* const bot = botAI->GetBot())
    {
        GoalApply::BotGoals& goals = *state.goals;
        SettleFailures(bot, goals);
        for (uint32 const quest : FieldQuests(order))
        {
            if (IsSetAside(bot, goals, quest))
                continue;
            QuestAside::EmptyAnswer answer;
            NoteAside(bot, goals,
                      QuestAside::NoteEmptyNode(
                          goals.questRounds, quest, order.node, [bot, quest]() { return ListedNodes(bot, quest); },
                          [bot, quest](std::vector<uint32> const& listed) { return ListedRespawn(bot, quest, listed); },
                          QuestFieldExec::QuickMs(run, QuestFieldExec::MinutesMs(Route::STAY_MINUTES)), GameMs(),
                          NewRpgInternal::QuestProgress(bot, quest), answer));
            if (answer.holdMs)
                GoalApply::NoteQuestFailure(goals, quest, FailureBook::Cause::TargetsDead, bot->GetLevel(), GameMs(),
                                            GameMs() + answer.holdMs);
            if (answer.waitMs)
            {
                uint32 const wait = static_cast<uint32>(answer.waitMs);
                run.respawnMs = run.respawnMs ? std::min(run.respawnMs, wait) : wait;
            }
            if (WorldLog::Active() && (answer.waitMs || answer.holdMs))
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField,
                                   answer.waitMs ? "spawn_wait" : "spawn_hold", "field",
                                   static_cast<float>(answer.waitMs + answer.holdMs) / IN_MILLISECONDS, {}, quest);
        }
        SettleFailures(bot, goals);
    }
    ++state.stateVersion;  // a job out from before the look would price the node as full
    state.AskPlan(ASK_OTHER, Asker::NodeEmpty);
    state.emptied = true;
    return true;
}

void NoteProgress(PlayerbotAI* botAI) { RestartStall(botAI->planner.stallNet); }

void SituationChanged(PlayerbotAI* botAI, Asker who)
{
    Planner::BotState& state = botAI->planner;
    ++state.stateVersion;  // a job out from before the change would answer the old situation and spend the flag
    state.AskPlan(ASK_SITUATION, who);
    if (state.goals)
        state.goals->situationChanged = true;
}

void StrengthCheckpoint(PlayerbotAI* botAI)
{
    GoalsOf(botAI, botAI->GetBot()).strengthDue = true;
    SituationChanged(botAI, Asker::Strength);
}

bool EarnRuns(PlayerbotAI* botAI) { return RunningEarn(botAI) != nullptr; }

void SessionCheckpoint(PlayerbotAI* botAI)
{
    GoalsOf(botAI, botAI->GetBot()).sessionDue = true;
    SituationChanged(botAI, Asker::Session);
}

char const* SessionEnded(PlayerbotAI* botAI)
{
    GoalApply::BotGoals* goals = botAI->planner.goals.get();
    if (!goals || !goals->sessionRun)
        return nullptr;
    GoalApply::SessionRun const& run = *goals->sessionRun;
    GoalApply::Active const& current = goals->slot.Query();
    if (!current.Is() || current.kind != run.goal.kind || current.target != run.goal.target)
        return nullptr;
    GoalApply::SessionEnd const end =
        GoalApply::SessionEndOf(run, SessionMinutes(run), botAI->GetBot()->GetSkillValue(run.skill));
    if (end == GoalApply::SessionEnd::Running)
        return nullptr;
    std::optional<GoalApply::SessionRun> const ended = GoalApply::EndSession(*goals);
    LogSessionEnd(botAI, *ended, end);
    SituationChanged(botAI, Asker::Session);
    return end == GoalApply::SessionEnd::Closed ? "session_closed" : "session_time";
}

char const* EarnEnded(PlayerbotAI* botAI, bool lap)
{
    GoalApply::StrengthRun* run = RunningEarn(botAI);
    if (!run)
        return nullptr;
    GoalApply::EarnRun& earn = *run->earn;
    double const minutes = EarnMinutes(*run);
    if (!lap && !Strength::BoundPassed(earn.scope, minutes))
        return nullptr;
    earn.end = Strength::EndOf(earn.scope, EarnProgress(botAI, earn), true, minutes);
    return Strength::EarnStatusWord(earn.end);
}

bool StrengthAge(PlayerbotAI* botAI, float minutes)
{
    GoalApply::StrengthRun* run = RunningEarn(botAI);
    if (!run)
        return false;
    run->earn->scope.startMinutes -= minutes;
    return true;
}

Upkeep::SafeAreas SafeAreasHere(Player* bot, PlannerIndexes const& indexes)
{
    uint32 const mapId = bot->GetMapId();
    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    Upkeep::SafeAreas areas = SafeAreasAt(bot, indexes, mapId, x, y, bot->GetZoneId(), bot->GetAreaId(), nullptr);
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return areas;
    // Awareness AW38c: the roads. The hubs Upkeep::RoadAsked passes, nearest first (by their circle's edge), at most
    // SICK_ROAD_HUBS of them asked, by one search each (Awareness::QuietWalk, to the member nearest the bot); a hub's
    // safety, which reads reputations, only for the hubs the other facts pass
    float const reach = WorldTravel::ERRAND_MAX_WALK_MINUTES * MINUTE * bot->GetSpeed(MOVE_RUN);
    std::vector<std::pair<float, uint32_t>> nearest;
    for (std::size_t i = 0; i < indexes.hubs.size(); ++i)
    {
        Hub const& hub = indexes.hubs[i];
        if (hub.mapId != mapId)
            continue;
        float const edge = std::hypot(hub.x - x, hub.y - y) - hub.radius;
        bool const inOwnArea = areas.city && (hub.zoneId == areas.city || hub.areaId == areas.city);
        if (Upkeep::RoadAsked(true, edge <= 0.0f, inOwnArea, edge <= reach))
            nearest.emplace_back(edge, static_cast<uint32_t>(i));
    }
    std::sort(nearest.begin(), nearest.end());
    uint32_t asked = 0;
    for (std::pair<float, uint32_t> const& entry : nearest)
    {
        if (asked >= Upkeep::SICK_ROAD_HUBS)
            break;
        uint32_t const index = entry.second;
        Hub const& hub = indexes.hubs[index];
        if (!Upkeep::RoadAsked(HubSafeFor(bot, indexes, hub), false, false, true))
            continue;
        Service const* goal = nullptr;
        float goalYards = 0.0f;
        for (uint32_t const member : hub.members)
        {
            Service const& service = indexes.services[member];
            float const yards = std::hypot(service.x - x, service.y - y);
            if (service.mapId == mapId && (!goal || yards < goalYards))
            {
                goal = &service;
                goalYards = yards;
            }
        }
        if (!goal)
            continue;
        ++asked;
        if (Awareness::QuietWalk(botAI, {mapId, goal->x, goal->y, goal->z}))
            areas.roads.push_back(index);
    }
    return areas;
}

bool SafeWalkTo(Player* bot, PlannerIndexes const& indexes, Upkeep::SafeAreas const& here, std::uint32_t mapId, float x,
                float y, float z)
{
    if (mapId != bot->GetMapId())
        return false;
    uint32 zoneId = 0;
    uint32 areaId = 0;
    bot->GetMap()->GetZoneAndAreaId(bot->GetPhaseMask(), zoneId, areaId, x, y, z);
    return SafeWalk(bot, indexes, here, mapId, x, y, zoneId, areaId);
}

void NoteSickOpen(PlayerbotAI* botAI, bool open)
{
    Planner::BotState& state = botAI->planner;
    if (!state.goals || !GoalApply::SickOpenChanged(*state.goals, open))
        return;
    SituationChanged(botAI, Asker::SickOpen);
    if (!WorldLog::Active())
        return;
    Snapshot snapshot = FillSnapshot(botAI->GetBot(), state.stateVersion);
    // As the job's inputs (GoalsInputsOf): a test keeping the hearth off holds no stone
    if (!TestConstraints::HearthAllowed(botAI->testConstraints))
        snapshot.hasHearthstone = false;
    WriteSickArea(botAI, snapshot);
}

bool SafeRouteRuns(PlayerbotAI* botAI)
{
    GoalApply::BotGoals const* const goals = botAI->planner.goals.get();
    return goals && goals->plan && goals->plan->route.safeVisits && GoalApply::RunsRoute(goals->slot.Query()) &&
           !GoalApply::IsFarRoute(goals->slot.Query());
}

bool SafeGatherRuns(PlayerbotAI* botAI)
{
    GoalApply::BotGoals const* const goals = botAI->planner.goals.get();
    if (!goals || !goals->plan || !goals->plan->ranked.sickGoal)
        return false;
    Goals::GoalKind const kind = goals->slot.Query().kind;
    return kind == Goals::GoalKind::Gather || kind == Goals::GoalKind::Fish;
}

QuestFailRows::Sums& QuestStallsOf(PlayerbotAI* botAI, Player* bot) { return GoalsOf(botAI, bot).questStalls; }

void ResetPlanner(PlayerbotAI* botAI, StatusEnd::ResetList const& list)
{
    // CN.64: the trip goes on, and its goal with it. The new zone changes the state key, so PlannerHook asks a new plan
    if (list.planner == StatusEnd::ResetEffect::Kept)
        return;
    // The path is the bot's profession plan, neither its place nor its AI state: dropped with the goals, it took the
    // keep of every material with it, and a due material withdrawn from the bank was sold at the next vendor (NR15a)
    GoalApply::BotGoals const* const goals = botAI->planner.goals.get();
    std::shared_ptr<SkillPath::Path const> path =
        goals && list.skillPath == StatusEnd::ResetEffect::Kept ? goals->path : nullptr;
    uint32 const pathMs = goals ? goals->pathMs : 0;
    // CN.27: what failed stays, travel's record too (RpgStatus::Reset)
    FailureBook::Book failures =
        goals && list.failures == StatusEnd::ResetEffect::Kept ? goals->failures : FailureBook::Book{};
    StatusEnd::ApplyReset(list.planner, botAI->planner);
    Player* const bot = botAI->GetBot();
    if ((!path && FailureBook::Empty(failures)) || !bot)
        return;
    GoalApply::BotGoals& fresh = GoalsOf(botAI, bot);
    fresh.failures = std::move(failures);
    if (!path)
        return;
    fresh.path = std::move(path);
    fresh.pathMs = pathMs;
}

void NotePickup(PlayerbotAI* botAI, bool accepted, bool giverStillOffers)
{
    Planner::BotState& state = botAI->planner;
    if (!state.goals || !Owns(botAI))
        return;
    QuestLog::Round& round = state.goals->pickups;
    uint32 const now = getMSTime();
    if (accepted)
        QuestLog::NoteAccept(round, now);
    if (!QuestLog::PlanDue(round, now, giverStillOffers))
        return;
    round = {};
    SituationChanged(botAI, Asker::Pickup);
}

void NoteBagSlots(PlayerbotAI* botAI)
{
    Planner::BotState& state = botAI->planner;
    if (!state.goals)
        return;
    uint16 const seen = state.goals->bagSlotsSeen;
    uint16 const slots = static_cast<uint16>(BagSlots(botAI->GetBot()));
    bool const changed = GoalApply::BagSlotsChanged(*state.goals, slots);
    if (TestProbe::On(botAI->testConstraints) && seen != slots)  // a test bot's trace (WT63c)
        LOG_INFO("playerbots", "[Probe] {} bag slots {} -> {} edge {}", botAI->GetBot()->GetName(), seen, slots,
                 changed);
    if (changed)
        SituationChanged(botAI, Asker::Bags);
}

uint32 OrderedBag(PlayerbotAI* botAI)
{
    // A bot whose planner a test holds keeps its goals from before the hold: its errands are the trigger's
    GoalApply::BotGoals const* goals = botAI->planner.goals.get();
    return goals && Owns(botAI) ? GoalApply::OrderedBagOf(*goals) : 0;
}

void NoteErrandGot(PlayerbotAI* botAI, Goals::ErrandPurpose purpose)
{
    if (GoalApply::BotGoals* goals = botAI->planner.goals.get())
        goals->facts.Note(purpose);
}

void NoteLessonShort(PlayerbotAI* botAI, uint64 missing)
{
    GoalApply::BotGoals* goals = botAI->planner.goals.get();
    if (!goals || !missing)
        return;
    uint64 const purse = botAI->GetBot()->GetMoney() + missing;
    uint64& known = goals->facts.lessonGold;
    known = known ? std::min(known, purse) : purse;
}

void NoteLessonTaken(PlayerbotAI* botAI, bool riding)
{
    if (GoalApply::BotGoals* goals = botAI->planner.goals.get())
        (riding ? goals->riddenMs : goals->trainedMs) = getMSTime();
}

void NoteBusiness(PlayerbotAI* botAI)
{
    GoalApply::BotGoals* const goals = botAI->planner.goals.get();
    std::shared_ptr<PlannerIndexes const> const indexes = goals && IndexesReady() ? Indexes() : nullptr;
    if (!indexes || !Owns(botAI))
        return;
    Player* bot = botAI->GetBot();
    uint32 const hub = HubAt(*indexes, PlaceOf(bot));
    if (!Goals::BusinessBegins(goals->businessHub, hub) || !indexes->hubs[hub].Has(ServiceKind::Innkeeper))
        return;
    bool const sameMap = bot->m_homebindMapId == bot->GetMapId();
    float const yards = sameMap ? bot->GetExactDist(bot->m_homebindX, bot->m_homebindY, bot->m_homebindZ) : 0.0f;
    if (!WorldTravel::BindIsFar(sameMap, yards))
        return;
    if (TestProbe::On(botAI->testConstraints))  // a test bot's trace (NQ1)
        LOG_INFO("playerbots", "[Probe] {} business in town {}", bot->GetName(), hub);
    SituationChanged(botAI, Asker::Business);
}

bool StatusOver(PlayerbotAI* botAI, uint32 status, bool timerOver, bool sick)
{
    Player* bot = botAI->GetBot();
    GoalApply::BotGoals const* goals = botAI->planner.goals.get();
    GoalApply::PlannedAnswer answer;
    if (goals &&
        (goals->inFallback || (goals->slot.Query().source == GoalApply::Source::Planner && goals->slot.Query().Is())))
    {
        GoalApply::PlannedFacts facts;
        facts.status = status;
        facts.nowMs = getMSTime();
        facts.owns = Owns(botAI);
        facts.inFallback = goals->inFallback;
        facts.sick = sick;
        facts.statusMs = GetMSTimeDiffToNow(botAI->rpgInfo.startT);
        facts.fallbackMs = FallbackStatusMsOf(botAI->testConstraints);
        constexpr float AT_BIND_YARDS = 10.0f;  // the stone sets the bot down at its bind
        facts.atBind = bot->GetMapId() == bot->m_homebindMapId &&
                       bot->GetExactDist(bot->m_homebindX, bot->m_homebindY, bot->m_homebindZ) <= AT_BIND_YARDS;
        answer = GoalApply::PlannedEnd(goals->slot.Query(), facts);
    }
    if (answer.planned ? !answer.ends : !timerOver)
        return false;
    if (TestProbe::On(botAI->testConstraints))  // a test bot's trace (WT63e): what ended the status
        LOG_INFO("playerbots", "[Probe] {} status {} end {} after {} ms", bot->GetName(), status,
                 answer.planned ? answer.word : "timer", GetMSTimeDiffToNow(botAI->rpgInfo.startT));
    if (answer.planned)
    {
        RpgStatus::End(botAI, answer.outcome, {answer.word});
        // The stone moved the bot (NR3: a sick bot's hearth_bind): the next plan is made from its new place
        if (answer.outcome == StatusEnd::Outcome::Arrived)
            SituationChanged(botAI, Asker::StatusOver);
    }
    else
        RpgStatus::End(botAI, StatusEnd::Outcome::TimedOut);
    return true;
}
}  // namespace Planner
