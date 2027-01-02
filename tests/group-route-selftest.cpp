/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of a quest group's shared plan (groups-guilds WS2a, GroupRoute.h; plan 3.9 points 2 and 5). The
// invariants, on planted graphs and generated worlds (the seed is printed; argv[1] replays it):
//  - a group of one is the bot's own route (GoalRoute::Build): the same stops, worth and minutes, its own crowd, draw,
//    hearthstone and far pick applying as alone, its share the whole route;
//  - a kill several members hold is one need: its stay counts once, its count the largest left, and its worth reaches
//    every holder;
//  - the needs of different members of one item, object or mark are never merged, and the log's advance takes a
//    member's credits off its own needs only;
//  - every member's projection covers every stop of the route and of each far route, its worth the sum of its stops';
//  - two members with the same log at the same place (twins) each get at least their own route's worth per minute:
//    they could do what each would alone, with the kills shared (both figures as a group's plan projects them). The
//    route is a search (the best of a few first stops, then each step's best, no node twice), so on generated worlds
//    a few twins' routes take another order and end below; there the twins' mean must be above alone and at most
//    TWIN_BELOW_SHARE of the worlds below;
//  - two members who finish a quest of items at one stop hand it in as one need, side by side;
//  - the first walk is the slowest member's; a group walks without hearthstones;
//  - a shareable quest a member holds is another's at once when its own facts allow it; one that is not keeps its
//    giver;
//  - WS3a: an elite quest is listed when the party's fight strength holds against its target and offered with the
//    missing members when it does not; a lone bot below a held elite quest's target lists none of it and gets the
//    offer; a dungeon quest and a target beyond a full party are neither; without eliteAllowed a group lists none.
//  - WS17e (WS.50): a member away (Member::away) adds nothing to the side (Plan::side): on generated worlds with shared
//    danger entries the side is the present members' strength, and the away members' worth changes neither the plan
//    nor the side; with nobody away the party marks are the danger rule's of before; a stop with an elite quest's
//    fight is a party stop for a member that alone does not hold its target, never for a dungeon quest.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Bot /I src/Mgr/Travel /I src/Ai/Awareness
//     tests/group-route-selftest.cpp

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "GoalInterface.h"
#include "GoalRoute.h"
#include "GroupRoute.h"
#include "NeedGoalBridge.h"
#include "NodeTargets.h"
#include "NodeZones.h"
#include "PlannerIndexes.h"
#include "PlannerRouteCost.h"
#include "PortableRandom.h"
#include "QuestFields.h"
#include "QuestGroupKey.h"
#include "QuestGroupRules.h"
#include "QuestRoute.h"
#include "QuestTakeFixture.h"
#include "RouteRules.h"
#include "TravelGraph.h"

using namespace Planner;
using namespace Planner::QuestFields;

namespace
{
constexpr std::uint32_t DEFAULT_SEED = 20261213;
constexpr std::size_t WORLDS = 150;
constexpr std::uint32_t MAP = 0;
constexpr float RUN_SPEED = 7.0f;          // yards per second
constexpr float SPACING = 150.0f;          // yards between grid nodes
constexpr float TWIN_TOLERANCE = 1e-3f;    // a twin's share below its own rate by more is below
constexpr float TWIN_BELOW_SHARE = 0.03f;  // of the generated worlds whose twins' search may end below alone
constexpr std::uint8_t HUMAN = 1;
constexpr std::uint32_t FIRST_CREATURE = 1001;
constexpr std::uint32_t CREATURES = 6;
constexpr std::uint32_t FIRST_NPC = 2001;
constexpr std::uint32_t NPCS = 3;
constexpr std::uint32_t FIRST_QUEST = 100;
constexpr std::uint32_t ZONE_WEST = 10;
constexpr std::uint32_t ZONE_EAST = 11;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

bool Near(float a, float b) { return std::fabs(a - b) <= 1e-3f * std::max(1.0f, std::fabs(b)); }

// --- A planted world: graph nodes with walk links, the spawns they hold and the quests

struct World
{
    struct At
    {
        std::uint32_t id{0};
        float x{0.0f};
        float y{0.0f};
        std::uint32_t map{MAP};
    };

    std::vector<At> nodes;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> links;
    std::vector<FieldSpawn> spawns;
    std::vector<NodeTargetRow> rows;
    QuestGather gather;
    TravelGraph graph;
    std::optional<NodeTargets> targets;
    QuestIndex index;
    std::optional<NodeZones> zones;

    void Node(std::uint32_t id, float x, float y = 0.0f, std::uint32_t map = MAP) { nodes.push_back({id, x, y, map}); }
    void Link(std::uint32_t a, std::uint32_t b) { links.emplace_back(a, b); }

    At const& Find(std::uint32_t id) const
    {
        return *std::find_if(nodes.begin(), nodes.end(), [id](At const& node) { return node.id == id; });
    }

    Place PlaceOf(std::uint32_t id) const { return {Find(id).map, Find(id).x, Find(id).y, 0.0f}; }

    void Spawn(std::uint32_t node, std::uint32_t entry, int count = 1)
    {
        for (int i = 0; i < count; ++i)
        {
            FieldSpawn spawn;
            spawn.kind = FieldKind::Creature;
            spawn.entry = entry;
            spawn.mapId = MAP;
            spawn.x = Find(node).x;
            spawn.y = Find(node).y;
            spawn.respawnSecs = 300;
            spawn.guid = static_cast<std::uint32_t>(spawns.size()) + 1;
            spawns.push_back(spawn);
            NodeTargetRow row;
            row.node = node;
            row.kind = static_cast<std::uint8_t>(FieldKind::Creature);
            row.key = spawn.guid;
            row.walkedYards = 30;
            rows.push_back(row);
        }
    }

    // An NPC at the node: its spawn and its place in the index
    void Npc(std::uint32_t node, std::uint32_t entry)
    {
        Spawn(node, entry);
        QuestPlace place;
        place.mapId = MAP;
        place.x = Find(node).x;
        place.y = Find(node).y;
        place.entry = entry;
        gather.places.push_back(place);
    }

    void Quest(std::uint32_t id, std::uint32_t worth, std::vector<std::pair<std::uint32_t, std::uint32_t>> kills,
               std::uint32_t giver, std::uint32_t ender, std::uint16_t flags = 0)
    {
        QuestRecord quest;
        quest.id = id;
        quest.xpBase = worth;
        quest.flags = flags;
        for (auto const& [creature, count] : kills)
        {
            QuestObjective objective;
            objective.kind = ObjectiveKind::Kill;
            objective.target = creature;
            objective.count = count;
            objective.poiIndex = static_cast<std::int32_t>(quest.objectives.size());  // its kill counter
            quest.objectives.push_back(objective);
        }
        gather.quests.push_back(quest);
        gather.relations.push_back({id, giver, false, false});
        gather.relations.push_back({id, ender, false, true});
    }

    bool Plant()
    {
        TravelGraphBuilder builder;
        for (At const& node : nodes)
            builder.AddNode(node.id, "n" + std::to_string(node.id), node.map, node.x, node.y, 0.0f);
        for (auto const& [a, b] : links)
            for (auto const& [from, to] : {std::pair{a, b}, std::pair{b, a}})
            {
                TravelGraphBuilder::LinkRow row;
                row.fromId = from;
                row.toId = to;
                row.type = 1;
                row.distance = std::hypot(Find(from).x - Find(to).x, Find(from).y - Find(to).y);
                builder.AddLink(row);
            }
        std::string error;
        builder.EndLinks(error);
        if (!links.empty())
            builder.AddPoint(links.front().first, links.front().second, 0, MAP, Find(links.front().first).x,
                             Find(links.front().first).y, 0.0f);
        builder.Finish(graph, error);
        graph.Publish(0, 0);
        NodeTargetBuildRow build;
        build.build = "test";
        build.graphNodes = static_cast<std::uint32_t>(nodes.size());
        targets.emplace(NodeTargets::Build(build, rows, spawns));
        index = QuestIndex::Build(gather);
        QuestIndex zoneIndex;
        for (FieldSpawn const& spawn : spawns)
        {
            QuestPlace place;
            place.spawn = spawn.guid;
            place.zoneId = spawn.x < SPACING * 2.0f ? ZONE_WEST : ZONE_EAST;
            zoneIndex.places.push_back(place);
        }
        zones.emplace(NodeZones::Build(graph, *targets, zoneIndex));
        return error.empty();
    }
};

// The class bonus a quest's count adds, by its xpBase (node-route selftest's Dial): quests of different worth
std::vector<std::pair<std::uint32_t, float>> Dial(QuestIndex const& index)
{
    std::vector<std::pair<std::uint32_t, float>> bonus;
    for (QuestRecord const& quest : index.quests)
        if (quest.xpBase)
            bonus.emplace_back(quest.id, static_cast<float>(quest.xpBase) - 1.0f);
    std::sort(bonus.begin(), bonus.end());
    return bonus;
}

// A member: its snapshot, context and situation, its log's slots with the kills done
struct Bot
{
    Snapshot snapshot;
    RouteContext context;
    Goals::Situation situation;
};

Bot MakeBot(World const& world, std::uint64_t guid, std::uint8_t level, std::uint32_t node, std::vector<QuestSlot> log,
            float runSpeed = RUN_SPEED)
{
    Bot bot;
    Snapshot& s = bot.snapshot;
    s.bot = guid;
    s.level = level;
    s.team = 0;
    s.race = HUMAN;
    s.cls = 1;
    s.position = world.PlaceOf(node);
    s.quests = std::move(log);
    s.runSpeed = runSpeed;
    s.route.runSpeed = runSpeed;
    s.route.level = level;
    s.route.team = 0;
    std::vector<std::uint32_t> inLog;
    for (QuestSlot const& slot : s.quests)
        inLog.push_back(slot.quest);
    std::sort(inLog.begin(), inLog.end());
    s.takeable = TakeFixture::Answer(world.index, HUMAN, 1, level, {}, inLog);
    bot.context.quests = &world.index;
    bot.context.unlockBonus = Dial(world.index);
    return bot;
}

QuestSlot Slot(std::uint32_t quest, std::uint16_t done = 0, std::uint16_t second = 0)
{
    QuestSlot slot;
    slot.quest = quest;
    slot.counters[0] = done;
    slot.counters[1] = second;
    return slot;
}

std::vector<GroupRoute::Member> MembersOf(World const& world, std::vector<Bot> const& bots, bool hearthInGroup = false)
{
    std::vector<GroupRoute::Member> members;
    for (Bot const& bot : bots)
        members.push_back(
            {&bot.snapshot, &bot.context, &bot.situation,
             GroupRoute::MemberSearch(world.graph, bot.snapshot.route, {}, hearthInGroup ? 1 : bots.size())});
    return members;
}

bool SameOrders(std::vector<QuestOrder> const& a, std::vector<QuestOrder> const& b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        QuestOrder const& x = a[i];
        QuestOrder const& y = b[i];
        if (x.node != y.node || x.word != y.word || x.expected.size() != y.expected.size() ||
            x.walkMinutes != y.walkMinutes || x.minutes != y.minutes || x.pricedMinutes != y.pricedMinutes ||
            x.worthPerMinute != y.worthPerMinute || x.crowdBots != y.crowdBots)
            return false;
        for (std::size_t n = 0; n < x.expected.size(); ++n)
            if (!(x.expected[n] == y.expected[n]) || x.expected[n].credits != y.expected[n].credits)
                return false;
    }
    return true;
}

bool SameRoute(Goals::RoutePlan const& a, Goals::RoutePlan const& b)
{
    if (!SameOrders(a.orders, b.orders) || a.worth != b.worth || a.minutes != b.minutes || a.tie != b.tie ||
        a.noWay != b.noWay || a.cutShort != b.cutShort || a.farRoutes.size() != b.farRoutes.size())
        return false;
    for (std::size_t f = 0; f < a.farRoutes.size(); ++f)
        if (!SameOrders(a.farRoutes[f].orders, b.farRoutes[f].orders) || a.farRoutes[f].worth != b.farRoutes[f].worth ||
            a.farRoutes[f].move.perMinute != b.farRoutes[f].move.perMinute)
            return false;
    return true;
}

// A route's stops as node:priced minutes:worth per minute:quest/objective/credits/members+..., for a failure's line
std::string OrdersText(Goals::RoutePlan const& route)
{
    std::string out;
    char number[64];
    for (QuestOrder const& order : route.orders)
    {
        std::snprintf(number, sizeof(number), "%s%u:%.2f+%.2f:%.3f:", out.empty() ? "" : "; ", order.node,
                      order.walkMinutes, order.pricedMinutes, order.worthPerMinute);
        out += number;
        for (QuestOrderNeed const& need : order.expected)
        {
            std::snprintf(number, sizeof(number), " %u/%u/%u/%u", need.quest, need.objective, need.credits,
                          static_cast<unsigned>(need.members));
            out += number;
        }
    }
    return out;
}

// Every member's projection covers every stop of the route and of each far route; its worth is its stops'. WSL3g-fix:
// or it is the way to the group's stop (one far order there, idle), a share that sought nothing at any stop
// (GroupRoute::Detail::Along; when that holds is invariant 3's, MapsAcross)
bool Covers(GroupRoute::Plan const& plan, std::string& why)
{
    for (GroupRoute::MemberShare const& member : plan.members)
    {
        QuestOrder const* const stop = GroupRoute::Detail::GroupStop(plan.route);
        if (stop && member.route.orders.size() == 1 && member.route.orders[0].stop == QuestStopKind::Far &&
            member.route.orders[0].node == stop->node && member.route.orders[0].expected.empty() &&
            member.route.help.size() == 1 && member.route.idle && member.route.worth == 0.0f &&
            stop->stop != QuestStopKind::Far)
            continue;
        float sum = 0.0f;
        for (float const stop : member.route.stops)
            sum += stop;
        if (member.route.stops.size() != plan.route.orders.size() || !Near(sum, member.route.worth))
        {
            why = "a member's stops' worth " + std::to_string(sum) + " is not its worth " +
                  std::to_string(member.route.worth);
            return false;
        }
        if (member.route.orders.size() != plan.route.orders.size() ||
            member.route.help.size() != plan.route.orders.size() ||
            member.route.party.size() != plan.route.orders.size() ||
            member.farShares.size() != plan.route.farRoutes.size())
        {
            why = "a member's projection misses a stop";
            return false;
        }
        for (std::size_t s = 0; s < member.route.orders.size(); ++s)
        {
            if (member.route.orders[s].node != plan.route.orders[s].node)
            {
                why = "a projected stop is at another node";
                return false;
            }
            // WS16d-3: the member's order carries its stop's party mark to the executor
            if (member.route.orders[s].party != static_cast<bool>(member.route.party[s]))
            {
                why = "a member's order does not carry its stop's party mark";
                return false;
            }
        }
        for (std::size_t f = 0; f < member.farShares.size(); ++f)
            if (member.farShares[f].orders.size() != plan.route.farRoutes[f].orders.size())
            {
                why = "a member's far projection misses a stop";
                return false;
            }
    }
    return true;
}

// --- Merging and the advance on needs made by hand

Need Made(std::uint32_t quest, std::uint32_t objective, NeedKind kind, std::uint32_t entry, std::uint32_t left,
          float worth, std::uint8_t members)
{
    Need need{quest, objective, kind, {{FieldKind::Creature, entry, 1.0f}}, left, 0.0f, QuestPlan::KILL_SECONDS, {}};
    need.worth = worth;
    need.workPerCredit = kind == NeedKind::Kill || kind == NeedKind::Loot ? 0.1f : 0.0f;
    need.workLeft = static_cast<float>(left) * need.workPerCredit;
    need.worthPerCredit = kind == NeedKind::HandIn ? worth : PullPerCredit(worth, need.workPerCredit, need.workLeft);
    need.members = members;
    return need;
}

void MergeRules()
{
    std::vector<Need> one = {Made(1, 0, NeedKind::Kill, 7, 5, 1.0f, 1), Made(1, 1, NeedKind::Loot, 8, 3, 1.0f, 1),
                             Made(2, HAND_IN, NeedKind::HandIn, 9, 1, 2.0f, 1)};
    std::vector<Need> same = one;
    MergeHolders(same);
    bool unchanged = same.size() == one.size();
    for (std::size_t i = 0; unchanged && i < one.size(); ++i)
        unchanged = same[i].left == one[i].left && same[i].worthPerCredit == one[i].worthPerCredit &&
                    same[i].seconds == one[i].seconds && same[i].members == one[i].members;
    Check(unchanged, "merge: one member's needs stay as they are");

    std::vector<Need> two = {
        Made(1, 0, NeedKind::Kill, 7, 5, 1.0f, 1),         Made(1, 1, NeedKind::Loot, 8, 3, 1.0f, 1),
        Made(1, 0, NeedKind::Kill, 7, 2, 0.5f, 2),         Made(1, 1, NeedKind::Loot, 8, 3, 0.5f, 2),
        Made(2, HAND_IN, NeedKind::HandIn, 9, 1, 2.0f, 1), Made(2, HAND_IN, NeedKind::HandIn, 9, 1, 1.0f, 2),
        Made(3, TAKE, NeedKind::Take, 9, 1, 1.0f, 1),      Made(3, TAKE, NeedKind::Take, 10, 1, 1.0f, 2),
        Made(4, 0, NeedKind::Talk, 11, 2, 1.0f, 1),        Made(4, 0, NeedKind::Talk, 11, 2, 1.0f, 2)};
    MergeHolders(two);
    auto const find = [&two](std::uint32_t quest, std::uint32_t objective, std::uint8_t members)
    {
        return std::find_if(two.begin(), two.end(), [&](Need const& need)
                            { return need.quest == quest && need.objective == objective && need.members == members; });
    };
    auto const kill = find(1, 0, 3);
    Check(kill != two.end() && kill->left == 5 && Near(kill->worth, 1.5f) &&
              Near(kill->seconds, QuestPlan::KILL_SECONDS / 2.0f) && find(1, 0, 1) == two.end(),
          "merge: a kill both hold is one need, the largest count left, the summed worth, half the seconds");
    // WS18c (WS.62): an item both hold is worked side by side, a creature's item over shared kills; a talk is not
    auto const item = find(1, 1, 3);
    Check(item != two.end() && item->left == 3 && Near(item->seconds, QuestPlan::KILL_SECONDS / 2.0f) &&
              find(1, 1, 1) == two.end() && find(1, 1, 2) == two.end(),
          "merge: a creature's item both hold is one need, its seconds over its holders");
    Check(find(4, 0, 1) != two.end() && find(4, 0, 2) != two.end(), "merge: a talk stays each member's");
    auto const handIn = find(2, HAND_IN, 3);
    Check(handIn != two.end() && Near(handIn->worthPerCredit, 3.0f) && handIn->seconds == QuestPlan::KILL_SECONDS,
          "merge: a hand-in of one quest is one need with the summed worth, done once");
    Check(find(3, TAKE, 1) != two.end() && find(3, TAKE, 2) != two.end(),
          "merge: takes at different givers stay each member's");
    // The pull: a member's work left is that of the needs it holds; the shared kill reads its holders' mean
    float const member1 = 5 * 0.1f + 3 * 0.1f;
    float const member2 = 5 * 0.1f + 3 * 0.1f;
    Check(kill != two.end() && Near(kill->worthPerCredit, PullPerCredit(1.5f, 0.1f, (member1 + member2) / 2.0f)),
          "merge: the shared kill's pull reads its holders' mean work left");

    // The advance: an expected credit of member 2's talk drains member 2's need only
    Route::Log log{two};
    QuestOrder order;
    order.expected.push_back({4, 0, 1, 2});
    QuestIndex const empty;
    Route::Advance(empty, Route::Ask{}, log, order);
    auto const mine = std::find_if(log.needs.begin(), log.needs.end(), [](Need const& need)
                                   { return need.quest == 4 && need.objective == 0 && need.members == 2; });
    auto const theirs = std::find_if(log.needs.begin(), log.needs.end(), [](Need const& need)
                                     { return need.quest == 4 && need.objective == 0 && need.members == 1; });
    Check(mine != log.needs.end() && theirs != log.needs.end() && mine->left == 1 && theirs->left == 2,
          "advance: a member's credits come off its own need, never another's");

    // WS18c invariant: a merged side-by-side need costs no more than its slowest holder's own work and no less than
    // any holder's share (its own, over the holders where they share the kills), whatever the counts and seconds
    std::mt19937 random(18003u);
    std::size_t broken = 0;
    std::size_t tried = 0;
    std::string first;
    for (int run = 0; run < 2000; ++run)
    {
        NeedKind const kind = std::array{NeedKind::Kill, NeedKind::Loot, NeedKind::Chest,  NeedKind::Object,
                                         NeedKind::Use,  NeedKind::Cast, NeedKind::Explore}[random() % 7];
        std::size_t const holders = 2 + random() % 3;
        std::vector<Need> side;
        float slowest = 0.0f;
        float share = 0.0f;
        for (std::size_t h = 0; h < holders; ++h)
        {
            Need need = Made(5, 0, kind, 12, 1 + random() % 20, 1.0f, static_cast<std::uint8_t>(1u << h));
            need.seconds = static_cast<float>(1 + random() % 60);
            float const own = static_cast<float>(need.left) * need.seconds;
            slowest = std::max(slowest, own);
            share = std::max(share, own / (KillBound(kind) ? static_cast<float>(holders) : 1.0f));
            side.push_back(need);
        }
        MergeHolders(side);
        ++tried;
        float const cost = side.size() == 1 ? static_cast<float>(side.front().left) * side.front().seconds : -1.0f;
        if (side.size() == 1 && cost <= slowest * 1.0001f && cost >= share * 0.9999f)
            continue;
        ++broken;
        if (first.empty())
            first = "kind " + std::to_string(static_cast<int>(kind)) + ", " + std::to_string(holders) +
                    " holders: cost " + std::to_string(cost) + " against slowest " + std::to_string(slowest) +
                    " and share " + std::to_string(share);
    }
    Check(broken == 0,
          "merge (WS18c): a merged need costs between the largest holder's share and the slowest "
          "holder's own in " +
              std::to_string(tried - broken) + " of " + std::to_string(tried) +
              (first.empty() ? "" : "; first: " + first));
}

// --- The hand-built worlds

// Whether an order of the route works field needs of the quest
bool WorksField(std::vector<QuestOrder> const& orders, std::uint32_t quest)
{
    for (QuestOrder const& order : orders)
        for (QuestOrderNeed const& need : order.expected)
            if (need.quest == quest && need.objective != ORDER_HAND_IN && need.objective != ORDER_TAKE)
                return true;
    return false;
}

// Questing classic QC8 (QC.4): a quest whose targets were shut is left out of a lone bot's route, as its own and as a
// group of one's, and is ordinary work of two, the plan a lone newcomer's join is weighed on; finished, it is handed in
void CompanyQuest()
{
    World world;
    for (std::uint32_t id = 1; id <= 3; ++id)
    {
        world.Node(id, 300.0f * static_cast<float>(id - 1));
        if (id > 1)
            world.Link(id - 1, id);
    }
    world.Spawn(2, FIRST_CREATURE, 8);
    world.Npc(3, FIRST_NPC);
    world.Quest(FIRST_QUEST, 2, {{FIRST_CREATURE, 6}}, FIRST_NPC, FIRST_NPC);
    Check(world.Plant(), "company: the graph plants");
    std::vector<Bot> bots = {MakeBot(world, 11, 10, 1, {Slot(FIRST_QUEST)}),
                             MakeBot(world, 12, 10, 1, {Slot(FIRST_QUEST)})};
    auto const own = [&world](Bot const& bot)
    {
        NodeRoute::Search const search = GroupRoute::MemberSearch(world.graph, bot.snapshot.route, {}, 1);
        return GoalRoute::Build(world.graph, *world.targets, search, bot.snapshot, bot.context, bot.situation).orders;
    };
    auto const plan = [&world](std::vector<Bot> const& of)
    { return GroupRoute::Build(world.graph, *world.targets, MembersOf(world, of)).route.orders; };
    Check(WorksField(own(bots[0]), FIRST_QUEST) && WorksField(plan({bots[0]}), FIRST_QUEST),
          "company: without a mark a lone bot works the quest");
    for (Bot& bot : bots)
        bot.situation.companyQuests = {FIRST_QUEST};
    Check(own(bots[0]).empty() && plan({bots[0]}).empty(),
          "company: marked, a lone bot's route has no work of it (mutants: not filtered in either build)");
    Check(WorksField(plan(bots), FIRST_QUEST), "company: two bots work it, each marked and alone until now");
    Bot member = bots[0];
    member.snapshot.groupSize = 2;
    Check(WorksField(own(member), FIRST_QUEST), "company: a grouped bot's own route keeps it");
}

// Nodes 1 to 4 in a line, 300 yd apart; eight wolves at node 3, an NPC at node 4 who gives and ends quest 100 (six
// wolves). Two members at node 1 hold it, one with four done
void SharedKill()
{
    World world;
    for (std::uint32_t id = 1; id <= 4; ++id)
    {
        world.Node(id, 300.0f * static_cast<float>(id - 1));
        if (id > 1)
            world.Link(id - 1, id);
    }
    world.Spawn(3, FIRST_CREATURE, 8);
    world.Npc(4, FIRST_NPC);
    world.Quest(FIRST_QUEST, 2, {{FIRST_CREATURE, 6}}, FIRST_NPC, FIRST_NPC);
    Check(world.Plant(), "shared kill: the graph plants");
    std::vector<Bot> bots = {MakeBot(world, 11, 10, 1, {Slot(FIRST_QUEST)}),
                             MakeBot(world, 12, 10, 1, {Slot(FIRST_QUEST, 4)})};
    std::vector<GroupRoute::Member> const members = MembersOf(world, bots);
    GroupRoute::Plan const plan = GroupRoute::Build(world.graph, *world.targets, members);
    Goals::RoutePlan const alone = GoalRoute::Build(world.graph, *world.targets, members[0].search, bots[0].snapshot,
                                                    bots[0].context, bots[0].situation);
    Check(!plan.route.orders.empty() && plan.route.orders.front().node == 3 && !alone.orders.empty() &&
              alone.orders.front().node == 3,
          "shared kill: the first stop is the wolves' alone and together");
    if (plan.route.orders.empty() || alone.orders.empty())
        return;
    QuestOrder const& first = plan.route.orders.front();
    Check(plan.mergedNeeds == 1 && first.expected.size() == 1 && first.expected.front().members == 3 &&
              first.expected.front().credits == 6,
          "shared kill: one need of both members, six kills");
    Check(first.pricedMinutes < alone.orders.front().pricedMinutes,
          "shared kill: the stay counts once, the kills shared (" + std::to_string(first.pricedMinutes) + " min of " +
              std::to_string(alone.orders.front().pricedMinutes) + " alone)");
    GroupRoute::MemberRoute const& one = plan.members[0].route;
    GroupRoute::MemberRoute const& two = plan.members[1].route;
    Check(!one.help.front() && !two.help.front() && one.orders.front().expected.front().credits == 6 &&
              two.orders.front().expected.front().credits == 2 && one.worth > 0.0f && two.worth > 0.0f,
          "shared kill: its worth reaches both holders, each with its own credits (" +
              std::to_string(one.orders.front().expected.size()) + " " +
              std::to_string(two.orders.front().expected.size()) + " " + std::to_string(one.worth) + " " +
              std::to_string(two.worth) + ")");
    std::string why;
    Check(Covers(plan, why), "shared kill: " + why);
    // The hand-in: both hand in at the NPC, one need side by side
    bool handIn = false;
    for (QuestOrder const& order : plan.route.orders)
        for (QuestOrderNeed const& need : order.expected)
            handIn = handIn || (need.objective == ORDER_HAND_IN && need.members == 3);
    Check(handIn, "shared kill: the hand-in is both members' at once");
    // Two members who finish the quest in one order, each by a need of its own (as an item's), hand it in as one need
    Route::Log items{{Made(FIRST_QUEST, 0, NeedKind::Loot, FIRST_CREATURE, 2, 1.0f, 1),
                      Made(FIRST_QUEST, 0, NeedKind::Loot, FIRST_CREATURE, 2, 1.0f, 2)}};
    QuestOrder both;
    both.expected.push_back({FIRST_QUEST, 0, 2, 1});
    both.expected.push_back({FIRST_QUEST, 0, 2, 2});
    std::vector<Route::MemberAsk> const memberAsks(2);
    Route::Ask ask;
    ask.members = memberAsks;
    Route::Advance(world.index, ask, items, both);
    std::vector<std::uint8_t> handIns;
    for (Need const& need : items.needs)
        if (need.objective == HAND_IN)
            handIns.push_back(need.members);
    // Twins: both hold the quest with none done; each earns at least its own route's worth per minute
    std::vector<Bot> twins = {MakeBot(world, 21, 10, 1, {Slot(FIRST_QUEST)}),
                              MakeBot(world, 22, 10, 1, {Slot(FIRST_QUEST)})};
    std::vector<GroupRoute::Member> const pair = MembersOf(world, twins);
    GroupRoute::Plan const together = GroupRoute::Build(world.graph, *world.targets, pair);
    std::vector<Bot> const firstTwin = {twins.front()};
    GroupRoute::Plan const lone = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, firstTwin));
    float const loneRate = lone.members.empty() || !(lone.route.minutes > 0.0f)
                               ? 0.0f
                               : lone.members.front().route.worth / lone.route.minutes;
    bool twinsGain = loneRate > 0.0f && together.members.size() == 2 && together.route.minutes > 0.0f;
    for (GroupRoute::MemberShare const& share : together.members)
        twinsGain = twinsGain && share.route.worth / together.route.minutes >= loneRate * (1.0f - TWIN_TOLERANCE);
    Check(twinsGain, "shared kill: twins each earn at least their own route's worth per minute (" +
                         std::to_string(together.members.empty() ? 0.0f : together.members.front().route.worth) +
                         " in " + std::to_string(together.route.minutes) + " min against " +
                         std::to_string(lone.members.empty() ? 0.0f : lone.members.front().route.worth) + " in " +
                         std::to_string(lone.route.minutes) + ")");
    Check(handIns.size() == 1 && handIns.front() == 3,
          "shared kill: members finishing in one order by their own needs hand in as one need (" +
              std::to_string(handIns.size()) + " hand-ins)");
}

// Groups-guilds WS19e (WS.71): a stop is priced by its spawns against its holders. Holders work a kind side by side
// only as far as its spawns at the node go, so three who need a lone spawn cost what one does, and a node with a spawn
// for each is cheaper per credit; one holder, or the bot's own need, is priced as it was
void SpawnsForAll()
{
    auto const stay = [](std::uint32_t spawns, std::uint8_t members, std::uint32_t left, std::uint32_t respawn)
    {
        NodeSupply row;
        row.node = 5;
        row.entry = FIRST_CREATURE;
        row.spawns = spawns;
        row.weight = static_cast<float>(spawns);
        row.medianRespawn = respawn;
        std::vector<NodeSupply> const supply{row};
        std::vector<Need> const needs{Made(FIRST_QUEST, 0, NeedKind::Kill, FIRST_CREATURE, left, 1.0f, members)};
        std::vector<NodeRoute::Detail::Working> const listed{{0, false}};
        std::vector<NodeRoute::Detail::Hit> const hits{{0, 0, 1.0f}};
        return NodeRoute::Detail::Stay(5, supply, needs, listed, hits, Route::STAY_MINUTES);
    };
    float const one = stay(1, 1, 1, 0).seconds;
    Check(one > 0.0f && stay(1, 7, 1, 0).seconds == one,
          "spawns for all: three holders of a lone spawn cost one kill's own seconds (" +
              std::to_string(stay(1, 7, 1, 0).seconds) + " of " + std::to_string(one) + ")");
    Check(Near(stay(3, 7, 3, 0).seconds, stay(3, 1, 3, 0).seconds / 3.0f) &&
              Near(stay(2, 7, 2, 0).seconds, stay(2, 1, 2, 0).seconds / 2.0f) &&
              Near(stay(5, 3, 5, 0).seconds, stay(5, 1, 5, 0).seconds / 2.0f),
          "spawns for all: holders share the seconds up to the spawns there");
    Check(stay(3, 7, 3, 0).seconds / 3.0f < stay(1, 7, 1, 0).seconds,
          "spawns for all: a node with a spawn for each holder is cheaper per credit than a lone spawn");
    bool same = true;
    for (std::uint32_t spawns = 1; spawns <= 6; ++spawns)
        for (std::uint32_t left = 1; left <= 8; ++left)
            for (std::uint32_t respawn : {0u, 60u, 300u})
            {
                NodeRoute::Offer const own = stay(spawns, 0, left, respawn);
                NodeRoute::Offer const holder = stay(spawns, 1, left, respawn);
                same = same && own.seconds == holder.seconds && own.pricedMinutes == holder.pricedMinutes &&
                       own.worth == holder.worth;
            }
    Check(same, "spawns for all: one holder is priced as the bot's own need");
}

// A third member holds no quest of the stop: its order there is a help order that seeks the wolves without credit
void HelpOrder()
{
    World world;
    for (std::uint32_t id = 1; id <= 3; ++id)
    {
        world.Node(id, 300.0f * static_cast<float>(id - 1));
        if (id > 1)
            world.Link(id - 1, id);
    }
    world.Spawn(2, FIRST_CREATURE, 8);
    world.Npc(3, FIRST_NPC);
    world.Quest(FIRST_QUEST, 2, {{FIRST_CREATURE, 6}}, FIRST_NPC, FIRST_NPC);
    Check(world.Plant(), "help order: the graph plants");
    std::vector<Bot> bots = {MakeBot(world, 11, 10, 1, {Slot(FIRST_QUEST)}), MakeBot(world, 12, 10, 1, {})};
    bots[1].snapshot.takeable.clear();
    std::vector<GroupRoute::Member> const members = MembersOf(world, bots);
    GroupRoute::Plan const plan = GroupRoute::Build(world.graph, *world.targets, members);
    Check(!plan.route.orders.empty() && plan.members[1].route.help.front() &&
              plan.members[1].route.orders.front().expected.size() == 1 &&
              plan.members[1].route.orders.front().expected.front().credits == 0 &&
              plan.members[1].route.orders.front().expected.front().quest == FIRST_QUEST,
          "help order: the member without needs seeks the stop's kills, with no credit");
    Check(!plan.route.orders.empty() && Near(plan.members[0].route.worth, plan.route.worth) &&
              plan.members[1].route.worth == 0.0f,
          "help order: the worth is the holder's");

    // WS13b: a member held from quests by a test (Situation::questsHeld, noquest) lists none: it helps where it holds
    // the quest itself
    std::vector<Bot> held = {MakeBot(world, 11, 10, 1, {Slot(FIRST_QUEST)}),
                             MakeBot(world, 12, 10, 1, {Slot(FIRST_QUEST)})};
    held[1].situation.questsHeld = true;
    std::vector<GroupRoute::Member> const heldMembers = MembersOf(world, held);
    GroupRoute::Plan const heldPlan = GroupRoute::Build(world.graph, *world.targets, heldMembers);
    Check(!heldPlan.route.orders.empty() && !heldPlan.members[0].route.help.front() &&
              heldPlan.members[1].route.help.front() && heldPlan.members[1].route.worth == 0.0f,
          "help order: a member held from quests lists none and helps");
}

// Planner-5 PY18a: a sick member's share is safe only by its own visits (mutants: any sick member marks every share,
// the help test dropped). The sick member's hand-in is at node 3, the mate's wolves are at node 2
void SickShare()
{
    World world;
    for (std::uint32_t id = 1; id <= 3; ++id)
    {
        world.Node(id, 300.0f * static_cast<float>(id - 1));
        if (id > 1)
            world.Link(id - 1, id);
    }
    world.Spawn(2, FIRST_CREATURE, 8);
    world.Npc(3, FIRST_NPC);
    world.Quest(FIRST_QUEST, 2, {{FIRST_CREATURE, 6}}, FIRST_NPC, FIRST_NPC);
    world.Quest(FIRST_QUEST + 1, 2, {{FIRST_CREATURE, 6}}, FIRST_NPC, FIRST_NPC);
    Check(world.Plant(), "sick share: the graph plants");
    QuestSlot done = Slot(FIRST_QUEST + 1, 6);
    done.state = QuestPlan::SLOT_COMPLETE;
    auto const plan = [&world, &done](std::vector<QuestSlot> mate)
    {
        std::vector<Bot> bots = {MakeBot(world, 11, 14, 1, {done}), MakeBot(world, 12, 14, 1, std::move(mate))};
        for (Bot& bot : bots)
            bot.snapshot.takeable.clear();
        bots[0].situation.sickSafePlace = [](std::uint32_t, float, float, std::uint32_t, std::uint32_t)
        { return true; };
        std::vector<GroupRoute::Member> const members = MembersOf(world, bots);
        return GroupRoute::Build(world.graph, *world.targets, members);
    };
    GroupRoute::Plan const beside = plan({Slot(FIRST_QUEST)});
    Check(beside.members.size() == 2 && !beside.members[0].safeVisits && !beside.members[1].safeVisits &&
              !beside.route.safeVisits &&
              std::find(beside.members[0].route.help.begin(), beside.members[0].route.help.end(), true) !=
                  beside.members[0].route.help.end(),
          "sick share (PY18a): a sick member beside a mate's field helps there, so its share is unsafe: " +
              OrdersText(beside.route));
    GroupRoute::Plan const alone = plan({});
    Check(alone.members.size() == 2 && !alone.members[0].route.orders.empty() && alone.members[0].safeVisits &&
              !alone.members[1].safeVisits,
          "sick share (PY18a): only its own safe hand-in is a safe share: " + OrdersText(alone.route));
}

// Groups and guilds WS20f3 (WS.84): a help order at a stop with no kill for the helper seeks nothing. A share that
// seeks nothing at any stop is no order (the member answers no option, which asks the plan anew) and the group goes on
// with the member that has work; a share with one stop to help keeps every stop. The holder's complete quest is handed
// in at node 3, its open one's wolves are at node 2; the helper holds nothing and may take nothing
void HelpNothing()
{
    World world;
    for (std::uint32_t id = 1; id <= 3; ++id)
    {
        world.Node(id, 300.0f * static_cast<float>(id - 1));
        if (id > 1)
            world.Link(id - 1, id);
    }
    world.Spawn(2, FIRST_CREATURE, 8);
    world.Npc(3, FIRST_NPC);
    world.Quest(FIRST_QUEST, 2, {{FIRST_CREATURE, 6}}, FIRST_NPC, FIRST_NPC);
    world.Quest(FIRST_QUEST + 1, 2, {{FIRST_CREATURE, 6}}, FIRST_NPC, FIRST_NPC);
    Check(world.Plant(), "help nothing: the graph plants");
    QuestSlot done = Slot(FIRST_QUEST + 1, 6);
    done.state = QuestPlan::SLOT_COMPLETE;
    auto const plan = [&world](std::vector<QuestSlot> log)
    {
        std::vector<Bot> bots = {MakeBot(world, 11, 10, 1, std::move(log)), MakeBot(world, 12, 10, 1, {})};
        for (Bot& bot : bots)
            bot.snapshot.takeable.clear();
        std::vector<GroupRoute::Member> const members = MembersOf(world, bots);
        return GroupRoute::Build(world.graph, *world.targets, members);
    };
    GroupRoute::Plan const handIn = plan({done});
    std::string along;
    bool const goes = !handIn.route.orders.empty() && handIn.members.size() == 2 &&
                      !handIn.members[0].route.orders.empty() && handIn.members[1].route.orders.size() == 1 &&
                      handIn.members[1].route.orders[0].stop == QuestStopKind::Far &&
                      handIn.members[1].route.orders[0].word == QuestOrderWord::Way &&
                      handIn.members[1].route.orders[0].end == QuestOrderEnd::Arrived &&
                      handIn.members[1].route.orders[0].node == handIn.route.orders.front().node &&
                      handIn.members[1].route.orders[0].expected.empty() && handIn.members[1].route.idle &&
                      !GroupRoute::NoPlan(handIn) && Covers(handIn, along);
    Check(goes,
          "help nothing (WSL3g-fix): a mate's hand-in alone is the helper's way to the group's stop, one far "
          "order that ends on arrival, and the group goes on (mutant: the share emptied, WS20f3) " +
              along);
    GroupRoute::Plan const mixed = plan({Slot(FIRST_QUEST), done});
    std::string why;
    bool const helps = mixed.members.size() == 2 &&
                       std::any_of(mixed.members[1].route.orders.begin(), mixed.members[1].route.orders.end(),
                                   [](QuestOrder const& order) { return !order.expected.empty(); }) &&
                       std::any_of(mixed.members[1].route.orders.begin(), mixed.members[1].route.orders.end(),
                                   [](QuestOrder const& order) { return order.expected.empty(); });
    Check(helps && Covers(mixed, why) && mixed.members[1].route.orders.size() == mixed.route.orders.size(),
          "help nothing: a share with a stop to help keeps every stop, the hand-in's too (mutant: each order that "
          "seeks nothing dropped) " +
              why);
}

// Groups and guilds WS17b (WS.48): the held stop. Two members at node 1 of a line, wolves 300 yd east at node 2 and
// boars 900 yd east at node 4: the free plan begins at the wolves; held at the boars, whatever its word, it begins
// there while their quest lists them; a node without work holds nothing, nor do boars whose quest is done; a group of
// one never reads it
void HeldStops()
{
    World world;
    for (std::uint32_t id = 1; id <= 4; ++id)
    {
        world.Node(id, 300.0f * static_cast<float>(id - 1));
        if (id > 1)
            world.Link(id - 1, id);
    }
    world.Spawn(2, FIRST_CREATURE, 8);
    world.Spawn(4, FIRST_CREATURE + 1, 8);
    world.Npc(1, FIRST_NPC);
    world.Quest(FIRST_QUEST, 2, {{FIRST_CREATURE, 6}}, FIRST_NPC, FIRST_NPC);
    world.Quest(FIRST_QUEST + 1, 2, {{FIRST_CREATURE + 1, 6}}, FIRST_NPC, FIRST_NPC);
    Check(world.Plant(), "held stop: the graph plants");
    auto const pairOf = [&world](std::uint16_t boarsDone)
    {
        return std::vector<Bot>{MakeBot(world, 11, 10, 1, {Slot(FIRST_QUEST), Slot(FIRST_QUEST + 1, boarsDone)}),
                                MakeBot(world, 12, 10, 1, {Slot(FIRST_QUEST), Slot(FIRST_QUEST + 1, boarsDone)})};
    };
    UnderWay const atBoars{QuestOrderWord::Field, 4};
    auto const build = [&world](std::vector<Bot> const& bots, UnderWay const& held)
    { return GroupRoute::Build(world.graph, *world.targets, MembersOf(world, bots), {}, nullptr, true, held); };
    std::vector<Bot> const open = pairOf(0);
    GroupRoute::Plan const free = build(open, {});
    GroupRoute::Plan const held = build(open, atBoars);
    GroupRoute::Plan const worded = build(open, {QuestOrderWord::HandIn, 4});
    std::string why;
    Check(!free.route.orders.empty() && free.route.orders.front().node == 2 && !held.route.orders.empty() &&
              held.route.orders.front().node == 4 && !worded.route.orders.empty() &&
              worded.route.orders.front().node == 4 && Covers(held, why),
          "held stop: the free plan begins at the wolves, the held one at the boars, whatever word is held "
          "(mutant: Build drops `held`): " +
              OrdersText(free.route) + " / " + OrdersText(held.route) + " " + why);
    GroupRoute::Plan const nowhere = build(open, {QuestOrderWord::Field, 3});
    std::vector<Bot> const done = pairOf(6);
    GroupRoute::Plan const doneFree = build(done, {});
    GroupRoute::Plan const doneHeld = build(done, atBoars);
    Check(SameRoute(nowhere.route, free.route) && SameRoute(doneHeld.route, doneFree.route) &&
              !doneHeld.route.orders.empty() && doneHeld.route.orders.front().node == 2,
          "held stop: a node without work, or boars whose quest is done, hold nothing: the free plan");
    std::vector<Bot> const one = {open.front()};
    GroupRoute::Plan const oneFree = build(one, {});
    GroupRoute::Plan const oneHeld = build(one, atBoars);
    Check(SameRoute(oneHeld.route, oneFree.route) && !oneHeld.route.orders.empty() &&
              oneHeld.route.orders.front().node == 2,
          "held stop: a group of one never reads it: " + OrdersText(oneHeld.route));
}

// --- Groups-guilds WS18f (WS.55, WS.65, WS.66): the service stop and the far stop of the group's one plan

constexpr std::uint32_t VENDOR = 3001;
constexpr std::uint16_t SELL = Goals::ErrandBit(WorldTravel::ErrandKind::Sell);
constexpr std::uint16_t REPAIR = Goals::ErrandBit(WorldTravel::ErrandKind::Repair);
constexpr std::uint16_t SHOP = Goals::ErrandBit(WorldTravel::ErrandKind::Shop);

WorldTravel::WantedService ServiceAt(WorldTravel::ErrandKind kind, std::uint32_t entry, Place const& at)
{
    WorldTravel::WantedService service;
    service.Kind = kind;
    service.Entry = entry;
    service.Place = {at.map, at.x, at.y, at.z};
    return service;
}

void FullBags(Bot& bot)
{
    bot.snapshot.bagSlots = 16;
    bot.snapshot.bagFree = 0;
    bot.situation.bags.sellableSlots = 6;
}

void Broken(Bot& bot)
{
    bot.snapshot.brokenItems = 3;
    bot.snapshot.lowestDurabilityPercent = 0;
    bot.snapshot.repairCheapest = 500;
    bot.snapshot.money = 1000000;
}

// Every member's figure (QuestGroupRules reads worth, minutes, idle) is the other plan's
bool SameFigures(GroupRoute::Plan const& a, GroupRoute::Plan const& b)
{
    if (a.members.size() != b.members.size())
        return false;
    for (std::size_t m = 0; m < a.members.size(); ++m)
    {
        GroupRoute::MemberRoute const& x = a.members[m].route;
        GroupRoute::MemberRoute const& y = b.members[m].route;
        if (x.worth != y.worth || x.minutes != y.minutes || x.idle != y.idle)
            return false;
    }
    return true;
}

// The plan's orders after its service stop are the plan's without one
bool ServiceFirst(GroupRoute::Plan const& plan, GroupRoute::Plan const& bare)
{
    std::vector<QuestOrder> const& orders = plan.route.orders;
    if (orders.empty() || orders.front().stop != QuestStopKind::Service || orders.front().node ||
        orders.front().word != QuestOrderWord::Way ||
        std::any_of(orders.begin() + 1, orders.end(),
                    [](QuestOrder const& order) { return order.stop == QuestStopKind::Service; }))
        return false;
    return SameOrders(std::vector<QuestOrder>(orders.begin() + 1, orders.end()), bare.route.orders);
}

// Three members with wolves to kill at node 2: member 0's bags press, member 1's repair presses, member 2 has nothing
// due. Vendor 3001 at node 3 sells and repairs, vendor 3002 beside the start only sells. The stop is the one place that
// serves both due errands, first, a way with no node; each member's errands there are its own, the third waits; every
// member's figure is the plan's without it. A wanted need rides on it and lists none; a group of one never has one
void ServiceStops()
{
    World world;
    world.Node(1, 0.0f);
    world.Node(2, 300.0f);
    world.Node(3, 600.0f);
    world.Link(1, 2);
    world.Link(2, 3);
    world.Spawn(2, FIRST_CREATURE, 8);
    world.Npc(3, FIRST_NPC);
    world.Quest(FIRST_QUEST, 2, {{FIRST_CREATURE, 6}}, FIRST_NPC, FIRST_NPC);
    Check(world.Plant(), "service stop: the graph plants");
    using WorldTravel::ErrandKind;
    Place const town = world.PlaceOf(3);
    Place const stall{MAP, 20.0f, 0.0f, 0.0f};
    std::vector<WorldTravel::WantedService> const both = {
        ServiceAt(ErrandKind::Sell, VENDOR, town), ServiceAt(ErrandKind::Repair, VENDOR, town),
        ServiceAt(ErrandKind::Shop, VENDOR, town), ServiceAt(ErrandKind::Sell, VENDOR + 1, stall)};
    std::vector<Bot> calm;
    for (std::uint64_t guid = 11; guid <= 13; ++guid)
        calm.push_back(MakeBot(world, guid, 10, 1, {Slot(FIRST_QUEST)}));
    std::vector<Bot> bots = calm;
    FullBags(bots[0]);
    Broken(bots[1]);
    std::vector<Bot> placed = bots;
    for (Bot& bot : placed)
        bot.situation.servicePlaces = both;
    Check(Goals::GroupErrandsOf(placed[0].snapshot, placed[0].situation).due == SELL &&
              Goals::GroupErrandsOf(placed[1].snapshot, placed[1].situation).due == REPAIR &&
              Goals::GroupErrandsOf(placed[2].snapshot, placed[2].situation).due == 0,
          "service stop: the fixture's bags press for member 0, the repair for member 1, nothing for member 2");
    auto const build = [&world](std::vector<Bot> const& group)
    { return GroupRoute::Build(world.graph, *world.targets, MembersOf(world, group)); };
    GroupRoute::Plan const bare = build(bots);
    GroupRoute::Plan const plan = build(placed);
    std::string why;
    bool const listed = ServiceFirst(plan, bare);
    QuestOrder const* const stop = listed ? &plan.route.orders.front() : nullptr;
    Check(listed && stop->x == town.x && stop->services == (SELL | REPAIR) &&
              Near(plan.route.minutes, bare.route.minutes + stop->walkMinutes + Goals::VISIT_MINUTES) &&
              Covers(plan, why),
          "service stop: the place serving both due errands is the first stop, a way before the plan's of before "
          "(mutant: the stall nearer the start): " +
              OrdersText(plan.route) + " " + why);
    Check(listed && plan.members[0].route.orders.front().services == SELL &&
              plan.members[1].route.orders.front().services == REPAIR &&
              plan.members[2].route.orders.front().services == 0 && !plan.members[0].route.help.front() &&
              !plan.members[1].route.help.front() && plan.members[2].route.help.front(),
          "service stop: each member's errands are its own there, the member with none waits");
    Check(listed && plan.members[2].route.orders.front().end == QuestOrderEnd::Time &&
              plan.members[0].route.orders.front().end == QuestOrderEnd::Arrived &&
              plan.members[0].route.orders.front().serviceEntry == VENDOR,
          "service stop (WS18g): the waiting member's order ends by its stay, not on arrival; the stop names its "
          "vendor (mutant: the waiting order ends on arrival and the member walks on alone)");
    Check(SameFigures(plan, bare), "service stop: no member's figure moves (WS.57: help is no lost time)");
    // Member 0 knows only the stall: it serves member 0's sale; the repair waits for a later plan
    std::vector<Bot> stallOnly = bots;
    stallOnly[0].situation.servicePlaces = {both.back()};
    GroupRoute::Plan const atStall = build(stallOnly);
    Check(ServiceFirst(atStall, bare) && atStall.route.orders.front().x == stall.x &&
              atStall.members[0].route.orders.front().services == SELL &&
              atStall.members[1].route.orders.front().services == 0 && SameFigures(atStall, bare),
          "service stop: a place serves only the members whose own places hold it: " + OrdersText(atStall.route));
    // A wanted stock rides on the stop made anyway, and alone lists none
    std::vector<Bot> riding = placed;
    riding[2].situation.stockWanted = 1;
    GroupRoute::Plan const ride = build(riding);
    std::vector<Bot> wantedOnly = calm;
    for (Bot& bot : wantedOnly)
        bot.situation.servicePlaces = both;
    wantedOnly[2].situation.stockWanted = 1;
    GroupRoute::Plan const calmPlan = build(calm);
    Check(ServiceFirst(ride, bare) && ride.members[2].route.orders.front().services == SHOP &&
              SameRoute(build(wantedOnly).route, calmPlan.route),
          "service stop: a wanted need rides on a stop, never lists one");
    std::vector<Bot> const one = {placed[0]};
    std::vector<Bot> const oneBare = {bots[0]};
    Check(SameRoute(build(one).route, build(oneBare).route),
          "service stop: a group of one is the bot's own route, its errands its own planner's");
    // Planner-7 PX1: the waiting member's way is refused: the vendor is reported, and the next plan leaves it out
    using GoalApply::FailOfEnd;
    using GoalApply::FailOfOutcome;
    using GoalApply::WaitingShareFailed;
    bool reports = listed;
    if (listed)
    {
        QuestOrder const& waiting = plan.members[2].route.orders.front();
        reports = WaitingShareFailed(waiting, FailOfOutcome(StatusEnd::Outcome::Danger)) == VENDOR &&
                  WaitingShareFailed(waiting, FailOfEnd(QuestOrderEnd::Time, false)) == VENDOR &&
                  !WaitingShareFailed(waiting, FailOfOutcome(StatusEnd::Outcome::Interrupted)) &&
                  !WaitingShareFailed(waiting, FailOfEnd(QuestOrderEnd::Time, true)) &&
                  !WaitingShareFailed(plan.members[0].route.orders.front(), FailOfOutcome(StatusEnd::Outcome::Danger));
    }
    Check(reports,
          "service stop (PX1): a waiting share that fails reports its vendor, a take-over, a stay that passed and a "
          "member with errands none (mutants: the node reported, a take-over counted)");
    std::vector<Bot> without = placed;
    for (Bot& bot : without)
        std::erase_if(bot.situation.servicePlaces,
                      [](WorldTravel::WantedService const& place) { return place.Entry == VENDOR; });
    GroupRoute::Plan const next = build(without);
    Check(std::none_of(next.route.orders.begin(), next.route.orders.end(),
                       [](QuestOrder const& order) { return order.serviceEntry == VENDOR; }),
          "service stop (PX1): the next plan has no stop at the place reported: " + OrdersText(next.route));
}

// CN.71: the wolves' stop (node 2) stands and member 2's lesson is due. The trainer at node 3 is no stop while the
// group's route begins at the held stop, and the first one when it does not; a due sale lists its vendor either way.
// While the lesson waits it does not weigh in the choice of the place, and rides on a stop that serves it too
void LessonsWaitForStop()
{
    World world;
    world.Node(1, 0.0f);
    world.Node(2, 300.0f);
    world.Node(3, 600.0f);
    world.Link(1, 2);
    world.Link(2, 3);
    world.Spawn(2, FIRST_CREATURE, 8);
    world.Npc(3, FIRST_NPC);
    world.Quest(FIRST_QUEST, 2, {{FIRST_CREATURE, 6}}, FIRST_NPC, FIRST_NPC);
    Check(world.Plant(), "lesson: the graph plants");
    using WorldTravel::ErrandKind;
    constexpr std::uint16_t TRAIN = Goals::ErrandBit(ErrandKind::Train);
    constexpr std::uint32_t TRAINER = VENDOR + 1;
    Place const town = world.PlaceOf(3);
    Place const stall{MAP, 20.0f, 0.0f, 0.0f};
    std::vector<Bot> bare;
    for (std::uint64_t guid = 11; guid <= 13; ++guid)
        bare.push_back(MakeBot(world, guid, 10, 1, {Slot(FIRST_QUEST)}));
    auto const build = [&world](std::vector<Bot> const& group, UnderWay const& held)
    {
        return GroupRoute::Build(world.graph, *world.targets, MembersOf(world, group), {}, nullptr, true, held)
            .route.orders;
    };
    auto const visits = [](std::vector<QuestOrder> const& orders, std::uint32_t entry, bool urgent)
    {
        return orders.size() > 1 && orders.front().stop == QuestStopKind::Service &&
               orders.front().serviceEntry == entry && orders.front().urgent == urgent;
    };
    UnderWay const wolves{QuestOrderWord::Field, 2};
    UnderWay const over{QuestOrderWord::Field, 3};
    std::vector<QuestOrder> const plain = build(bare, wolves);
    std::vector<Bot> lesson = bare;
    lesson[2].situation.training.due = true;
    for (Bot& bot : lesson)
        bot.situation.servicePlaces = {ServiceAt(ErrandKind::Train, TRAINER, town),
                                       ServiceAt(ErrandKind::Sell, VENDOR, stall)};
    std::vector<QuestOrder> const waits = build(lesson, wolves);
    Check(!plain.empty() && plain.front().node == 2 && SameOrders(waits, plain),
          "lesson (CN.71): the group's stop stands, so a due lesson lists no visit (mutant: it is due always)");
    Check(visits(build(lesson, {}), TRAINER, false) && visits(build(lesson, over), TRAINER, false),
          "lesson (CN.71): with no stop held, or one the route does not begin with, the visit is first and not urgent");
    std::vector<Bot> both = lesson;
    both[1].situation.training.due = true;
    FullBags(both[0]);
    Check(visits(build(both, wolves), VENDOR, true) && visits(build(both, {}), TRAINER, false),
          "lesson (CN.71): the due sale's vendor is the stop's visit, urgent, though the trainer serves two (mutant: "
          "the lessons weigh in the choice)");
    std::vector<Bot> atVendor = both;
    for (Bot& bot : atVendor)
        bot.situation.servicePlaces.push_back(ServiceAt(ErrandKind::Train, VENDOR, stall));
    GroupRoute::Plan const rides =
        GroupRoute::Build(world.graph, *world.targets, MembersOf(world, atVendor), {}, nullptr, true, wolves);
    Check(visits(rides.route.orders, VENDOR, true) && rides.members[0].route.orders.front().services == SELL &&
              rides.members[2].route.orders.front().services == TRAIN && rides.members[2].route.orders.front().urgent,
          "lesson (CN.71): a waiting lesson rides on an urgent visit that serves it too");
    // PR2: the places are only the trainers that sell the lesson (NeedBridge::DropUnsoldLessons)
    constexpr std::uint8_t CLS = 8;
    constexpr std::uint32_t OTHER_TRAINER = TRAINER + 1000;
    UpkeepIndex index;
    Planner::UpkeepTrainer seller;
    seller.key = 1;
    seller.kind = Planner::TrainerKind::Class;
    seller.requirement = CLS;
    seller.entries = {TRAINER};
    Planner::UpkeepTrainer other = seller;
    other.key = 2;
    other.entries = {OTHER_TRAINER};
    index.trainers = {other, seller};
    auto const sold = [&](std::vector<WorldTravel::WantedService> const& places)
    {
        std::vector<Bot> members = lesson;
        for (Bot& bot : members)
        {
            bot.situation.servicePlaces = places;
            NeedBridge::DropUnsoldLessons(bot.situation, index, CLS, {seller.key, 0});
        }
        return build(members, {});
    };
    Check(
        visits(sold({ServiceAt(ErrandKind::Train, OTHER_TRAINER, stall), ServiceAt(ErrandKind::Train, TRAINER, town)}),
               TRAINER, false),
        "lesson (PR2): of two trainers of the class the group goes to the one that sells the lesson");
    Check(SameOrders(sold({ServiceAt(ErrandKind::Train, OTHER_TRAINER, stall)}), build(bare, {})),
          "lesson (PR2): none near sells it, so no visit (mutant: any trainer of the class)");
    // A wanted sale that rides on a lesson's visit makes it no urgent one
    std::vector<Bot> wanted = lesson;
    wanted[0].situation.stockWanted = 1;
    wanted[0].situation.servicePlaces.push_back(ServiceAt(ErrandKind::Shop, TRAINER, town));
    GroupRoute::Plan const along = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, wanted));
    Check(visits(along.route.orders, TRAINER, false) && along.members[0].route.orders.front().services == SHOP,
          "lesson (CN.71): a wanted errand that rides on a lesson's visit does not make it urgent");
}

// The far stop: the members at node 1 hold a quest whose wolves are far east (node 2, beyond each step's bound), its
// giver there; nothing near. With the far lane the area is spent and the best move is the plan's route, its first
// order the far stop at the slow member's walk from the start (as its own far lane prices it); no far route stays
// beside it. A quest worked near (node 3) keeps the group there; a group of one keeps its own far routes
// PQ15: the board is written before the member's job finds its needs, so it reads the dues of the member's last plan,
// until the lesson is taken
void LastPlanDues()
{
    using WorldTravel::ErrandKind;
    Goals::GoalPlan plan;
    plan.trainingDue = true;
    plan.ridingDue = true;
    plan.trainingWanted = true;
    plan.stockWanted = 1;
    std::uint16_t const train = Goals::ErrandBit(ErrandKind::Train);
    std::uint16_t const ride = Goals::ErrandBit(ErrandKind::Ride);
    auto const errands = [](Goals::GoalPlan const* last, std::uint32_t trainedMs, std::uint32_t riddenMs)
    {
        Goals::Situation situation;
        Goals::CarryDues(last, 1000, trainedMs, riddenMs, situation);
        return Goals::GroupErrandsOf(Snapshot{}, situation);
    };
    Goals::GroupErrands const last = errands(&plan, 0, 0);
    Check((last.due & (train | ride)) == (train | ride) && (last.wanted & Goals::ErrandBit(ErrandKind::Shop)),
          "dues: the last plan's training, riding and stock reach the board");
    Goals::GroupErrands const trained = errands(&plan, 1500, 0);
    Check(!((trained.due | trained.wanted) & train) && (trained.due & ride),
          "dues: a lesson taken since the plan's snapshot is due no more, the riding still is");
    Check(!(errands(&plan, 0, 1500).due & ride), "dues: a riding skill learnt is due no more");
    Check((errands(&plan, 500, 0).due & train),
          "dues: a lesson before the plan's snapshot does not hide the plan's due");
    plan.trainingDue = false;
    plan.ridingDue = false;
    Check(!(errands(&plan, 0, 0).due & (train | ride)) && !(errands(nullptr, 0, 0).due & (train | ride)),
          "dues: nothing due without a plan that found it");
}

void FarStop()
{
    World world;
    world.Node(1, 0.0f);
    world.Node(3, 150.0f);
    world.Node(2, 12000.0f);
    world.Link(1, 3);
    world.Link(3, 2);
    world.Spawn(2, FIRST_CREATURE, 8);
    world.Spawn(3, FIRST_CREATURE + 1, 8);
    world.Npc(2, FIRST_NPC);
    world.Quest(FIRST_QUEST, 2, {{FIRST_CREATURE, 4}}, FIRST_NPC, FIRST_NPC);
    world.Quest(FIRST_QUEST + 1, 2, {{FIRST_CREATURE + 1, 4}}, FIRST_NPC, FIRST_NPC);
    Check(world.Plant(), "far stop: the graph plants");
    GoalRoute::Depth depth;
    depth.farPlaces = 2;
    depth.zones = &*world.zones;
    depth.taste = &FarTaste::FIRST_NUMBERS;
    auto const pair = [&world](std::vector<QuestSlot> const& log)
    {
        std::vector<Bot> bots = {MakeBot(world, 11, 10, 1, log), MakeBot(world, 12, 10, 1, log, RUN_SPEED / 2.0f)};
        for (Bot& bot : bots)
            bot.snapshot.zone = ZONE_WEST;
        return bots;
    };
    std::vector<Bot> const spent = pair({Slot(FIRST_QUEST)});
    std::vector<GroupRoute::Member> const members = MembersOf(world, spent);
    GroupRoute::Plan const plan = GroupRoute::Build(world.graph, *world.targets, members, depth);
    GroupRoute::Plan const today = GroupRoute::Build(world.graph, *world.targets, members);
    Goals::RoutePlan const slow = GoalRoute::Build(world.graph, *world.targets, members[1].search, spent[1].snapshot,
                                                   spent[1].context, spent[1].situation, {}, nullptr, depth);
    auto const slowFar = std::find_if(slow.farRoutes.begin(), slow.farRoutes.end(), [](Goals::RoutePlan const& route)
                                      { return !route.orders.empty() && route.orders.front().node == 2; });
    std::string why;
    bool const far = !plan.route.orders.empty() && plan.route.orders.front().stop == QuestStopKind::Far &&
                     plan.route.orders.front().node == 2;
    Check(far && plan.route.farRoutes.empty() && plan.route.move.perMinute > 0.0f && Covers(plan, why) &&
              std::all_of(plan.members.begin(), plan.members.end(),
                          [](GroupRoute::MemberShare const& share) { return share.farShares.empty(); }),
          "far stop: the spent area's plan is the best move, its first order the far stop, no far route beside it: " +
              OrdersText(plan.route) + " " + why);
    Check(far && slowFar != slow.farRoutes.end() &&
              Near(plan.route.orders.front().walkMinutes, slowFar->orders.front().walkMinutes),
          "far stop: its walk is the slow member's from the group's start, as its own far lane prices it");
    Check(today.route.orders.empty() && today.route.farRoutes.empty(),
          "far stop: without the far lane (the board's depth today) the spent group has no route");
    std::vector<Bot> const working = pair({Slot(FIRST_QUEST), Slot(FIRST_QUEST + 1)});
    GroupRoute::Plan const near = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, working), depth);
    Check(!near.route.orders.empty() && near.route.orders.front().node == 3 && near.route.farRoutes.empty() &&
              std::none_of(near.route.orders.begin(), near.route.orders.end(),
                           [](QuestOrder const& order) { return order.stop != QuestStopKind::Quest; }),
          "far stop: work near keeps the group in its area: " + OrdersText(near.route));
    // WS18h-c: a member's test constraint nearspent (Situation::nearSpent) reads the near route as spent: the far stop
    std::vector<Bot> testSpent = pair({Slot(FIRST_QUEST), Slot(FIRST_QUEST + 1)});
    testSpent[1].situation.nearSpent = true;
    GroupRoute::Plan const forced = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, testSpent), depth);
    Check(!forced.route.orders.empty() && forced.route.orders.front().stop == QuestStopKind::Far &&
              forced.route.orders.front().node == 2,
          "far stop: a member's nearspent takes the far stop though work is near: " + OrdersText(forced.route));
    // WS18h: the held far stop stays the plan's first stop while a member is short of it, though work near appeared
    // on the way (a plan asked from mid-way); one the far lane no longer offers is the held order itself
    if (far)
    {
        QuestOrder const heldOrder = plan.route.orders.front();
        UnderWay const heldStop{heldOrder.word, heldOrder.node};
        GroupRoute::Plan const kept = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, working), depth,
                                                        nullptr, true, heldStop, &heldOrder);
        QuestOrder gone = heldOrder;
        gone.node = 4242;
        GroupRoute::Plan const copied = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, working), depth,
                                                          nullptr, true, {gone.word, gone.node}, &gone);
        Check(!kept.route.orders.empty() && kept.route.orders.front().node == 2 &&
                  kept.route.orders.front().stop == QuestStopKind::Far && kept.route.farRoutes.empty() &&
                  !copied.route.orders.empty() && copied.route.orders.size() == 1 &&
                  copied.route.orders.front().node == 4242 && copied.route.orders.front().stop == QuestStopKind::Far &&
                  copied.members.size() == 2,
              "far stop: a held far stop leads the plan from mid-way (mutant: the near work's stop first): " +
                  OrdersText(kept.route));
    }
    std::vector<Bot> const single = {spent[1]};
    GroupRoute::Plan const one = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, single), depth);
    Check(SameRoute(one.route, slow) && !one.route.farRoutes.empty(),
          "far stop: a group of one keeps its own far routes, its own planner's choice");
}

// Groups-2 GR2 (GR.4): the far move against the near route, the lone bot's comparison
// (GroupRoute::Detail::FarBeatsNear) over any figures: far by more than the replan margin, equal stays, the near
// minutes at least MIN_OPTION_MINUTES, a figure that is not finite never moves, monotone in both figures
void FarRule()
{
    using GroupRoute::Detail::FarBeatsNear;
    float const margin = Goals::REPLAN_MARGIN;
    Check(!FarBeatsNear(1.0f, 2.0f, 0.5f * (1.0f + margin)) &&
              FarBeatsNear(1.0f, 2.0f, std::nextafter(0.5f * (1.0f + margin), 1.0f)) && !FarBeatsNear(1.0f, 2.0f, 0.6f),
          "far rule: a far move equal to the near rate times the margin stays near, one above it moves");
    Check(FarBeatsNear(0.5f, 0.0f, 1.3f) == FarBeatsNear(0.5f, Goals::MIN_OPTION_MINUTES, 1.3f) &&
              FarBeatsNear(0.5f, 0.1f, 1.3f) && !FarBeatsNear(0.5f, 0.1f, 1.2f),
          "far rule: a near route of no minutes counts MIN_OPTION_MINUTES (mutant: worth over 0 minutes)");
    float const nan = std::numeric_limits<float>::quiet_NaN();
    float const inf = std::numeric_limits<float>::infinity();
    Check(!FarBeatsNear(nan, 2.0f, 5.0f) && !FarBeatsNear(1.0f, nan, 5.0f) && !FarBeatsNear(1.0f, 2.0f, nan) &&
              !FarBeatsNear(1.0f, inf, 5.0f) && !FarBeatsNear(1.0f, 2.0f, inf) && !FarBeatsNear(1.0f, 2.0f, 0.0f) &&
              !FarBeatsNear(0.0f, 2.0f, -1.0f) && !FarBeatsNear(1.0f, 2.0f, 5.0f, nan),
          "far rule: a figure that is not finite, or no far worth, never moves");
    Check(FarBeatsNear(0.0f, 2.0f, 0.01f) && FarBeatsNear(-1.0f, 2.0f, 0.01f),
          "far rule: a near route that earns nothing loses to any far worth");
    Check(FarBeatsNear(1.0f, 2.0f, 0.7f) == FarBeatsNear(1.0f, 2.0f, 0.7f, margin) &&
              FarBeatsNear(1.0f, 2.0f, 0.55f, 0.0f) && !FarBeatsNear(1.0f, 2.0f, 0.55f),
          "far rule: the margin is the lone bot's base REPLAN_MARGIN");
    // The lone switch (Goals::Planner) adds a break-off term, near rate x BREAK_OFF_MINUTES / far minutes; a group has
    // none: near 0.2/min, far 0.27/min over 4 minutes moves the group, the lone bot's term would keep it near
    float const nearRate = 2.0f / 10.0f;
    float const loneRequired = nearRate * (1.0f + margin) + nearRate * Goals::BREAK_OFF_MINUTES / 4.0f;
    Check(FarBeatsNear(2.0f, 10.0f, 0.27f) && !(0.27f > loneRequired),
          "far rule: the group's comparison has no break-off term (the plan's rule)");
    bool monotone = true;
    std::array<float, 7> const worths{0.0f, 0.1f, 0.5f, 1.0f, 2.5f, 7.0f, 40.0f};
    std::array<float, 6> const minutes{0.0f, 0.3f, 1.0f, 4.0f, 20.0f, 90.0f};
    std::array<float, 9> const fars{0.0f, 0.001f, 0.01f, 0.05f, 0.1f, 0.3f, 0.6f, 2.0f, 30.0f};
    for (std::size_t w = 0; w < worths.size(); ++w)
        for (std::size_t m = 0; m < minutes.size(); ++m)
            for (std::size_t f = 0; f < fars.size(); ++f)
            {
                bool const moves = FarBeatsNear(worths[w], minutes[m], fars[f]);
                if (moves && f + 1 < fars.size() && !FarBeatsNear(worths[w], minutes[m], fars[f + 1]))
                    monotone = false;
                if (!moves && w + 1 < worths.size() && FarBeatsNear(worths[w + 1], minutes[m], fars[f]))
                    monotone = false;
                if (!moves && m > 0 && FarBeatsNear(worths[w], minutes[m - 1], fars[f]))
                    monotone = false;
            }
    Check(monotone,
          "far rule: a richer far move never stays where a poorer one moved; a richer or shorter near route "
          "never moves where a poorer one stayed");
}

// Groups-2 GR2 (GR.4): the group weighs its far move. The members at node 1 hold two quests worked far east (node 2,
// beyond each step's bound, their ender there) and near work at node 3: in the poor world one quest of one spawn and
// many kills, in the rich world two quests of many spawns, their ender at node 1. The far stop leads where the far
// move's worth per minute beats the near route's by the margin, exactly where the comparison on the plan's own figures
// says, and only there
void PlantWeigh(World& world, bool richNear)
{
    world.Node(1, 0.0f);
    world.Node(3, 150.0f);
    world.Node(2, 12000.0f);
    world.Link(1, 3);
    world.Link(3, 2);
    world.Spawn(2, FIRST_CREATURE, 8);
    world.Spawn(2, FIRST_CREATURE + 2, 8);
    world.Spawn(2, FIRST_CREATURE + 3, 8);
    world.Npc(2, FIRST_NPC);
    world.Npc(1, FIRST_NPC + 1);
    world.Quest(FIRST_QUEST, 2, {{FIRST_CREATURE, 4}}, FIRST_NPC, FIRST_NPC);
    world.Quest(FIRST_QUEST + 2, 2, {{FIRST_CREATURE + 2, 4}}, FIRST_NPC, FIRST_NPC);
    world.Quest(FIRST_QUEST + 3, 2, {{FIRST_CREATURE + 3, 4}}, FIRST_NPC, FIRST_NPC);
    if (richNear)
    {
        world.Spawn(3, FIRST_CREATURE + 4, 8);
        world.Spawn(3, FIRST_CREATURE + 5, 8);
        world.Quest(FIRST_QUEST + 4, 2, {{FIRST_CREATURE + 4, 4}}, FIRST_NPC + 1, FIRST_NPC + 1);
        world.Quest(FIRST_QUEST + 5, 2, {{FIRST_CREATURE + 5, 4}}, FIRST_NPC + 1, FIRST_NPC + 1);
    }
    else
    {
        world.Spawn(3, FIRST_CREATURE + 1, 1);
        world.Quest(FIRST_QUEST + 1, 2, {{FIRST_CREATURE + 1, 16}}, FIRST_NPC + 1, FIRST_NPC + 1);
    }
}

void FarWeigh()
{
    World poorWorld;
    PlantWeigh(poorWorld, false);
    World richWorld;
    PlantWeigh(richWorld, true);
    Check(poorWorld.Plant() && richWorld.Plant(), "far weigh: the graphs plant");
    auto const depthOf = [](World const& world, bool zones)
    {
        GoalRoute::Depth depth;
        depth.farPlaces = 2;
        depth.zones = zones ? &*world.zones : nullptr;
        depth.taste = zones ? &FarTaste::FIRST_NUMBERS : nullptr;
        return depth;
    };
    GoalRoute::Depth const poorDepth = depthOf(poorWorld, true);
    GoalRoute::Depth const richDepth = depthOf(richWorld, true);
    std::vector<QuestSlot> const poorLog = {Slot(FIRST_QUEST), Slot(FIRST_QUEST + 2), Slot(FIRST_QUEST + 1)};
    std::vector<QuestSlot> const richLog = {Slot(FIRST_QUEST), Slot(FIRST_QUEST + 2), Slot(FIRST_QUEST + 4),
                                            Slot(FIRST_QUEST + 5)};
    auto const group = [](World const& world, std::vector<QuestSlot> const& log, std::uint8_t secondLevel = 10)
    {
        std::vector<Bot> bots = {MakeBot(world, 11, 10, 1, log), MakeBot(world, 12, secondLevel, 1, log)};
        for (Bot& bot : bots)
            bot.snapshot.zone = ZONE_WEST;
        return bots;
    };
    auto const build = [](World const& world, std::vector<Bot> const& bots, GoalRoute::Depth const& depth)
    { return GroupRoute::Build(world.graph, *world.targets, MembersOf(world, bots), depth); };
    auto const leadsFar = [](Goals::RoutePlan const& route)
    { return !route.orders.empty() && route.orders.front().stop == QuestStopKind::Far; };
    // The comparison's figures as the build holds them: the near route without the far lane, the far move a member's
    // nearspent takes (the best far route)
    struct Figures
    {
        float nearWorth{0.0f};
        float nearMinutes{0.0f};
        float farPerMinute{0.0f};
        bool beats{false};
    };
    auto const figures = [&](World const& world, std::vector<Bot> bots)
    {
        Figures out;
        GroupRoute::Plan const nearOnly = build(world, bots, depthOf(world, false));
        out.nearWorth = nearOnly.route.worth;
        out.nearMinutes = nearOnly.route.minutes;
        bots.front().situation.nearSpent = true;
        GroupRoute::Plan const forced = build(world, bots, depthOf(world, true));
        out.farPerMinute = leadsFar(forced.route) ? forced.route.move.perMinute : 0.0f;
        out.beats = GroupRoute::Detail::FarBeatsNear(out.nearWorth, out.nearMinutes, out.farPerMinute);
        return out;
    };
    auto const text = [](Figures const& f)
    {
        char line[128];
        std::snprintf(line, sizeof(line), "near %.2f in %.1f min, far %.3f/min", f.nearWorth, f.nearMinutes,
                      f.farPerMinute);
        return std::string(line);
    };

    std::vector<Bot> const poor = group(poorWorld, poorLog);
    Figures const poorFigures = figures(poorWorld, poor);
    GroupRoute::Plan const poorPlan = build(poorWorld, poor, poorDepth);
    std::string why;
    Check(poorFigures.nearWorth > 0.0f && poorFigures.beats && leadsFar(poorPlan.route) &&
              poorPlan.route.orders.front().node == 2 && poorPlan.route.farRoutes.empty() && Covers(poorPlan, why),
          "far weigh: near work that pays less per minute than the far move by the margin moves the group (mutant: "
          "only a spent area moves): " +
              text(poorFigures) + "; " + OrdersText(poorPlan.route) + " " + why);
    Check(SameRoute(build(poorWorld, poor, poorDepth).route, poorPlan.route),
          "far weigh: two builds of the same inputs choose alike");

    std::vector<Bot> const rich = group(richWorld, richLog);
    Figures const richFigures = figures(richWorld, rich);
    GroupRoute::Plan const richPlan = build(richWorld, rich, richDepth);
    Check(richFigures.farPerMinute > 0.0f && !richFigures.beats && !leadsFar(richPlan.route) &&
              !richPlan.route.orders.empty() && richPlan.route.orders.front().node != 2 &&
              richPlan.route.farRoutes.empty(),
          "far weigh: near work that pays more per minute than the far move keeps the group in its area: " +
              text(richFigures) + "; " + OrdersText(richPlan.route));
    std::vector<Bot> richSpent = rich;
    richSpent[1].situation.nearSpent = true;
    GroupRoute::Plan const richForced = build(richWorld, richSpent, richDepth);
    Check(leadsFar(richForced.route) && richForced.route.orders.front().node == 2,
          "far weigh: a member's nearspent still takes the far stop beside rich near work");

    // The held far stop leads whatever the comparison says, the same on every build (no flip)
    if (leadsFar(richForced.route))
    {
        QuestOrder const heldOrder = richForced.route.orders.front();
        UnderWay const heldStop{heldOrder.word, heldOrder.node};
        GroupRoute::Plan const kept = GroupRoute::Build(richWorld.graph, *richWorld.targets, MembersOf(richWorld, rich),
                                                        richDepth, nullptr, true, heldStop, &heldOrder);
        GroupRoute::Plan const keptAgain =
            GroupRoute::Build(richWorld.graph, *richWorld.targets, MembersOf(richWorld, rich), richDepth, nullptr, true,
                              heldStop, &heldOrder);
        Check(leadsFar(kept.route) && kept.route.orders.front().node == 2 && SameRoute(kept.route, keptAgain.route),
              "far weigh: a held far stop leads beside near work that pays more, on every build (mutant: the "
              "comparison decides a held stop): " +
                  OrdersText(kept.route));
    }

    // A member below the far lane's level bound keeps the group near: no far route it may not take is weighed
    std::vector<Bot> const low = group(poorWorld, poorLog, 5);
    GroupRoute::Plan const lowPlan = build(poorWorld, low, poorDepth);
    Check(!lowPlan.route.orders.empty() && !leadsFar(lowPlan.route) && lowPlan.route.orders.front().node != 2,
          "far weigh: a member below the far lane's level bound keeps the group near: " + OrdersText(lowPlan.route));

    // Without the far lane (no zones, the depth of a board that passes none) the plan is today's
    GroupRoute::Plan const today = build(poorWorld, poor, depthOf(poorWorld, false));
    GroupRoute::Plan const plain = build(poorWorld, poor, {});
    Check(!leadsFar(today.route) && SameOrders(today.route.orders, plain.route.orders),
          "far weigh: without the far lane's zones the group's plan stays near, as without far places");

    // A group of one is the bot's own route with its far routes (its own planner ranks them); twins (a pair of the
    // same bot) choose as the lone bot's comparison on its own figures, both ways
    for (bool const richNear : {false, true})
    {
        World const& world = richNear ? richWorld : poorWorld;
        GoalRoute::Depth const& depth = richNear ? richDepth : poorDepth;
        std::vector<Bot> const twins = group(world, richNear ? richLog : poorLog);
        std::vector<Bot> const single = {twins.front()};
        std::vector<GroupRoute::Member> const members = MembersOf(world, single);
        GroupRoute::Plan const one = GroupRoute::Build(world.graph, *world.targets, members, depth);
        Goals::RoutePlan const lone =
            GoalRoute::Build(world.graph, *world.targets, members.front().search, single.front().snapshot,
                             single.front().context, single.front().situation, {}, nullptr, depth);
        Goals::RoutePlan const* best = Goals::BestFarRoute(lone, HUMAN, 10);
        bool const loneMoves = best && GroupRoute::Detail::FarBeatsNear(lone.worth, lone.minutes, best->move.perMinute);
        Check(SameRoute(one.route, lone) && !one.route.farRoutes.empty() && !leadsFar(one.route),
              "far weigh: a group of one is the bot's own route, its far routes beside it");
        GroupRoute::Plan const pair = build(world, twins, depth);
        Check(best && leadsFar(pair.route) == loneMoves && loneMoves == !richNear,
              "far weigh: twins choose the far stop exactly where the lone bot's comparison does (" +
                  std::string(richNear ? "rich" : "poor") + " near): " + OrdersText(pair.route));
    }
}

// Groups-guilds WS16b (WS.40, WS.42): the danger memory. A node's fight needs are listed only when the side holds
// against its entry (EliteQuest::HoldsStrength): the bot alone, a party of one, or the group's party; the group joins
// its members' entries, the strongest per node; a member's stop is marked party where it alone would not hold. An entry
// at a node without fight needs, or none, leaves the route as it was
bool Works(Goals::RoutePlan const& route, std::uint32_t node)
{
    return std::any_of(route.orders.begin(), route.orders.end(),
                       [node](QuestOrder const& order)
                       {
                           return order.node == node &&
                                  std::any_of(
                                      order.expected.begin(), order.expected.end(), [](QuestOrderNeed const& need)
                                      { return need.quest == FIRST_QUEST && need.objective == 0 && need.credits; });
                       });
}

// Each member's party marks at the route's stops at `node`, joined: member i's bit set where one of them is marked
std::uint32_t PartyAt(GroupRoute::Plan const& plan, std::uint32_t node)
{
    std::uint32_t marks = 0;
    for (std::size_t m = 0; m < plan.members.size(); ++m)
        for (std::size_t s = 0; s < plan.route.orders.size() && s < plan.members[m].route.party.size(); ++s)
            if (plan.route.orders[s].node == node && plan.members[m].route.party[s])
                marks |= 1u << m;
    return marks;
}

std::uint32_t AllParty(GroupRoute::Plan const& plan)
{
    std::uint32_t marks = 0;
    for (QuestOrder const& order : plan.route.orders)
        marks |= PartyAt(plan, order.node);
    return marks;
}

void DangerMemory()
{
    constexpr std::uint8_t LEVEL = 10;
    constexpr std::uint32_t STRONG_WORTH = 400;  // hundredths: twice the starting worth
    World world;
    for (std::uint32_t id = 1; id <= 4; ++id)
    {
        world.Node(id, 300.0f * static_cast<float>(id - 1));
        if (id > 1)
            world.Link(id - 1, id);
    }
    world.Spawn(3, FIRST_CREATURE, 8);
    world.Npc(4, FIRST_NPC);
    world.Quest(FIRST_QUEST, 2, {{FIRST_CREATURE, 6}}, FIRST_NPC, FIRST_NPC);
    Check(world.Plant(), "danger: the graph plants");
    auto const bot = [&world](std::uint64_t guid, std::uint32_t worth, std::vector<DangerNode> danger)
    {
        Bot made = MakeBot(world, guid, LEVEL, 1, {Slot(FIRST_QUEST)});
        made.snapshot.worthHundredths = worth;
        made.situation.remembered.danger = std::move(danger);
        return made;
    };
    auto const lone = [&world](Bot const& made)
    {
        std::vector<Bot> const bots = {made};
        std::vector<GroupRoute::Member> const members = MembersOf(world, bots);
        return GoalRoute::Build(world.graph, *world.targets, members[0].search, bots[0].snapshot, bots[0].context,
                                bots[0].situation);
    };
    std::array<EliteQuest::Fighter, 1> const one{EliteQuest::Fighter{0, 100, LEVEL}};
    std::uint32_t const soloOurs = EliteQuest::FightStrength(one).Ours();
    DangerNode const above{3, soloOurs + 1, LEVEL};  // above one ordinary bot, below a pair of them

    // The invariant: an entry at a node without fight needs (the hand-in's, the empty one's) leaves every route as
    // it was, lone, as a group of one and as a pair, with no stop marked
    Bot const plain = bot(11, 0, {});
    Goals::RoutePlan const before = lone(plain);
    std::vector<Bot> const plainPair = {bot(11, 0, {}), bot(12, 0, {})};
    GroupRoute::Plan const pairBefore = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, plainPair));
    std::vector<DangerNode> const elsewhere = {{2, 9000, LEVEL}, {4, 9000, LEVEL}};
    Bot const noFight = bot(11, 0, elsewhere);
    std::vector<Bot> const noFightPair = {bot(11, 0, elsewhere), bot(12, 0, elsewhere)};
    GroupRoute::Plan const pairElsewhere =
        GroupRoute::Build(world.graph, *world.targets, MembersOf(world, noFightPair));
    GroupRoute::Plan const oneElsewhere = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, {noFight}));
    Check(Works(before, 3) && SameRoute(lone(noFight), before) && SameRoute(oneElsewhere.route, before) &&
              SameRoute(pairElsewhere.route, pairBefore.route) && !AllParty(pairBefore) && !AllParty(pairElsewhere),
          "danger: an entry at nodes without fight needs leaves the lone, one-member and pair routes as they were (" +
              OrdersText(pairElsewhere.route) + ")");

    // A lone bot below the entry does not work the node, alone or as a group of one; a stronger bot does, unmarked
    Bot const weak = bot(11, 0, {above});
    Goals::RoutePlan const weakRoute = lone(weak);
    GroupRoute::Plan const weakOne = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, {weak}));
    Bot const strong = bot(13, STRONG_WORTH, {above});
    GroupRoute::Plan const strongOne = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, {strong}));
    Check(!Works(weakRoute, 3) && SameRoute(weakOne.route, weakRoute) && Works(lone(strong), 3) &&
              Works(strongOne.route, 3) && !AllParty(strongOne),
          "danger: a lone bot below the entry does not work its node; a stronger bot works it alone, unmarked (" +
              OrdersText(weakRoute) + ")");
    // Groups-guilds WS20e (WS.83): an entry is written only where the bot unhurt does not hold, so the same bot's
    // route reads it unheld at any health: hurt, it does not work the node either
    Bot hurt = bot(11, 0, {above});
    hurt.snapshot.healthPct = 40;
    Check(!Works(lone(hurt), 3), "danger: the bot below the entry, hurt, does not work its node either");

    // A pair that holds works it and both are marked (neither alone would hold); with a stronger member only the
    // weaker is marked
    std::vector<Bot> const pair = {bot(11, 0, {above}), bot(12, 0, {})};
    GroupRoute::Plan const together = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, pair));
    std::vector<Bot> const mixed = {bot(11, 0, {above}), bot(13, STRONG_WORTH, {})};
    GroupRoute::Plan const withStrong = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, mixed));
    Check(
        Works(together.route, 3) && PartyAt(together, 3) == 3u && AllParty(together) == 3u &&
            Works(withStrong.route, 3) && PartyAt(withStrong, 3) == 1u && AllParty(withStrong) == 1u,
        "danger: a pair that holds works the node, its stop marked party for each member that alone would not hold (" +
            OrdersText(together.route) + ")");
    std::string why;
    Check(Covers(together, why) && Covers(withStrong, why), "danger: " + why);
    // Without elite quests (eliteAllowed false) the side is still the party
    GroupRoute::Plan const closed =
        GroupRoute::Build(world.graph, *world.targets, MembersOf(world, pair), {}, nullptr, false);
    Check(Works(closed.route, 3) && PartyAt(closed, 3) == 3u,
          "danger: the side is the party also where the group's elite quests are closed");

    // The join keeps the strongest entry per node, compared at the lower level: an entry above the pair from one
    // member keeps the pair from the node though the other's is weaker
    DangerNode const beyond{3, 2 * soloOurs + 1000, LEVEL};
    std::vector<Bot> const joined = {bot(11, 0, {above}), bot(12, 0, {beyond})};
    GroupRoute::Plan const kept = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, joined));
    NodeMemory memory;
    GroupRoute::Detail::JoinMemory(memory, NodeMemory{{}, {}, {}, {{3, 1634, 10}, {5, 100, 10}}});
    GroupRoute::Detail::JoinMemory(memory, NodeMemory{{}, {}, {}, {{3, 1500, 12}}});
    GroupRoute::Detail::SortMemory(memory);
    NodeMemory lower;
    GroupRoute::Detail::JoinMemory(lower, NodeMemory{{}, {}, {}, {{3, 1000, 12}}});
    GroupRoute::Detail::JoinMemory(lower, NodeMemory{{}, {}, {}, {{3, 1634, 10}}});
    GroupRoute::Detail::SortMemory(lower);
    Check(!Works(kept.route, 3) && memory.danger == std::vector<DangerNode>{{3, 1500, 12}, {5, 100, 10}} &&
              lower.danger == std::vector<DangerNode>{{3, 1634, 10}},
          "danger: the join keeps the strongest entry per node, read at the lower level");

    // The level rule: an entry judged at a lower level weighs less, one judged higher more (awareness's levelStep)
    EliteQuest::Party higherSolo = EliteQuest::FightStrength(one);
    higherSolo.level = LEVEL + 4;
    std::array<EliteQuest::Fighter, 2> const two{one.front(), one.front()};
    EliteQuest::Party const pairParty = EliteQuest::FightStrength(two);
    Check(!EliteQuest::HoldsStrength(EliteQuest::FightStrength(one), above.strength, LEVEL) &&
              EliteQuest::HoldsStrength(higherSolo, above.strength, LEVEL) &&
              EliteQuest::HoldsStrength(pairParty, above.strength, LEVEL) &&
              !EliteQuest::HoldsStrength(pairParty, above.strength, LEVEL + 5) &&
              !EliteQuest::HoldsStrength(EliteQuest::Party{}, 1, LEVEL),
          "danger: an entry is read at the side's level; an empty side holds nothing");
}

// Planner-9 PR6: bot 1503's figures (night lab30-20261225-103230): an escort at a node whose danger entry (2.35) the
// member alone (2.32) does not hold and the group does, while a mate works its own quest 2,000 yd off. That gives
// the member nothing to do, so its share's next stop was the escort, alone, again and again
void FarFromMates()
{
    constexpr std::uint8_t LEVEL = 19;
    constexpr std::uint32_t OWN = 284;  // hundredths; less the reserve it is 2.32
    constexpr std::uint32_t ELSEWHERE = FIRST_QUEST;
    constexpr std::uint32_t ESCORT = FIRST_QUEST + 1;
    constexpr std::uint32_t KILLS = FIRST_QUEST + 2;
    constexpr std::uint32_t NOBODY = FIRST_NPC + 90;  // a giver without a spawn: no take is listed
    constexpr std::uint32_t MATES = FIRST_CREATURE;
    constexpr std::uint32_t CAPTIVE = FIRST_CREATURE + 1;
    constexpr std::uint32_t EASY = FIRST_CREATURE + 2;
    World world;
    world.Node(1, 0.0f);    // kills the member holds alone
    world.Node(2, 100.0f);  // the ender
    world.Node(3, 300.0f);  // the escort
    world.Node(4, 1000.0f);
    world.Node(5, 2000.0f);  // the mate's work
    for (std::uint32_t id = 2; id <= 5; ++id)
        world.Link(id - 1, id);
    world.Spawn(3, CAPTIVE);
    world.Spawn(1, EASY, 8);
    world.Npc(2, FIRST_NPC);
    world.Spawn(5, MATES);
    for (std::uint32_t const quest : {ELSEWHERE, ESCORT, KILLS})
        world.Quest(quest, 2, {{EASY, 6}}, NOBODY, FIRST_NPC);
    for (auto const& [at, creature] : {std::pair{0, MATES}, std::pair{1, CAPTIVE}})
    {
        QuestObjective& work = world.gather.quests[static_cast<std::size_t>(at)].objectives[0];
        work.target = creature;
        work.count = 1;
        work.talk.how = TalkHow::Guard;
        work.talk.creature = creature;
    }
    Check(world.Plant(), "far mates: the graph plants");

    auto const pair = [&world](std::vector<QuestSlot> log, std::uint32_t worth)
    {
        std::vector<Bot> bots = {MakeBot(world, 11, LEVEL, 1, std::move(log)),
                                 MakeBot(world, 12, LEVEL, 5, {Slot(ELSEWHERE)})};
        bots[0].snapshot.worthHundredths = worth;
        bots[0].situation.remembered.danger = {DangerNode{3, 2350, LEVEL}};
        bots[1].snapshot.worthHundredths = OWN;
        return bots;
    };
    auto const build = [&world](std::vector<Bot> const& bots, std::uint32_t held)
    {
        UnderWay underWay;
        underWay.node = held;
        return GroupRoute::Build(world.graph, *world.targets, MembersOf(world, bots), {}, nullptr, true, underWay);
    };
    auto const works = [](std::vector<QuestOrder> const& orders, std::uint32_t quest)
    {
        return std::any_of(orders.begin(), orders.end(),
                           [quest](QuestOrder const& order)
                           {
                               return std::any_of(order.expected.begin(), order.expected.end(),
                                                  [quest](QuestOrderNeed const& need) { return need.quest == quest; });
                           });
    };

    std::vector<Bot> const apart = pair({Slot(ESCORT)}, OWN);
    std::array<EliteQuest::Fighter, 1> const self{GoalRoute::FighterOf(apart[0].snapshot)};
    std::uint32_t const strength = EliteQuest::FightStrength(self).Ours();
    GroupRoute::Plan const far = build(apart, 5);
    Check(strength >= 2310 && strength < 2350 && !far.route.orders.empty() && far.route.orders.front().node == 5 &&
              works(far.route.orders, ESCORT),
          "far mates: the group's stop is the mate's and its route goes on to the escort (" + OrdersText(far.route) +
              "), own strength " + std::to_string(strength));
    std::vector<QuestOrder> const& way = far.members[0].route.orders;
    Check(way.size() == 1 && way[0].word == QuestOrderWord::Way && way[0].node == 5 && way[0].expected.empty(),
          "far mates: a member with nothing to do at the group's stop and an escort only the group holds goes to its "
          "mates");
    Check(!far.members[0].route.idle && far.members[0].route.worth > 0.0f,
          "far mates: its figures stay the plan's, the escort's worth among them");

    // Work it holds alone goes on meanwhile; the escort's hand-in, which rests on the escort, does not
    std::vector<Bot> const busy = pair({Slot(ESCORT), Slot(KILLS)}, OWN);
    GroupRoute::Plan const other = build(busy, 5);
    std::vector<QuestOrder> const& own = other.members[0].route.orders;
    bool const handsIn =
        std::any_of(other.route.orders.begin(), other.route.orders.end(),
                    [](QuestOrder const& order)
                    {
                        return std::any_of(order.expected.begin(), order.expected.end(), [](QuestOrderNeed const& need)
                                           { return need.quest == ESCORT && need.objective == ORDER_HAND_IN; });
                    });
    Check(handsIn && works(other.route.orders, ESCORT) && works(own, KILLS) && !works(own, ESCORT),
          "far mates: the member works what it holds alone, not the escort nor its hand-in (" +
              OrdersText(other.route) + ")");

    // The invariant: a member's mark changes no other member's stops. One strong enough alone has the same route, and
    // its mate the same share
    for (std::vector<QuestSlot> const& log : {std::vector{Slot(ESCORT)}, std::vector{Slot(ESCORT), Slot(KILLS)}})
    {
        GroupRoute::Plan const weak = build(pair(log, OWN), 5);
        GroupRoute::Plan const strong = build(pair(log, 2 * OWN), 5);
        Check(SameOrders(weak.route.orders, strong.route.orders) &&
                  SameOrders(weak.members[1].route.orders, strong.members[1].route.orders) &&
                  weak.members[1].route.stops == strong.members[1].route.stops && !(AllParty(strong) & 1u) &&
                  works(strong.members[0].route.orders, ESCORT),
              "far mates: the mate's stops are the same as beside a member that holds the escort alone");
    }

    // The escort as the group's own stop is worked there, marked: the member waits for its mates at it
    GroupRoute::Plan const there = build(apart, 3);
    Check(!there.route.orders.empty() && there.route.orders.front().node == 3 && (PartyAt(there, 3) & 1u) &&
              works(there.members[0].route.orders, ESCORT),
          "far mates: the escort as the group's stop is the member's, marked party (" + OrdersText(there.route) + ")");
}

// Groups-guilds WS16d-3 (WS.41, WS.42): the partner's answer at a camp, through the ask's own chain (QuestGroupBoard's
// evaluation job, BuildMembers): each bot's own route as a group of one without its group size, the pair's shared
// plan without route moves, each with the weights its situation gives; then the one rule (QuestGroupRules::Join)
GroupRoute::Plan Evaluate(World const& world, std::vector<Bot> const& bots, bool alone)
{
    std::size_t const count = bots.size();
    std::vector<Snapshot> snapshots;
    std::vector<RouteContext> contexts;
    std::vector<Goals::Situation> situations;
    std::vector<GroupRoute::Member> members;
    snapshots.reserve(count);
    contexts.reserve(count);
    situations.reserve(count);
    for (Bot const& bot : bots)
    {
        snapshots.push_back(bot.snapshot);
        situations.push_back(bot.situation);
        situations.back().route = nullptr;
        if (alone)
            snapshots.back().groupSize = 0;
        else
            situations.back().routeMoves = false;
        contexts.push_back(bot.context);
        contexts.back().weights = Goals::RouteWeightsFor(Goals::Prepare(snapshots.back(), situations.back()));
    }
    for (std::size_t i = 0; i < count; ++i)
        members.push_back({&snapshots[i], &contexts[i], &situations[i],
                           GroupRoute::MemberSearch(world.graph, snapshots[i].route, {}, count)});
    return GroupRoute::Build(world.graph, *world.targets, members);
}

struct CampAnswer
{
    QuestGroupRules::Answer answer{QuestGroupRules::Answer::Gain};
    QuestGroupRules::Member newcomer;
    bool aloneWorks{true};  // the newcomer's own route works the camp
    bool sharedWorks{false};
    std::uint32_t party{0};  // the shared plan's party marks at the camp
    std::string orders;      // the shared route, then the newcomer's own
};

// The pair's last bot asks the first, as Ask and the evaluation job do (the members' own figures read as the second
// pass reads them: the gain is answered first either way)
CampAnswer AskAtCamp(World const& world, std::vector<Bot> const& pair, std::uint32_t camp)
{
    CampAnswer ask;
    GroupRoute::Plan const shared = Evaluate(world, pair, false);
    if (shared.members.size() != pair.size())
        return ask;
    std::vector<QuestGroupRules::Member> members(pair.size());
    for (std::size_t i = 0; i < pair.size(); ++i)
    {
        GroupRoute::Plan const own = Evaluate(world, {pair[i]}, true);
        members[i].level = pair[i].snapshot.level;
        members[i].shared = {shared.members[i].route.worth, shared.members[i].route.minutes,
                             shared.members[i].route.idle};
        if (own.members.size() == 1)
            members[i].alone = {own.members[0].route.worth, own.members[0].route.minutes};
        if (i + 1 == pair.size())
        {
            ask.aloneWorks = Works(own.route, camp);
            ask.orders = OrdersText(shared.route) + " / alone " + OrdersText(own.route);
        }
    }
    ask.newcomer = members.back();
    ask.answer = QuestGroupRules::Join(members.back(), false,
                                       std::span<QuestGroupRules::Member const>(members.data(), members.size() - 1),
                                       QuestGroupRules::Tuning{});
    ask.sharedWorks = Works(shared.route, camp);
    ask.party = PartyAt(shared, camp);
    return ask;
}

std::string FiguresText(CampAnswer const& ask)
{
    return "alone " + std::to_string(ask.newcomer.alone.Rate()) + ", shared " +
           std::to_string(ask.newcomer.shared.Rate()) + ", answer " + std::to_string(static_cast<int>(ask.answer)) +
           "; " + ask.orders;
}

// Two bots whose only work of weight is a camp each holds a danger entry for (the entry the live bots of pack-camp
// wrote at their judgement), and a light quest far off: the newcomer's own route leaves the camp, the pair's works it
// as a party stop of both, and the answer is a join. The same pair with a quest ready to hand in beside its start (the
// live fixture's quest 85, taken at a giver there): most of both figures is that hand-in, so the shared route earns a
// little less than the newcomer's own; WS18c (WS.57): a pair's bar lies below alone, so it still joins, and a little
// more of its own rate would refuse it for gain
void CampAsk()
{
    constexpr std::uint8_t LEVEL = 10;
    constexpr std::uint32_t CAMP = 3;
    constexpr std::uint32_t FAR_QUEST = FIRST_QUEST + 1;
    constexpr std::uint32_t READY_QUEST = FIRST_QUEST + 2;
    World world;
    world.Node(1, 0.0f);     // the bots' start, at the camp's edge
    world.Node(2, 40.0f);    // the giver beside it, ender of the ready quest
    world.Node(3, 120.0f);   // the camp
    world.Node(4, 600.0f);   // the camp quest's ender
    world.Node(5, -900.0f);  // the light quest far off
    world.Link(1, 2);
    world.Link(2, 3);
    world.Link(3, 4);
    world.Link(1, 5);
    world.Spawn(CAMP, FIRST_CREATURE, 8);
    world.Spawn(5, FIRST_CREATURE + 1, 4);
    world.Npc(4, FIRST_NPC);
    world.Npc(2, FIRST_NPC + 1);
    world.Npc(5, FIRST_NPC + 2);
    world.Quest(FIRST_QUEST, 2, {{FIRST_CREATURE, 6}}, FIRST_NPC, FIRST_NPC);
    world.Quest(FAR_QUEST, 1, {{FIRST_CREATURE + 1, 3}}, FIRST_NPC + 2, FIRST_NPC + 2);
    world.Quest(READY_QUEST, 4, {{FIRST_CREATURE + 3, 1}}, FIRST_NPC + 1, FIRST_NPC + 1);
    Check(world.Plant(), "camp ask: the graph plants");

    std::array<EliteQuest::Fighter, 1> const one{EliteQuest::Fighter{0, 100, LEVEL}};
    DangerNode const left{CAMP, EliteQuest::FightStrength(one).Ours() + 1, LEVEL};  // above one, below the pair
    auto const bot = [&world, &left](std::uint64_t guid, bool ready)
    {
        std::vector<QuestSlot> log = {Slot(FIRST_QUEST), Slot(FAR_QUEST)};
        if (ready)
        {
            log.push_back(Slot(READY_QUEST, 1));
            log.back().state = QuestPlan::SLOT_COMPLETE;
        }
        Bot made = MakeBot(world, guid, LEVEL, 1, std::move(log));
        made.situation.remembered.danger = {left};
        return made;
    };

    CampAnswer const camp = AskAtCamp(world, {bot(11, false), bot(12, false)}, CAMP);
    std::printf("camp ask, camp only: %s\n", FiguresText(camp).c_str());
    Check(!camp.aloneWorks && camp.sharedWorks && camp.party == 3u && camp.answer == QuestGroupRules::Answer::Join,
          "camp ask: two bots too weak alone for their camp join; the pair works it as a party stop (" +
              FiguresText(camp) + ")");

    CampAnswer const handIn = AskAtCamp(world, {bot(11, true), bot(12, true)}, CAMP);
    std::printf("camp ask, ready hand-in: %s\n", FiguresText(handIn).c_str());
    QuestGroupRules::Tuning const tuning;
    QuestGroupRules::Member richer = handIn.newcomer;
    richer.alone.worth *= 1.0f / (1.0f - QuestGroupRules::Share(tuning.PairBonusPercent)) + 0.1f;
    std::vector<QuestGroupRules::Member> asker(1);
    asker[0].level = richer.level;
    Check(handIn.answer == QuestGroupRules::Answer::Join &&
              handIn.newcomer.shared.Rate() < handIn.newcomer.alone.Rate() &&
              QuestGroupRules::Join(richer, false, asker, tuning) == QuestGroupRules::Answer::Gain,
          "camp ask: with a quest ready to hand in beside the start the pair joins a little below alone, and a "
          "newcomer earning more alone is refused for gain (" +
              FiguresText(handIn) + ")");
}

// The first walk is the slowest member's: a member at half the speed doubles it. A group walks without hearthstones
void SlowestWalk()
{
    World world;
    world.Node(1, 0.0f);
    world.Node(2, 6300.0f);
    world.Node(3, 3000.0f);
    world.Link(1, 3);
    world.Link(3, 2);
    world.Spawn(2, FIRST_CREATURE, 8);
    world.Npc(2, FIRST_NPC);
    world.Quest(FIRST_QUEST, 2, {{FIRST_CREATURE, 4}}, FIRST_NPC, FIRST_NPC);
    Check(world.Plant(), "slowest walk: the graph plants");
    GoalRoute::Depth depth;
    depth.boundMinutes = 60.0f;
    depth.horizonMinutes = 90.0f;
    std::vector<Bot> bots = {MakeBot(world, 11, 10, 1, {Slot(FIRST_QUEST)}),
                             MakeBot(world, 12, 10, 1, {Slot(FIRST_QUEST)}, RUN_SPEED / 2.0f)};
    std::vector<GroupRoute::Member> const members = MembersOf(world, bots);
    GroupRoute::Plan const plan = GroupRoute::Build(world.graph, *world.targets, members, depth);
    Goals::RoutePlan const fast = GoalRoute::Build(world.graph, *world.targets, members[0].search, bots[0].snapshot,
                                                   bots[0].context, bots[0].situation, {}, nullptr, depth);
    Goals::RoutePlan const slow = GoalRoute::Build(world.graph, *world.targets, members[1].search, bots[1].snapshot,
                                                   bots[1].context, bots[1].situation, {}, nullptr, depth);
    Check(!plan.route.orders.empty() && !fast.orders.empty() && !slow.orders.empty() && plan.slowest == 1 &&
              Near(plan.route.orders.front().walkMinutes, slow.orders.front().walkMinutes) &&
              plan.route.orders.front().walkMinutes > fast.orders.front().walkMinutes,
          "slowest walk: the group's first walk is the slower member's");
    // With a ready stone bound beside the wolves each walks home in seconds alone; together no stone counts
    for (Bot& bot : bots)
    {
        bot.snapshot.route.hasHearthstone = true;
        bot.snapshot.route.hearth = {MAP, 6300.0f, 0.0f, 0.0f};
        bot.snapshot.route.runSpeed = RUN_SPEED;
    }
    std::vector<GroupRoute::Member> const stoned = MembersOf(world, bots);
    GroupRoute::Plan const together = GroupRoute::Build(world.graph, *world.targets, stoned, depth);
    std::vector<Bot> const single = {bots[0]};
    std::vector<GroupRoute::Member> const lone = MembersOf(world, single);
    GroupRoute::Plan const one = GroupRoute::Build(world.graph, *world.targets, lone, depth);
    Check(!together.route.orders.empty() && !one.route.orders.empty() &&
              one.route.orders.front().walkMinutes < together.route.orders.front().walkMinutes,
          "slowest walk: a group of one takes its stone, a group walks");
}

// Quest 100 is shareable and quest 101 not; member 1 holds both, member 2 may take both: 100 is shared to it at once
// (its kills merged with the holder's, no take at the giver), 101 keeps its giver
void ShareTakes()
{
    World world;
    for (std::uint32_t id = 1; id <= 4; ++id)
    {
        world.Node(id, 300.0f * static_cast<float>(id - 1));
        if (id > 1)
            world.Link(id - 1, id);
    }
    world.Spawn(2, FIRST_CREATURE, 8);
    world.Spawn(3, FIRST_CREATURE + 1, 8);
    world.Npc(4, FIRST_NPC);
    world.Quest(FIRST_QUEST, 2, {{FIRST_CREATURE, 4}}, FIRST_NPC, FIRST_NPC, QuestFlag::SHAREABLE);
    world.Quest(FIRST_QUEST + 1, 2, {{FIRST_CREATURE + 1, 4}}, FIRST_NPC, FIRST_NPC);
    Check(world.Plant(), "share takes: the graph plants");
    std::vector<Bot> bots = {MakeBot(world, 11, 10, 1, {Slot(FIRST_QUEST), Slot(FIRST_QUEST + 1)}),
                             MakeBot(world, 12, 10, 1, {})};
    Check(std::binary_search(bots[1].snapshot.takeable.begin(), bots[1].snapshot.takeable.end(), FIRST_QUEST) &&
              std::binary_search(bots[1].snapshot.takeable.begin(), bots[1].snapshot.takeable.end(), FIRST_QUEST + 1),
          "share takes: the game lets member 2 take both");
    std::vector<GroupRoute::Member> const members = MembersOf(world, bots);
    GroupRoute::Plan const plan = GroupRoute::Build(world.graph, *world.targets, members);
    std::vector<GroupRoute::SharedQuest> const& shares = plan.members[1].shares;
    Check(shares.size() == 1 && shares.front().quest == FIRST_QUEST && shares.front().from == 0 &&
              plan.members[0].shares.empty(),
          "share takes: the shareable quest is shared to member 2, the other not");
    bool merged = false;
    bool takenAtGiver = false;
    for (QuestOrder const& order : plan.route.orders)
        for (QuestOrderNeed const& need : order.expected)
        {
            merged = merged || (need.quest == FIRST_QUEST && need.objective == 0 && need.members == 3);
            takenAtGiver = takenAtGiver || (need.quest == FIRST_QUEST && need.objective == ORDER_TAKE);
        }
    Check(merged && !takenAtGiver, "share takes: the shared quest's kills are both members', no take at its giver");
    // An index without the bit (an old fixture) shares nothing
    world.index.quests[0].flags = 0;
    GroupRoute::Plan const old = GroupRoute::Build(world.graph, *world.targets, members);
    Check(old.members[1].shares.empty(), "share takes: without the shareable bit nothing is shared");
}

// WS20c (WS.81): a share is a take. Quest 100 is shareable, green for the receiver (level 20, quest level 15) and
// held by member 1; the receiver's own yellow takes decide whether the share is listed: with three yellow quests
// to take it is green beside yellow (QuestLog::GreenBesideYellow) and not shared, with two it is
void ShareGreen()
{
    for (std::uint32_t yellow = 2; yellow <= 3; ++yellow)
    {
        World world;
        for (std::uint32_t id = 1; id <= 4; ++id)
        {
            world.Node(id, 300.0f * static_cast<float>(id - 1));
            if (id > 1)
                world.Link(id - 1, id);
        }
        world.Spawn(2, FIRST_CREATURE, 8);
        world.Npc(4, FIRST_NPC);
        world.Quest(FIRST_QUEST, 2, {{FIRST_CREATURE, 4}}, FIRST_NPC, FIRST_NPC, QuestFlag::SHAREABLE);
        for (std::uint32_t extra = 1; extra <= yellow; ++extra)
            world.Quest(FIRST_QUEST + extra, 2, {{FIRST_CREATURE, 4}}, FIRST_NPC, FIRST_NPC);
        Check(world.Plant(), "share green: the graph plants");
        for (QuestRecord& record : world.index.quests)
            record.level = record.id == FIRST_QUEST ? 15 : 20;
        std::vector<Bot> bots = {MakeBot(world, 11, 20, 1, {Slot(FIRST_QUEST)}), MakeBot(world, 12, 20, 1, {})};
        std::vector<GroupRoute::Member> const members = MembersOf(world, bots);
        GroupRoute::Plan const plan = GroupRoute::Build(world.graph, *world.targets, members);
        std::vector<GroupRoute::SharedQuest> const& shares = plan.members[1].shares;
        std::string const count = std::to_string(yellow) + " yellow takes";
        if (yellow >= 3)
            Check(shares.empty(), "share green: a quest green beside the receiver's " + count + " is not shared");
        else
            Check(shares.size() == 1 && shares.front().quest == FIRST_QUEST,
                  "share green: with " + count + " the green quest is shared");
        Check(plan.members[1].yellowTakes == yellow,
              "share green: the member's plan carries its own count (" + count + ")");
    }
}

// Profession coverage WPC45a: the quest the skill path chose (Snapshot::craftQuest) counts as yellow in the whole plan:
// the route takes it grey or green beside three yellow ones, and another member's share of it is taken. The control is
// the same bot without the choice
void CraftQuestTaken()
{
    for (std::int32_t const level : {10, 15})  // grey and green for a bot of level 20
        for (bool const crafts : {false, true})
        {
            World world;
            for (std::uint32_t id = 1; id <= 4; ++id)
            {
                world.Node(id, 300.0f * static_cast<float>(id - 1));
                if (id > 1)
                    world.Link(id - 1, id);
            }
            world.Spawn(2, FIRST_CREATURE, 8);
            world.Npc(4, FIRST_NPC);
            world.Quest(FIRST_QUEST, 2, {{FIRST_CREATURE, 4}}, FIRST_NPC, FIRST_NPC, QuestFlag::SHAREABLE);
            for (std::uint32_t extra = 1; extra <= QuestLog::YELLOW_TAKES_IN_REACH; ++extra)
                world.Quest(FIRST_QUEST + extra, 2, {{FIRST_CREATURE, 4}}, FIRST_NPC, FIRST_NPC);
            Check(world.Plant(), "craft quest: the graph plants");
            for (QuestRecord& record : world.index.quests)
                record.level = record.id == FIRST_QUEST ? level : 20;
            std::string const what =
                std::string(level == 10 ? "grey" : "green") + (crafts ? ", chosen" : ", not chosen");
            Bot bot = MakeBot(world, 12, 20, 1, {});
            bot.snapshot.craftQuest = crafts ? FIRST_QUEST : 0;
            TakeFixture::Answer(bot.snapshot, world.index);

            std::vector<Bot> const alone = {bot};
            GroupRoute::Plan const own = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, alone));
            GoalRoute::Listing listing = GoalRoute::ListingOf(bot.snapshot, bot.context, bot.situation, {});
            NodeRoute::Meter meter;
            GoalRoute::ListNeeds(listing, world.index, bot.snapshot, bot.situation, 1, bot.snapshot.position.map, 0.0f,
                                 0.0f, 0, meter);
            bool const listed = std::any_of(listing.needs.begin(), listing.needs.end(),
                                            [](QuestFields::Need const& need) { return need.quest == FIRST_QUEST; });
            std::uint32_t const yellow = QuestLog::YELLOW_TAKES_IN_REACH + (crafts ? 1 : 0);
            Check(listed == crafts && listing.yellowTakes == yellow && own.members[0].yellowTakes == yellow,
                  "craft quest (" + what + "): the route's take, and one of its yellow ones");
            Check(listing.pricing.craftQuest == bot.snapshot.craftQuest &&
                      NodeRoute::Yellow(FIRST_QUEST, world.index, 20, listing.pricing.craftQuest) == crafts,
                  "craft quest (" + what + "): its hand-in counts as yellow in a tie");

            std::vector<Bot> const both = {MakeBot(world, 11, 20, 1, {Slot(FIRST_QUEST)}), bot};
            GroupRoute::Plan const plan = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, both));
            Check(plan.members[1].shares.size() == (crafts ? 1u : 0u),
                  "craft quest (" + what + "): the holder's share is taken by the one that chose it");
        }
}

// --- Generated worlds

struct Gen
{
    std::mt19937 random;

    int Int(int low, int high) { return std::uniform_int_distribution<int>(low, high)(random); }
    bool Chance(float p) { return std::uniform_real_distribution<float>(0.0f, 1.0f)(random) < p; }
};

// A grid of 3 to 5 nodes a side; creatures and NPCs at random nodes; quests of one or two kill objectives given and
// ended by the NPCs, some shareable
void Generate(Gen& gen, World& world)
{
    int const side = gen.Int(3, 5);
    for (int x = 0; x < side; ++x)
        for (int y = 0; y < side; ++y)
        {
            std::uint32_t const id = static_cast<std::uint32_t>(1 + x * side + y);
            world.Node(id, SPACING * static_cast<float>(x), SPACING * static_cast<float>(y));
            if (x)
                world.Link(id - static_cast<std::uint32_t>(side), id);
            if (y)
                world.Link(id - 1, id);
        }
    std::uint32_t const nodes = static_cast<std::uint32_t>(side * side);
    for (std::uint32_t c = 0; c < CREATURES; ++c)
        for (int n = gen.Int(1, 2); n > 0; --n)
        {
            // where a call takes several draws they are made last argument first, as MSVC evaluates them: the worlds,
            // and UNCHANGED_HASH below, are then the same with every compiler
            int const level = gen.Int(3, 8);
            std::uint32_t const node = static_cast<std::uint32_t>(gen.Int(1, static_cast<int>(nodes)));
            world.Spawn(node, FIRST_CREATURE + c, level);
        }
    for (std::uint32_t n = 0; n < NPCS; ++n)
        world.Npc(static_cast<std::uint32_t>(gen.Int(1, static_cast<int>(nodes))), FIRST_NPC + n);
    int const quests = gen.Int(2, 7);
    for (int q = 0; q < quests; ++q)
    {
        std::vector<std::pair<std::uint32_t, std::uint32_t>> kills;
        for (int k = gen.Int(1, 2); k > 0; --k)
        {
            std::uint32_t const creature = FIRST_CREATURE + static_cast<std::uint32_t>(gen.Int(0, CREATURES - 1));
            if (std::none_of(kills.begin(), kills.end(),
                             [creature](auto const& kill) { return kill.first == creature; }))
                kills.emplace_back(creature, static_cast<std::uint32_t>(gen.Int(2, 8)));
        }
        auto const flags = gen.Chance(0.5f) ? QuestFlag::SHAREABLE : 0;
        std::uint32_t const ender = FIRST_NPC + static_cast<std::uint32_t>(gen.Int(0, NPCS - 1));
        std::uint32_t const giver = FIRST_NPC + static_cast<std::uint32_t>(gen.Int(0, NPCS - 1));
        std::uint32_t const level = static_cast<std::uint32_t>(gen.Int(1, 4));
        world.Quest(FIRST_QUEST + static_cast<std::uint32_t>(q), level, kills, giver, ender, flags);
    }
}

Bot GenerateBot(Gen& gen, World const& world, std::uint64_t guid, std::uint32_t node)
{
    std::vector<QuestSlot> log;
    for (QuestRecord const& quest : world.index.quests)
        if (gen.Chance(0.5f))
        {
            QuestSlot slot = Slot(quest.id);
            for (std::size_t at = 0; at < quest.objectives.size(); ++at)
                slot.counters[at] =
                    static_cast<std::uint16_t>(gen.Int(0, static_cast<int>(quest.objectives[at].count)));
            if (gen.Chance(0.15f))
                slot.state = QuestPlan::SLOT_COMPLETE;
            log.push_back(slot);
        }
    float const speed = gen.Chance(0.3f) ? RUN_SPEED * 2.0f : RUN_SPEED;
    std::uint8_t const level = static_cast<std::uint8_t>(gen.Int(8, 12));
    Bot bot = MakeBot(world, guid, level, node, std::move(log), speed);
    return bot;
}

// Groups and guilds WS17b invariant 1: a group's held stop across its successive plans. The Hold takes each plan's
// first stop (QuestGroupRules::Hold::Plan, as the board will); between builds a member walks or gains credits and the
// clock runs. While a stop is held and a choice lists its node (the meter's listing), the plan begins there; the same
// builds without the held input, the build of before, count those whose first stop moved off it. Its own generator, so
// the worlds and the checks after it are the seed's of before
struct HeldCounts
{
    std::size_t steps{0};   // builds with a stop held and its node listed
    std::size_t moved{0};   // of them, a first stop elsewhere: a fault
    std::size_t before{0};  // of them, a first stop elsewhere without the held input
    std::size_t ends{0};    // stops over (StopOver)
    std::string first;
};

constexpr std::size_t HELD_STEPS = 4;

void HeldAcross(World const& world, std::vector<Bot> bots, GoalRoute::Depth const& depth, Gen& gen, std::size_t w,
                HeldCounts& counts)
{
    QuestGroupRules::Tuning const tuning;
    QuestGroupRules::Hold hold;
    std::uint32_t nowMs = 1000;
    int const nodes = static_cast<int>(world.nodes.size());
    for (std::size_t s = 0; s < HELD_STEPS; ++s)
    {
        std::vector<GroupRoute::Member> const members = MembersOf(world, bots);
        QuestGroupRules::Stop const stop = hold.Held();
        NodeRoute::Meter meter;
        std::vector<NodeRoute::ListedChoice> listed;
        meter.choices = &listed;
        GroupRoute::Plan const plan = GroupRoute::Build(world.graph, *world.targets, members, depth, &meter, true,
                                                        UnderWay{stop.word, stop.node});
        QuestOrder const* const first = plan.route.orders.empty() ? nullptr : &plan.route.orders.front();
        if (stop.Held() && std::any_of(listed.begin(), listed.end(), [&stop](NodeRoute::ListedChoice const& choice)
                                       { return choice.node == stop.node; }))
        {
            ++counts.steps;
            if (!first || first->node != stop.node)
            {
                ++counts.moved;
                if (counts.first.empty())
                    counts.first = "world " + std::to_string(w) + " step " + std::to_string(s) + ": held " +
                                   std::to_string(stop.node) + ", plan " + OrdersText(plan.route);
            }
            GroupRoute::Plan const plain = GroupRoute::Build(world.graph, *world.targets, members, depth);
            counts.before += plain.route.orders.empty() || plain.route.orders.front().node != stop.node ? 1 : 0;
        }
        bool present = false;
        for (GroupRoute::MemberShare const& share : plan.members)
            present = present || (first && !share.route.help.empty() && !share.route.help.front());
        counts.ends += hold.Plan(first, present, false, nowMs, tuning).ended != QuestGroupRules::StopEnd::None ? 1 : 0;
        Bot& bot = bots[static_cast<std::size_t>(gen.Int(0, static_cast<int>(bots.size()) - 1))];
        if (gen.Chance(0.5f))
            bot.snapshot.position = world.PlaceOf(static_cast<std::uint32_t>(gen.Int(1, nodes)));
        else if (!bot.snapshot.quests.empty())
        {
            QuestSlot& slot =
                bot.snapshot
                    .quests[static_cast<std::size_t>(gen.Int(0, static_cast<int>(bot.snapshot.quests.size()) - 1))];
            QuestRecord const* quest = world.index.Find(slot.quest);
            if (quest && !quest->objectives.empty())
            {
                std::size_t const at =
                    static_cast<std::size_t>(gen.Int(0, static_cast<int>(quest->objectives.size()) - 1));
                slot.counters[at] = static_cast<std::uint16_t>(
                    std::min<std::uint32_t>(quest->objectives[at].count, slot.counters[at] + gen.Int(1, 3)));
            }
        }
        nowMs += static_cast<std::uint32_t>(gen.Int(0, 60)) * 1000u;
    }
}

// Groups and guilds WS17e (WS.50), on the worlds of GeneratedWorlds with their groups: the members share 1 to 3 danger
// entries between one member's strength and the group's, at random worths, and 1 to size-1 of them are away. Its own
// generator, so the worlds and the checks after it are the seed's of before
struct AwayCounts
{
    std::size_t groups{0};
    std::size_t marked{0};     // stops marked party with nobody away
    std::size_t markDiff{0};   // with nobody away, marks other than the danger rule's of before: a fault
    std::size_t left{0};       // such stops a member leaves to its mates (PR6)
    std::size_t sideOff{0};    // a side other than the present members' strength: a fault
    std::size_t awayMoved{0};  // the away members' worth changed the plan or the side: a fault
    std::size_t mattered{0};   // away members changed the route or the marks
    std::string first;
};

std::vector<std::vector<bool>> Marks(GroupRoute::Plan const& plan)
{
    std::vector<std::vector<bool>> marks;
    for (GroupRoute::MemberShare const& share : plan.members)
        marks.push_back(share.route.party);
    return marks;
}

void AwayAcross(World const& world, std::vector<Bot> bots, Gen& gen, std::size_t w, AwayCounts& counts)
{
    std::vector<EliteQuest::Fighter> fighters;
    std::vector<EliteQuest::Party> solo;
    std::uint8_t level = 255;
    for (Bot& bot : bots)
    {
        bot.snapshot.worthHundredths = static_cast<std::uint32_t>(gen.Int(100, 400));
        std::array<EliteQuest::Fighter, 1> const self{GoalRoute::FighterOf(bot.snapshot)};
        fighters.push_back(self.front());
        solo.push_back(EliteQuest::FightStrength(self));
        level = std::min(level, bot.snapshot.level);
    }
    EliteQuest::Party const all = EliteQuest::FightStrength(fighters);
    std::uint32_t const least =
        std::min_element(solo.begin(), solo.end(), [](auto const& a, auto const& b) { return a.Ours() < b.Ours(); })
            ->Ours();
    std::vector<DangerNode> danger;
    for (int d = gen.Int(1, 3); d > 0; --d)
    {
        std::uint32_t const node = static_cast<std::uint32_t>(gen.Int(1, static_cast<int>(world.nodes.size())));
        if (std::none_of(danger.begin(), danger.end(), [node](DangerNode const& entry) { return entry.node == node; }))
            danger.push_back({node,
                              static_cast<std::uint32_t>(
                                  gen.Int(static_cast<int>(least), static_cast<int>(std::max(least, all.Ours())))),
                              level});
    }
    std::sort(danger.begin(), danger.end(), [](DangerNode const& a, DangerNode const& b) { return a.node < b.node; });
    for (Bot& bot : bots)
        bot.situation.remembered.danger = danger;
    ++counts.groups;
    auto const fault = [&counts, w](std::size_t& counter, std::string const& what)
    {
        ++counter;
        if (counts.first.empty())
            counts.first = "world " + std::to_string(w) + ": " + what;
    };
    std::vector<GroupRoute::Member> members = MembersOf(world, bots);
    GroupRoute::Plan const together = GroupRoute::Build(world.graph, *world.targets, members);
    if (!(together.side.Ours() == all.Ours() && together.side.size == all.size))
        fault(counts.sideOff, "with nobody away the side is not the group's");
    // The danger rule of before (WS16b's MarkParty): a kill at a node whose entry the member alone does not hold.
    // Planner-9 PR6: a member with nothing to do at the group's stop leaves such stops to its mates: none is marked,
    // and its orders give it no work there
    QuestOrder const* const stop = GroupRoute::Detail::GroupStop(together.route);
    std::size_t const stopAt = stop ? static_cast<std::size_t>(stop - together.route.orders.data()) : 0;
    for (std::size_t m = 0; m < together.members.size(); ++m)
    {
        std::vector<QuestOrder> const& share = together.members[m].route.orders;
        bool const whole = share.size() == together.route.orders.size();
        bool const leaves = !whole || (stop && !GroupRoute::Detail::Seeks(share[stopAt]));
        for (std::size_t s = 0; s < together.route.orders.size(); ++s)
        {
            QuestOrder const& order = together.route.orders[s];
            bool const unheld =
                order.node && NodeRoute::Unheld(danger, solo[m], order.node) &&
                std::any_of(order.expected.begin(), order.expected.end(), [&world](QuestOrderNeed const& need)
                            { return GroupRoute::Detail::IsKill(world.index, need, 0); });
            bool const marked = s < together.members[m].route.party.size() && together.members[m].route.party[s];
            counts.marked += marked ? 1 : 0;
            counts.left += leaves && unheld ? 1 : 0;
            if (marked != (unheld && !leaves) || (whole && leaves && unheld && !share[s].expected.empty()))
                fault(counts.markDiff, "member " + std::to_string(m) + " stop " + std::to_string(s) +
                                           " marked unlike the danger rule of before");
        }
    }
    std::size_t const awayCount = static_cast<std::size_t>(gen.Int(1, static_cast<int>(bots.size()) - 1));
    std::vector<std::size_t> order(bots.size());
    for (std::size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    PortableRandom::Shuffle(order.begin(), order.end(), gen.random);
    std::vector<EliteQuest::Fighter> present;
    for (std::size_t i = 0; i < bots.size(); ++i)
    {
        bool const away = std::find(order.begin(), order.begin() + awayCount, i) != order.begin() + awayCount;
        members[i].away = away;
        if (!away)
            present.push_back(fighters[i]);
    }
    GroupRoute::Plan const apart = GroupRoute::Build(world.graph, *world.targets, members);
    EliteQuest::Party const there = EliteQuest::FightStrength(present);
    if (!(apart.side.Ours() == there.Ours() && apart.side.size == there.size))
        fault(counts.sideOff, "the side is not the present members' strength");
    counts.mattered += !SameRoute(apart.route, together.route) || Marks(apart) != Marks(together) ? 1 : 0;
    // The away members three times as strong: nothing the plan reads of the side changes
    std::vector<Bot> stronger = bots;
    for (std::size_t i = 0; i < bots.size(); ++i)
        if (members[i].away)
            stronger[i].snapshot.worthHundredths *= 3;
    std::vector<GroupRoute::Member> strongMembers = MembersOf(world, stronger);
    for (std::size_t i = 0; i < bots.size(); ++i)
        strongMembers[i].away = members[i].away;
    GroupRoute::Plan const strong = GroupRoute::Build(world.graph, *world.targets, strongMembers);
    bool same = SameRoute(strong.route, apart.route) && strong.side.Ours() == apart.side.Ours() &&
                strong.members.size() == apart.members.size();
    for (std::size_t i = 0; same && i < strong.members.size(); ++i)
        same = members[i].away || strong.members[i].route.party == apart.members[i].route.party;
    if (!same)
        fault(counts.awayMoved, "an away member's worth changed the plan (" + OrdersText(apart.route) + " | " +
                                    OrdersText(strong.route) + ")");
}

// Groups and guilds WS18c (WS.57): help is no lost time. Each member's figure on the plan equals its figure on the plan
// without the stops where only others have work, read as each order's own walk and stay, and never lies below its
// worth over the route's minutes; a member is idle exactly when no stop is its own
struct HelpCounts
{
    std::size_t members{0};
    std::size_t helped{0};
    std::size_t idle{0};
    std::size_t broken{0};
    std::string first;
};

void HelpFree(GroupRoute::Plan const& plan, HelpCounts& counts)
{
    std::vector<std::uint8_t> workers(plan.route.orders.size(), 0);
    for (std::size_t m = 0; m < plan.members.size(); ++m)
        for (std::size_t s = 0; s < plan.members[m].route.help.size() && s < workers.size(); ++s)
            if (!plan.members[m].route.help[s])
                workers[s] |= static_cast<std::uint8_t>(1u << m);
    // WS18f: a service stop counts in no figure
    float service = 0.0f;
    for (QuestOrder const& order : plan.route.orders)
        if (order.stop == QuestStopKind::Service)
            service += order.walkMinutes + order.minutes;
    for (std::size_t m = 0; m < plan.members.size(); ++m)
    {
        GroupRoute::MemberRoute const& route = plan.members[m].route;
        float own = 0.0f;
        float helped = 0.0f;
        bool mine = false;
        for (std::size_t s = 0; s < workers.size(); ++s)
        {
            QuestOrder const& order = plan.route.orders[s];
            if (order.stop == QuestStopKind::Service)
                continue;
            bool const helps = workers[s] && !(workers[s] & (1u << m));
            (helps ? helped : own) += order.walkMinutes + order.pricedMinutes;
            mine = mine || (workers[s] & (1u << m));
        }
        ++counts.members;
        counts.helped += helped > 0.0f ? 1 : 0;
        counts.idle += route.idle ? 1 : 0;
        float const whole = plan.route.minutes - service;
        bool const ok =
            route.idle == !mine && route.minutes <= whole + 1e-3f &&
            std::fabs(route.minutes - (helped > 0.0f ? std::max(whole - helped, 0.0f) : whole)) <= 1e-3f &&
            std::fabs(route.minutes - std::min(own, whole)) <= 1e-3f * std::max(1.0f, whole) &&
            (!(whole > 0.0f) || !(route.minutes > 0.0f) || route.worth / route.minutes >= route.worth / whole);
        if (ok)
            continue;
        ++counts.broken;
        if (counts.first.empty())
            counts.first = "member " + std::to_string(m) + ": " + std::to_string(route.minutes) + " min of " +
                           std::to_string(whole) + ", own stops " + std::to_string(own) + ", help " +
                           std::to_string(helped) + (route.idle ? ", idle" : "") + "; " + OrdersText(plan.route);
    }
}

// Groups-guilds WS18f invariant: the service stop of generated groups. Each member's bags or repair may press, its
// trainer be due, its stock be wanted, and it knows up to three of four vendors' services at random nodes. Against a
// count made here from the inputs alone: a stop is listed iff a known place serves a member's due errand; it is the
// first and only one and serves as many due errands as the best place does; a member's errands there are its due and
// wanted ones the place serves it, every due one among them; the plan without the places is the rest of the route and
// every member's figure is that plan's. Its own generator, so the worlds and the checks after it are the seed's of
// before
struct ServiceCounts
{
    std::size_t groups{0};
    std::size_t due{0};          // groups with a member's errand due
    std::size_t listed{0};       // groups with a service stop
    std::size_t standing{0};     // groups built again with their first stop held
    std::size_t lessonsWait{0};  // of them, those whose service stop is then left out
    std::size_t off{0};
    std::string first;
};

void ServiceAcross(World const& world, std::vector<Bot> bots, Gen& gen, std::size_t w, ServiceCounts& counts)
{
    using WorldTravel::ErrandKind;
    constexpr std::array<ErrandKind, 5> KINDS = {ErrandKind::Sell, ErrandKind::Repair, ErrandKind::Shop,
                                                 ErrandKind::Train, ErrandKind::Ride};
    std::uint32_t const nodes = static_cast<std::uint32_t>(world.nodes.size());
    std::array<Place, 4> vendors;
    for (Place& place : vendors)
        place = world.PlaceOf(static_cast<std::uint32_t>(gen.Int(1, static_cast<int>(nodes))));
    std::vector<Bot> bare = bots;
    for (std::size_t m = 0; m < bots.size(); ++m)
    {
        Bot& bot = bots[m];
        if (gen.Chance(0.3f))
            FullBags(bot);
        if (gen.Chance(0.3f))
            Broken(bot);
        bot.situation.training.due = gen.Chance(0.15f);
        bot.situation.stockWanted = gen.Chance(0.2f) ? 1 : 0;
        for (int k = gen.Int(0, 3); k > 0; --k)
        {
            std::size_t const v = static_cast<std::size_t>(gen.Int(0, static_cast<int>(vendors.size()) - 1));
            bot.situation.servicePlaces.push_back(
                ServiceAt(KINDS[static_cast<std::size_t>(gen.Int(0, static_cast<int>(KINDS.size()) - 1))],
                          VENDOR + static_cast<std::uint32_t>(v), vendors[v]));
        }
        bare[m] = bot;
        bare[m].situation.servicePlaces.clear();
    }
    // The count from the inputs: per known place (entry and point), the due errands it serves
    std::vector<Goals::GroupErrands> errands;
    for (Bot const& bot : bots)
        errands.push_back(Goals::GroupErrandsOf(bot.snapshot, bot.situation));
    auto const servedTo = [&bots](std::size_t m, WorldTravel::WantedService const& at)
    {
        std::uint16_t served = 0;
        for (WorldTravel::WantedService const& known : bots[m].situation.servicePlaces)
            if (known.Entry == at.Entry && known.Place.X == at.Place.X && known.Place.Y == at.Place.Y)
                served |= Goals::ErrandBit(known.Kind);
        return served;
    };
    auto const coverOf = [&](WorldTravel::WantedService const& at)
    {
        std::uint32_t covered = 0;
        for (std::size_t m = 0; m < bots.size(); ++m)
            covered +=
                static_cast<std::uint32_t>(std::popcount(static_cast<unsigned>(servedTo(m, at) & errands[m].due)));
        return covered;
    };
    std::uint32_t best = 0;
    for (Bot const& bot : bots)
        for (WorldTravel::WantedService const& known : bot.situation.servicePlaces)
            best = std::max(best, coverOf(known));
    bool const anyDue =
        std::any_of(errands.begin(), errands.end(), [](Goals::GroupErrands const& member) { return member.due != 0; });
    GroupRoute::Plan const plan = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, bots));
    GroupRoute::Plan const without = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, bare));
    ++counts.groups;
    counts.due += anyDue ? 1 : 0;
    bool const listed = !plan.route.orders.empty() && plan.route.orders.front().stop == QuestStopKind::Service;
    counts.listed += listed ? 1 : 0;
    std::string why;
    bool ok = listed == (best > 0) && SameFigures(plan, without) && Covers(plan, why);
    if (ok && listed)
    {
        QuestOrder const& stop = plan.route.orders.front();
        WorldTravel::WantedService at;
        for (Bot const& bot : bots)
            for (WorldTravel::WantedService const& known : bot.situation.servicePlaces)
                if (known.Place.X == stop.x && known.Place.Y == stop.y && coverOf(known) == best &&
                    (!at.Entry || known.Entry < at.Entry))
                    at = known;  // the tie at one point: the lower entry
        std::uint16_t joined = 0;
        ok = ServiceFirst(plan, without) && at.Entry != 0;
        for (std::size_t m = 0; ok && m < bots.size(); ++m)
        {
            std::uint16_t const mine = plan.members[m].route.orders.front().services;
            std::uint16_t const served = servedTo(m, at);
            joined |= mine;
            ok = (mine & ~(errands[m].due | errands[m].wanted)) == 0 && (mine & ~served) == 0 &&
                 (mine & errands[m].due) == (served & errands[m].due) &&
                 plan.members[m].route.help.front() == (mine == 0);
        }
        ok = ok && joined == stop.services;
        if (!ok)
            why = "the stop at (" + std::to_string(stop.x) + ", " + std::to_string(stop.y) + ") serves " +
                  std::to_string(best) + " due errands at best; " + OrdersText(plan.route);
    }
    // CN.71: with the route's first stop held, a stop is listed iff a known place serves a due sale or repair, and it
    // is urgent
    if (ok && !without.route.orders.empty() && without.route.orders.front().node)
    {
        bool presses = false;
        for (Bot const& bot : bots)
            for (WorldTravel::WantedService const& known : bot.situation.servicePlaces)
                for (std::size_t m = 0; m < bots.size(); ++m)
                    presses = presses || (servedTo(m, known) & errands[m].due & (SELL | REPAIR));
        UnderWay const held{without.route.orders.front().word, without.route.orders.front().node};
        GroupRoute::Plan const standing =
            GroupRoute::Build(world.graph, *world.targets, MembersOf(world, bots), {}, nullptr, true, held);
        QuestOrder const* const front = standing.route.orders.empty() ? nullptr : &standing.route.orders.front();
        bool const visit = front && front->stop == QuestStopKind::Service;
        ok = visit == presses && (!visit || front->urgent);
        ++counts.standing;
        counts.lessonsWait += listed && !visit ? 1 : 0;
        if (!ok)
            why = "with its first stop held: " + OrdersText(standing.route);
    }
    if (ok)
        return;
    ++counts.off;
    if (counts.first.empty())
        counts.first = "world " + std::to_string(w) + ": listed " + std::to_string(listed) + ", best cover " +
                       std::to_string(best) + "; " + why;
}

// Groups and guilds WS20f invariants 1 to 3 (plan 3.14 point 8, decision WS.84): members on one to three maps, away
// in any mix. A world of its own (so the worlds and the checks after it are the seed's of before): the grid on map 0
// and on each further map a line of three linked nodes with spawns. Each roster's plan is made for PlanMap's map (the
// held stop's, else most members not away, the asker's at a tie); it lists no stop off that map before a far stop; a
// member elsewhere is away by map with one far order to the group's stop; every member on the map has an order or the
// plan ends the group (NoPlan); a split plan is its present members' plan; a roster on one map is never split.
// WSL3g-fix: a member on the map whose share would seek nothing at any stop has the way to the group's stop
// (GroupRoute::Detail::Along), so every member on the map has an order that seeks something while the group goes on
struct MapCounts
{
    std::size_t groups{0};
    std::size_t split{0};  // rosters on more than one map
    std::size_t splitRouted{0};
    std::size_t noPlan{0};     // plans that end the group
    std::size_t compared{0};   // split plans compared with their present members' plan (two or more present)
    std::size_t mapOff{0};     // a plan not for PlanMap's map, or not one share per member: a fault
    std::size_t stopOff{0};    // a stop before the first far stop off the plan's map: a fault
    std::size_t shareOff{0};   // a member off the map whose share is not one far order to the group's stop: a fault
    std::size_t unordered{0};  // a member on the map without an order while the group goes on: a fault
    std::size_t unhelped{0};   // a member on the map whose orders seek nothing: a fault (WSL3g-fix)
    std::size_t unlike{0};     // a split plan other than its present members' plan: a fault
    std::string first;
};

void MapsAcross(Gen& gen, std::size_t w, MapCounts& counts)
{
    auto const fault = [&counts, w](std::size_t& counter, std::string const& what)
    {
        ++counter;
        if (counts.first.empty())
            counts.first = "world " + std::to_string(w) + ": " + what;
    };
    World world;
    Generate(gen, world);
    std::size_t const maps = static_cast<std::size_t>(gen.Int(1, 3));
    std::vector<std::vector<std::uint32_t>> mapNodes(maps);
    for (std::uint32_t id = 1; id <= world.nodes.size(); ++id)
        mapNodes[0].push_back(id);
    std::uint32_t next = static_cast<std::uint32_t>(world.nodes.size());
    for (std::size_t m = 1; m < maps; ++m)
        for (int k = 0; k < 3; ++k)
        {
            ++next;
            world.Node(next, SPACING * static_cast<float>(k), 0.0f, static_cast<std::uint32_t>(m));
            if (k)
                world.Link(next - 1, next);
            int const level = gen.Int(3, 8);
            world.Spawn(next, FIRST_CREATURE + static_cast<std::uint32_t>(gen.Int(0, CREATURES - 1)), level);
            mapNodes[m].push_back(next);
        }
    if (!world.Plant())
    {
        fault(counts.mapOff, "the world of " + std::to_string(maps) + " maps does not plant");
        return;
    }
    auto const pick = [&gen](std::vector<std::uint32_t> const& nodes)
    { return nodes[static_cast<std::size_t>(gen.Int(0, static_cast<int>(nodes.size()) - 1))]; };
    std::size_t const size = static_cast<std::size_t>(gen.Int(2, static_cast<int>(GroupRoute::MAX_MEMBERS)));
    std::vector<Bot> bots;
    std::vector<bool> away;
    for (std::size_t m = 0; m < size; ++m)
    {
        std::size_t const map = static_cast<std::size_t>(gen.Int(0, static_cast<int>(maps) - 1));
        bots.push_back(GenerateBot(gen, world, 5000 + w * 10 + m, pick(mapNodes[map])));
        away.push_back(gen.Chance(0.3f));
    }
    // WS20f3: a member that holds and may take nothing, beside mates whose quests may be only to hand in, so a share
    // that would seek nothing at any stop comes up
    if (gen.Chance(0.5f))
    {
        std::size_t const helper = static_cast<std::size_t>(gen.Int(0, static_cast<int>(size) - 1));
        bool const handInsOnly = gen.Chance(0.5f);
        for (std::size_t m = 0; m < size; ++m)
        {
            if (m != helper && !handInsOnly)
                continue;
            bots[m].snapshot.takeable.clear();
            for (QuestSlot& slot : bots[m].snapshot.quests)
                slot.state = QuestPlan::SLOT_COMPLETE;
            if (m == helper)
                bots[m].snapshot.quests.clear();
        }
    }
    std::size_t const asker = static_cast<std::size_t>(gen.Int(0, static_cast<int>(size) - 1));
    UnderWay held;
    if (gen.Chance(0.3f))
        held = {QuestOrderWord::Field,
                pick(mapNodes[static_cast<std::size_t>(gen.Int(0, static_cast<int>(maps) - 1))])};
    std::vector<GroupRoute::Member> members = MembersOf(world, bots);
    std::vector<QuestGroupRules::MapStand> stands;
    for (std::size_t m = 0; m < size; ++m)
    {
        members[m].away = away[m];
        members[m].asker = m == asker;
        stands.push_back({bots[m].snapshot.position.map, away[m], m == asker});
    }
    std::uint32_t const expected = QuestGroupRules::PlanMap(
        stands, held.node ? std::optional<std::uint32_t>(world.Find(held.node).map) : std::nullopt);
    bool const split = std::any_of(bots.begin(), bots.end(), [&bots](Bot const& bot)
                                   { return bot.snapshot.position.map != bots.front().snapshot.position.map; });
    ++counts.groups;
    counts.split += split ? 1 : 0;
    GroupRoute::Plan const plan = GroupRoute::Build(world.graph, *world.targets, members, {}, nullptr, true, held);
    std::string const roster = std::to_string(size) + " members on " + std::to_string(maps) + " maps";
    if (plan.members.size() != size || plan.map != expected)
    {
        fault(counts.mapOff, roster + ": " + std::to_string(plan.members.size()) + " shares, plan map " +
                                 std::to_string(plan.map) + " for " + std::to_string(expected));
        return;
    }
    counts.splitRouted += split && !plan.route.orders.empty() ? 1 : 0;
    bool const ends = GroupRoute::NoPlan(plan);
    counts.noPlan += ends ? 1 : 0;
    for (QuestOrder const& order : plan.route.orders)
    {
        if (order.stop == QuestStopKind::Far)
            break;
        if (order.mapId != plan.map)
            fault(counts.stopOff, roster + ": a stop at node " + std::to_string(order.node) + " on map " +
                                      std::to_string(order.mapId) + " in a plan for map " + std::to_string(plan.map));
    }
    QuestOrder const* stop = nullptr;
    for (QuestOrder const& order : plan.route.orders)
        if (!stop || (stop->stop == QuestStopKind::Service && order.stop != QuestStopKind::Service))
            stop = &order;
    std::vector<GroupRoute::Member> present;
    std::vector<std::size_t> at;
    for (std::size_t m = 0; m < size; ++m)
    {
        GroupRoute::MemberShare const& share = plan.members[m];
        bool const off = bots[m].snapshot.position.map != plan.map;
        if (share.offMap != off)
            fault(counts.shareOff, roster + ": member " + std::to_string(m) + " marked off the map " +
                                       std::to_string(share.offMap) + " standing off it " + std::to_string(off));
        if (off)
        {
            bool const far =
                stop ? share.route.orders.size() == 1 && share.route.orders[0].stop == QuestStopKind::Far &&
                           share.route.orders[0].node == stop->node && share.route.orders[0].mapId == stop->mapId &&
                           share.route.orders[0].expected.empty() && share.route.idle && share.route.worth == 0.0f
                     : share.route.orders.empty();
            if (!far)
                fault(counts.shareOff, roster + ": member " + std::to_string(m) + " off the map has " +
                                           std::to_string(share.route.orders.size()) + " orders, not one far order");
            continue;
        }
        present.push_back(members[m]);
        at.push_back(m);
        if (!share.route.orders.empty() &&
            std::none_of(share.route.orders.begin(), share.route.orders.end(), GroupRoute::Detail::Seeks))
            fault(counts.unhelped, roster + ": member " + std::to_string(m) + " on the map has " +
                                       std::to_string(share.route.orders.size()) + " orders that seek nothing");
        if (share.route.orders.empty() && !ends)
            fault(counts.unordered, roster + ": member " + std::to_string(m) + " on the map has no order");
    }
    if (ends != plan.route.orders.empty())
        fault(counts.unordered, roster + ": the plan ends the group " + std::to_string(ends) + " with " +
                                    std::to_string(plan.route.orders.size()) + " stops");
    if (!split || present.size() < 2)
        return;
    ++counts.compared;
    GroupRoute::Plan const own = GroupRoute::Build(world.graph, *world.targets, present, {}, nullptr, true, held);
    bool same = SameRoute(plan.route, own.route) && own.members.size() == present.size() &&
                own.side.Ours() == plan.side.Ours() && own.side.size == plan.side.size;
    for (std::size_t p = 0; same && p < present.size(); ++p)
        same = SameOrders(plan.members[at[p]].route.orders, own.members[p].route.orders) &&
               plan.members[at[p]].route.worth == own.members[p].route.worth &&
               plan.members[at[p]].route.minutes == own.members[p].route.minutes &&
               plan.members[at[p]].route.idle == own.members[p].route.idle;
    if (!same)
        fault(counts.unlike, roster + ": the split plan is not its present members' (" + OrdersText(plan.route) +
                                 " | " + OrdersText(own.route) + ")");
}

void GeneratedWorlds(std::uint32_t seed)
{
    ServiceCounts service;
    MapCounts byMap;
    std::size_t farKept = 0;  // WS18f: group plans with a far route beside their own
    // Logic cost LG18: groups with the far lane whose plan with the members' wide searches ended at the listed nodes
    // is the plan of the whole searches (the old arm)
    std::size_t wideChecked = 0;
    std::size_t wideSame = 0;
    std::string firstWide;
    HelpCounts help;
    AwayCounts away;
    HeldCounts held;
    Gen gen{std::mt19937(seed)};
    std::size_t equal = 0;
    std::size_t covered = 0;
    std::size_t groups = 0;
    std::size_t routed = 0;
    std::size_t withCrowd = 0;
    std::size_t withDraw = 0;
    std::size_t withStone = 0;
    std::size_t withFar = 0;
    std::size_t twinRouted = 0;
    std::size_t twinBelow = 0;
    double twinShared = 0.0;
    double twinAlone = 0.0;
    std::string firstEqual;
    std::string firstCover;
    std::string firstTwin;
    for (std::size_t w = 0; w < WORLDS; ++w)
    {
        World world;
        Generate(gen, world);
        if (!world.Plant())
        {
            Check(false, "generated: world " + std::to_string(w) + " plants");
            continue;
        }
        std::uint32_t const nodes = static_cast<std::uint32_t>(world.nodes.size());
        auto const anyNode = [&gen, nodes]()
        { return static_cast<std::uint32_t>(gen.Int(1, static_cast<int>(nodes))); };
        CrowdingSnapshot crowding;
        for (int c = gen.Int(0, 3); c > 0; --c)
            crowding.fieldBots[anyNode()] += static_cast<std::uint32_t>(gen.Int(1, 3));
        GoalRoute::Depth depth;
        if (gen.Chance(0.5f))
        {
            depth.drawZones = &*world.zones;
            ++withDraw;
        }
        if (gen.Chance(0.4f))
        {
            depth.farPlaces = 2;
            depth.zones = &*world.zones;
            depth.taste = &FarTaste::FIRST_NUMBERS;
            ++withFar;
        }
        // A group of one: the bot's own route on the same world, its crowd, draw, stone and far pick as alone
        std::uint32_t const start = anyNode();
        Bot bot = GenerateBot(gen, world, 1000 + w, start);
        bot.snapshot.zone = world.zones->ZoneOf(world.graph.IndexOfId(start));
        if (!crowding.fieldBots.empty())
        {
            bot.context.crowding = &crowding;
            bot.situation.fieldOrderNode = crowding.fieldBots.begin()->first;
            ++withCrowd;
        }
        if (gen.Chance(0.5f))
        {
            bot.snapshot.route.hasHearthstone = true;
            Place const bound = world.PlaceOf(anyNode());
            bot.snapshot.route.hearth = {bound.map, bound.x, bound.y, bound.z};
            ++withStone;
        }
        if (gen.Chance(0.5f))
            bot.snapshot.traits.emplace();
        std::vector<Bot> const single = {bot};
        std::vector<GroupRoute::Member> const lone = MembersOf(world, single);
        // WS17b: with a held stop at its start, which a group of one never reads
        GroupRoute::Plan const one =
            GroupRoute::Build(world.graph, *world.targets, lone, depth, nullptr, true, {QuestOrderWord::Field, start});
        Goals::RoutePlan const own =
            GoalRoute::Build(world.graph, *world.targets, lone.front().search, single.front().snapshot,
                             single.front().context, single.front().situation, {}, nullptr, depth);
        routed += own.orders.empty() ? 0 : 1;
        // WS18c: and its figure is the route's own, its minutes bit for bit
        bool const same = SameRoute(one.route, own) && one.members.size() == 1 &&
                          one.members.front().route.orders.size() == own.orders.size() && one.mergedNeeds == 0 &&
                          one.members.front().route.minutes == own.minutes &&
                          one.members.front().route.idle == own.orders.empty();
        equal += same ? 1 : 0;
        if (!same && firstEqual.empty())
            firstEqual = "world " + std::to_string(w) + ": " + std::to_string(one.route.orders.size()) + " stops, " +
                         std::to_string(one.route.worth) + " worth of own " + std::to_string(own.orders.size()) +
                         " stops, " + std::to_string(own.worth);
        // Groups of 2 to 4 at one or two nodes: every member's projection covers every stop
        std::size_t const size = static_cast<std::size_t>(gen.Int(2, static_cast<int>(GroupRoute::MAX_MEMBERS)));
        std::vector<Bot> bots;
        for (std::size_t m = 0; m < size; ++m)
        {
            bots.push_back(GenerateBot(gen, world, 2000 + w * 10 + m, m && gen.Chance(0.5f) ? anyNode() : start));
            bots.back().context.crowding = &crowding;
        }
        std::vector<GroupRoute::Member> const members = MembersOf(world, bots);
        GroupRoute::Plan const plan = GroupRoute::Build(world.graph, *world.targets, members, depth);
        ++groups;
        HelpFree(plan, help);
        std::string why;
        bool const covers = Covers(plan, why) && plan.members.size() == size;
        covered += covers ? 1 : 0;
        if (!covers && firstCover.empty())
            firstCover = "world " + std::to_string(w) + ": " + why;
        Gen moves{std::mt19937(seed + 7919u * static_cast<std::uint32_t>(w + 1))};
        HeldAcross(world, bots, depth, moves, w, held);
        Gen apart{std::mt19937(seed + 104729u * static_cast<std::uint32_t>(w + 1))};
        AwayAcross(world, bots, apart, w, away);
        Gen errands{std::mt19937(seed + 15485863u * static_cast<std::uint32_t>(w + 1))};
        ServiceAcross(world, bots, errands, w, service);
        Gen split{std::mt19937(seed + 32452843u * static_cast<std::uint32_t>(w + 1))};
        MapsAcross(split, w, byMap);
        farKept += plan.route.farRoutes.empty() ? 0 : 1;
        if (depth.farPlaces)
        {
            std::vector<GroupRoute::Member> whole = members;
            for (GroupRoute::Member& member : whole)
                member.search =
                    [inner = member.search](Place const& from, float boundSeconds, std::span<std::uint32_t const>)
                { return inner(from, boundSeconds, {}); };
            GroupRoute::Plan const wholePlan = GroupRoute::Build(world.graph, *world.targets, whole, depth);
            bool same = SameRoute(plan.route, wholePlan.route) && plan.members.size() == wholePlan.members.size();
            for (std::size_t m = 0; same && m < plan.members.size(); ++m)
                same = SameOrders(plan.members[m].route.orders, wholePlan.members[m].route.orders) &&
                       plan.members[m].route.help == wholePlan.members[m].route.help &&
                       plan.members[m].route.party == wholePlan.members[m].route.party &&
                       plan.members[m].route.worth == wholePlan.members[m].route.worth &&
                       plan.members[m].route.minutes == wholePlan.members[m].route.minutes &&
                       plan.members[m].route.idle == wholePlan.members[m].route.idle;
            ++wideChecked;
            wideSame += same ? 1 : 0;
            if (!same && firstWide.empty())
                firstWide = "world " + std::to_string(w);
        }
        // Twins: a bot beside a copy of itself at its place, each at least at its own route's worth per minute
        Bot const twin = GenerateBot(gen, world, 3000 + w, start);
        std::vector<Bot> twins = {twin, twin};
        twins.back().snapshot.bot += 1;
        std::vector<GroupRoute::Member> const pair = MembersOf(world, twins);
        GroupRoute::Plan const together = GroupRoute::Build(world.graph, *world.targets, pair);
        std::vector<Bot> const self = {twin};
        std::vector<GroupRoute::Member> const selfMember = MembersOf(world, self);
        GroupRoute::Plan const selfPlan = GroupRoute::Build(world.graph, *world.targets, selfMember);
        Goals::RoutePlan const& ownRoute = selfPlan.route;
        if (ownRoute.orders.empty() || !(ownRoute.minutes > 0.0f) || together.members.size() != 2 ||
            selfPlan.members.size() != 1)
            continue;
        ++twinRouted;
        float const ownRate = selfPlan.members.front().route.worth / ownRoute.minutes;
        bool below = false;
        for (GroupRoute::MemberShare const& share : together.members)
        {
            float const rate = share.route.minutes > 0.0f ? share.route.worth / share.route.minutes : 0.0f;
            twinShared += rate;
            twinAlone += ownRate;
            below = below || rate < ownRate * (1.0f - TWIN_TOLERANCE);
        }
        twinBelow += below ? 1 : 0;
        if (below && firstTwin.empty())
            firstTwin = "world " + std::to_string(w) + ": " + std::to_string(together.members[0].route.worth) +
                        " and " + std::to_string(together.members[1].route.worth) + " worth in " +
                        std::to_string(together.route.minutes) + " min (" +
                        std::to_string(together.route.orders.size()) + " stops) against " +
                        std::to_string(selfPlan.members.front().route.worth) + " in " +
                        std::to_string(ownRoute.minutes) + " min (" + std::to_string(ownRoute.orders.size()) +
                        " stops); shared " + OrdersText(together.route) + "; alone " + OrdersText(ownRoute);
    }
    std::printf("seed=%u worlds=%zu routed=%zu crowd=%zu draw=%zu stone=%zu far=%zu groups=%zu\n", seed, WORLDS, routed,
                withCrowd, withDraw, withStone, withFar, groups);
    Check(equal == WORLDS, "generated: a group of one is the bot's own route in " + std::to_string(equal) + " of " +
                               std::to_string(WORLDS) + " worlds" +
                               (firstEqual.empty() ? "" : "; first: " + firstEqual));
    Check(covered == groups, "generated: every member's projection covers every stop in " + std::to_string(covered) +
                                 " of " + std::to_string(groups) + " groups" +
                                 (firstCover.empty() ? "" : "; first: " + firstCover));
    Check(routed > WORLDS / 2, "generated: most worlds give a route (" + std::to_string(routed) + ")");
    std::printf("info: help (WS18c): %zu members, %zu with a help stop, %zu with no stop of their own\n", help.members,
                help.helped, help.idle);
    Check(help.broken == 0 && help.helped > 0,
          "generated (WS18c): a help stop never lowers a member's figure, nor adds to its minutes; " +
              std::to_string(help.broken) + " off" + (help.first.empty() ? "" : "; first: " + help.first));
    std::printf("info: service stop (WS18f): %zu groups, %zu with an errand due, %zu with a stop\n", service.groups,
                service.due, service.listed);
    Check(service.lessonsWait > 0 && service.lessonsWait < service.standing,
          "generated (CN.71): the search holds groups whose lesson waits for their stop");
    Check(service.off == 0 && service.listed > 0 && service.listed < service.due,
          "generated (WS18f): a service stop is listed iff a member's due errand has a place, serves the most due "
          "errands one place can, each member's own, and moves no figure; " +
              std::to_string(service.off) + " off" + (service.first.empty() ? "" : "; first: " + service.first));
    Check(farKept == 0,
          "generated (WS18f): a group's plan keeps no far route beside its own (" + std::to_string(farKept) + " do)");
    std::printf(
        "info: by map (WS20f): %zu rosters, %zu split (%zu with a route), %zu plans end the group, %zu compared\n",
        byMap.groups, byMap.split, byMap.splitRouted, byMap.noPlan, byMap.compared);
    Check(
        byMap.mapOff == 0 && byMap.stopOff == 0 && byMap.split > WORLDS / 4 && byMap.splitRouted > 0,
        "generated (WS20f invariant 2): a plan is made for PlanMap's map, one share per member, and lists no stop off "
        "it before a far stop; " +
            std::to_string(byMap.mapOff) + " plans and " + std::to_string(byMap.stopOff) + " stops off" +
            (byMap.first.empty() ? "" : "; first: " + byMap.first));
    Check(byMap.shareOff == 0,
          "generated (WS20f invariant 2): a member off the plan's map is away by map with one far order to the group's "
          "stop and no figure; " +
              std::to_string(byMap.shareOff) + " off" + (byMap.first.empty() ? "" : "; first: " + byMap.first));
    Check(byMap.unordered == 0 && byMap.noPlan > 0,
          "generated (WS20f invariant 3): every member on the plan's map has an order, or the plan ends the group "
          "(NoPlan); " +
              std::to_string(byMap.unordered) + " off" + (byMap.first.empty() ? "" : "; first: " + byMap.first));
    Check(byMap.unhelped == 0,
          "generated (WSL3g-fix): no member on the plan's map has a share that seeks nothing at any stop; " +
              std::to_string(byMap.unhelped) + " off" + (byMap.first.empty() ? "" : "; first: " + byMap.first));
    Check(byMap.unlike == 0 && byMap.compared > 0,
          "generated (WS20f invariant 1): a split plan is the plan of its present members, figure for figure (" +
              std::to_string(byMap.compared) + " compared, " + std::to_string(byMap.unlike) + " unlike)" +
              (byMap.first.empty() ? "" : "; first: " + byMap.first));
    std::printf(
        "info: wide search (logic cost LG18): %zu groups with the far lane, %zu with the whole searches' plan\n",
        wideChecked, wideSame);
    Check(wideChecked > 0 && wideSame == wideChecked,
          "generated (logic cost LG18): the members' wide searches ended at their listed nodes give the whole "
          "searches' group plan in " +
              std::to_string(wideSame) + " of " + std::to_string(wideChecked) + " groups with the far lane" +
              (firstWide.empty() ? "" : "; first: " + firstWide));
    std::printf("info: held stop: %zu builds held at a listed stop, %zu stops over, %zu begin elsewhere without it\n",
                held.steps, held.ends, held.before);
    Check(
        held.moved == 0 && held.steps > WORLDS / 2 && held.before > 0,
        "generated (WS17b invariant 1): between two ends of a stop every plan begins at it while a choice lists it, " +
            std::to_string(held.steps - held.moved) + " of " + std::to_string(held.steps) +
            " builds; without the "
            "held input " +
            std::to_string(held.before) + " began elsewhere" + (held.first.empty() ? "" : "; first: " + held.first));
    std::printf("info: away: %zu groups, %zu stops marked with nobody away, %zu changed by the away members\n",
                away.groups, away.marked, away.mattered);
    Check(away.sideOff == 0 && away.awayMoved == 0, "generated (WS17e): an away member adds nothing to the side; " +
                                                        std::to_string(away.sideOff) + " sides and " +
                                                        std::to_string(away.awayMoved) + " plans off" +
                                                        (away.first.empty() ? "" : "; first: " + away.first));
    Check(away.markDiff == 0 && away.marked > 0 && away.left > 0 && away.mattered > 0,
          "generated (WS17e): with nobody away the party marks are the danger rule's of before (" +
              std::to_string(away.markDiff) + " off)" + (away.first.empty() ? "" : "; first: " + away.first));
    Check(twinRouted > WORLDS / 2 && twinShared >= twinAlone &&
              static_cast<float>(twinBelow) <= TWIN_BELOW_SHARE * static_cast<float>(twinRouted),
          "generated: twins each get at least their own route's worth per minute in " +
              std::to_string(twinRouted - twinBelow) + " of " + std::to_string(twinRouted) + " worlds, mean " +
              std::to_string(twinShared / std::max(1.0, 2.0 * static_cast<double>(twinRouted))) + " against " +
              std::to_string(twinAlone / std::max(1.0, 2.0 * static_cast<double>(twinRouted))) + " alone" +
              (firstTwin.empty() ? "" : "; first: " + firstTwin));
}

// --- Groups-2 GR13 (GR.8, plan 3.3): the person on the board. A company's plan merges the person's needs and gives
// the person a share nobody runs; it stands at the person's pin, its stops within the pin's reach and the share of a
// bot beyond it the way to the pin; the plan without the pin is kept beside it; a company's plan never says no plan.
// A lone route and a bot group's plan are the build of before, byte for byte

constexpr std::uint32_t UNCHANGED_SEED = 20261221;
constexpr std::size_t UNCHANGED_WORLDS = 80;
// The hash of UnchangedPlans' builds at a9c5c356f (groups-2 U1 fix 1), before the person: the lone and bot groups'
// plans after it hash the same. Planner-5 PY18a added MemberShare::safeVisits to the digest (the value without that
// byte was unchanged)
constexpr std::uint64_t UNCHANGED_HASH = 0x77d7acbc2ad67448ull;
constexpr std::uint32_t PERSON_SEED = 20261222;
constexpr std::size_t PERSON_WORLDS = 80;
constexpr float PERSON_REACH = 200.0f;  // yards: the planted pin's reach, the neighbour node within it

// FNV-1a over a plan's every number and word, floats by their bits: two builds that hash the same made the same plan
struct Digest
{
    std::uint64_t hash{14695981039346656037ull};

    void Byte(std::uint8_t byte) { hash = (hash ^ byte) * 1099511628211ull; }
    void Word(std::uint64_t value)
    {
        for (int i = 0; i < 8; ++i)
            Byte(static_cast<std::uint8_t>(value >> (8 * i)));
    }
    void Real(float value) { Word(std::bit_cast<std::uint32_t>(value)); }

    void Orders(std::vector<QuestOrder> const& orders)
    {
        Word(orders.size());
        for (QuestOrder const& order : orders)
        {
            Word(order.node);
            Word(static_cast<std::uint64_t>(order.word));
            Word(static_cast<std::uint64_t>(order.end));
            Word(static_cast<std::uint64_t>(order.stop));
            Word(order.mapId);
            Real(order.x);
            Real(order.y);
            Real(order.z);
            Word(order.cell);
            Real(order.walkMinutes);
            Real(order.minutes);
            Real(order.pricedMinutes);
            Real(order.worthPerMinute);
            Word(order.crowdBots);
            Word(order.services);
            Word(order.party);
            Word(order.expected.size());
            for (QuestOrderNeed const& need : order.expected)
            {
                Word(need.quest);
                Word(need.objective);
                Word(need.credits);
                Word(need.members);
            }
        }
    }

    void Share(GroupRoute::MemberRoute const& route)
    {
        Orders(route.orders);
        for (bool const help : route.help)
            Byte(help);
        for (bool const party : route.party)
            Byte(party);
        for (float const stop : route.stops)
            Real(stop);
        Real(route.worth);
        Real(route.minutes);
        Byte(route.idle);
    }

    void Plan(GroupRoute::Plan const& plan)
    {
        Orders(plan.route.orders);
        Real(plan.route.worth);
        Real(plan.route.minutes);
        Byte(plan.route.noWay);
        Byte(plan.route.cutShort);
        Word(plan.route.farRoutes.size());
        for (Goals::RoutePlan const& far : plan.route.farRoutes)
        {
            Orders(far.orders);
            Real(far.worth);
            Real(far.move.perMinute);
        }
        Word(plan.route.eliteOffers.size());
        Word(plan.route.party.members);
        Word(plan.route.party.minLevel);
        Word(plan.route.party.maxLevel);
        Byte(plan.route.safeVisits);
        Word(plan.route.deadlyFields);
        Word(plan.members.size());
        for (GroupRoute::MemberShare const& share : plan.members)
        {
            Share(share.route);
            Word(share.farShares.size());
            for (GroupRoute::MemberRoute const& far : share.farShares)
                Share(far);
            for (GroupRoute::SharedQuest const& shared : share.shares)
            {
                Word(shared.quest);
                Word(shared.from);
            }
            Word(share.yellowTakes);
            Byte(share.offMap);
            Byte(share.person);
            Byte(share.safeVisits);
        }
        Word(plan.level);
        Real(plan.runSpeed);
        Word(plan.slowest);
        Word(plan.mergedNeeds);
        for (std::uint32_t const quest : plan.eliteListed)
            Word(quest);
        Word(plan.side.whole);
        Word(plan.side.drop);
        Word(plan.side.level);
        Word(plan.side.size);
        Word(plan.map);
        Byte(GroupRoute::NoPlan(plan));
    }
};

std::uint64_t HashOf(GroupRoute::Plan const& plan)
{
    Digest digest;
    digest.Plan(plan);
    return digest.hash;
}

// Invariant 6: on generated worlds (their own generator, so the checks before keep their seed's worlds) lone bots and
// bot groups of two to four, some away, with crowds, held stops, full bags and the far lane, plan as before: the hash
// of every plan is the one recorded before the person
void UnchangedPlans()
{
    Gen gen{std::mt19937(UNCHANGED_SEED)};
    Digest all;
    std::size_t lone = 0;
    std::size_t groups = 0;
    for (std::size_t w = 0; w < UNCHANGED_WORLDS; ++w)
    {
        World world;
        Generate(gen, world);
        if (!world.Plant())
        {
            Check(false, "unchanged: world " + std::to_string(w) + " plants");
            continue;
        }
        int const nodes = static_cast<int>(world.nodes.size());
        auto const anyNode = [&gen, nodes]() { return static_cast<std::uint32_t>(gen.Int(1, nodes)); };
        GoalRoute::Depth depth;
        if (gen.Chance(0.4f))
        {
            depth.farPlaces = 2;
            depth.zones = &*world.zones;
            depth.taste = &FarTaste::FIRST_NUMBERS;
        }
        CrowdingSnapshot crowding;
        for (int c = gen.Int(0, 2); c > 0; --c)
            crowding.fieldBots[anyNode()] += 1;
        int const size = gen.Int(1, 4);
        std::vector<Bot> bots;
        for (int b = 0; b < size; ++b)
        {
            std::uint32_t const start = anyNode();
            Bot bot = GenerateBot(gen, world, 5000 + w * 8 + static_cast<std::uint64_t>(b), start);
            bot.snapshot.zone = world.zones->ZoneOf(world.graph.IndexOfId(start));
            if (gen.Chance(0.2f))
                FullBags(bot);
            if (!crowding.fieldBots.empty())
                bot.context.crowding = &crowding;
            bots.push_back(std::move(bot));
        }
        std::vector<GroupRoute::Member> members = MembersOf(world, bots);
        if (size > 1)
            for (GroupRoute::Member& member : members)
                member.away = gen.Chance(0.15f);
        members.front().asker = true;
        UnderWay held;
        if (gen.Chance(0.3f))
            held = {QuestOrderWord::Field, anyNode()};
        all.Word(HashOf(GroupRoute::Build(world.graph, *world.targets, members, depth, nullptr, true, held)));
        ++(size == 1 ? lone : groups);
    }
    std::printf("info: unchanged: %zu lone and %zu group plans hash %016llx\n", lone, groups,
                static_cast<unsigned long long>(all.hash));
    Check(all.hash == UNCHANGED_HASH && lone > 0 && groups > 0,
          "unchanged (GR13 invariant 6): lone routes and bot groups' plans are the build of before, byte for byte");
}

// A company's person as the board passes it: a snapshot, context and situation like a bot's and its search; pinned
// at `node` with the reach unless node is 0
GroupRoute::Member PersonOf(World const& world, Bot const& person, std::size_t members, std::uint32_t node, float reach)
{
    GroupRoute::Member member{&person.snapshot, &person.context, &person.situation,
                              GroupRoute::MemberSearch(world.graph, person.snapshot.route, {}, members)};
    member.person = true;
    if (node)
        member.pin = {node, world.PlaceOf(node), reach};
    return member;
}

std::vector<GroupRoute::Member> Unpinned(std::vector<GroupRoute::Member> members)
{
    for (GroupRoute::Member& member : members)
        member.pin = {};
    return members;
}

bool Within(World const& world, std::uint32_t node, GroupRoute::Pin const& pin)
{
    World::At const& at = world.Find(node);
    return at.map == pin.place.map && std::hypot(at.x - pin.place.x, at.y - pin.place.y) <= pin.reachYards;
}

// The share is the way to the pin: one far order there and no work (GroupRoute::Detail::FarShare)
bool WayToPin(GroupRoute::MemberRoute const& route, GroupRoute::Pin const& pin)
{
    return route.orders.size() == 1 && route.orders.front().stop == QuestStopKind::Far &&
           route.orders.front().node == pin.node && route.orders.front().expected.empty() && route.idle;
}

// What a pinned plan holds (invariants 1 and 2), the failure's words or empty: the person's share has no order; the
// route's first stop is the pin, its other stops within the reach; a bot's share holds only stops within it, or is
// the way to the pin, which a bot beyond the reach gets; a company's plan is never no plan
std::string PinnedFault(World const& world, GroupRoute::Plan const& plan, std::span<GroupRoute::Member const> members,
                        GroupRoute::Pin const& pin)
{
    if (plan.members.size() != members.size())
        return "members " + std::to_string(plan.members.size());
    std::vector<QuestOrder> const& orders = plan.route.orders;
    if (orders.empty() || orders.front().node != pin.node || orders.front().word != QuestOrderWord::Way ||
        orders.front().end != QuestOrderEnd::Arrived || orders.front().x != pin.place.x ||
        orders.front().y != pin.place.y || !orders.front().expected.empty())
        return "the first stop is not the pin: " + OrdersText(plan.route);
    for (QuestOrder const& order : orders)
        if (!order.node || !Within(world, order.node, pin))
            return "a stop beyond the reach: " + OrdersText(plan.route);
    for (std::size_t m = 0; m < members.size(); ++m)
    {
        GroupRoute::MemberShare const& share = plan.members[m];
        if (members[m].person)
        {
            if (!share.person || !share.route.orders.empty() || !share.route.idle || !share.shares.empty() ||
                !share.farShares.empty())
                return "the person's share has an order";
            continue;
        }
        if (share.person)
            return "a bot's share is the person's";
        bool const beyond = std::hypot(members[m].bot->position.x - pin.place.x,
                                       members[m].bot->position.y - pin.place.y) > pin.reachYards;
        if (beyond || share.offMap)
        {
            if (!WayToPin(share.route, pin))
                return "a bot beyond the reach does not go to the pin";
            continue;
        }
        if (WayToPin(share.route, pin))
            continue;
        for (QuestOrder const& order : share.route.orders)
            if (!order.node || !Within(world, order.node, pin))
                return "a bot's share holds a stop beyond the reach";
    }
    for (GroupRoute::MemberShare const& share : plan.members)
        for (GroupRoute::SharedQuest const& shared : share.shares)
            if (members[shared.from].person)
                return "a quest shared from the person";
    if (GroupRoute::NoPlan(plan))
        return "the company's plan is no plan";
    return {};
}

// The plan's needs that name the member
bool Names(GroupRoute::Plan const& plan, std::size_t member, std::uint32_t quest)
{
    for (QuestOrder const& order : plan.route.orders)
        for (QuestOrderNeed const& need : order.expected)
            if (need.quest == quest && (need.members & GroupRoute::Detail::Bit(member)))
                return true;
    return false;
}

// A line 1 - 2 - 3 - 4 at 0, 150, 300 and 600 yd: the person's wolves (quest 100, shareable) at 2, a bot's boars
// (quest 102) at 1, the bots' bears (quest 101) at 4, their giver and ender at 3. The person stands at 1, pinned there
// with a reach of 200 yd (nodes 1 and 2); bot 0 at 1 holds 101 and 102, bot 2 at 2 holds 101, bot 3 at 4 holds 101
void PersonPlans()
{
    World world;
    world.Node(1, 0.0f);
    world.Node(2, 150.0f);
    world.Node(3, 300.0f);
    world.Node(4, 600.0f);
    world.Link(1, 2);
    world.Link(2, 3);
    world.Link(3, 4);
    world.Spawn(2, FIRST_CREATURE, 8);
    world.Spawn(4, FIRST_CREATURE + 1, 8);
    world.Spawn(1, FIRST_CREATURE + 2, 8);
    world.Npc(3, FIRST_NPC);
    world.Quest(FIRST_QUEST, 2, {{FIRST_CREATURE, 6}}, FIRST_NPC, FIRST_NPC, QuestFlag::SHAREABLE);
    world.Quest(FIRST_QUEST + 1, 2, {{FIRST_CREATURE + 1, 6}}, FIRST_NPC, FIRST_NPC);
    world.Quest(FIRST_QUEST + 2, 2, {{FIRST_CREATURE + 2, 6}}, FIRST_NPC, FIRST_NPC);
    Check(world.Plant(), "person: the graph plants");
    Bot const person = MakeBot(world, 1, 10, 1, {Slot(FIRST_QUEST)});
    std::vector<Bot> bots = {MakeBot(world, 11, 10, 1, {Slot(FIRST_QUEST + 1), Slot(FIRST_QUEST + 2)}),
                             MakeBot(world, 12, 10, 2, {Slot(FIRST_QUEST + 1)}),
                             MakeBot(world, 13, 10, 4, {Slot(FIRST_QUEST + 1)})};
    auto const company = [&world, &bots](Bot const& who, std::uint32_t pin)
    {
        std::vector<GroupRoute::Member> members = MembersOf(world, bots);
        for (GroupRoute::Member& member : members)
            member.search = GroupRoute::MemberSearch(world.graph, member.bot->route, {}, 4);
        members.insert(members.begin() + 1, PersonOf(world, who, 4, pin, PERSON_REACH));
        return members;
    };
    std::vector<GroupRoute::Member> const members = company(person, 1);
    GroupRoute::Pin const pin = members[1].pin;
    GroupRoute::Plan const plan = GroupRoute::Build(world.graph, *world.targets, members);
    std::string const fault = PinnedFault(world, plan, members, pin);
    Check(fault.empty(),
          "person (GR13 invariant 2): the first stop is the pin, every stop and share within its reach, "
          "the bot beyond it goes to the pin: " +
              fault);
    Check(Names(plan, 1, FIRST_QUEST) && plan.members.size() == 4 && plan.members[1].person &&
              plan.members[1].route.orders.empty(),
          "person (GR13 invariant 1): the person's wolves are the plan's, its share has no order: " +
              OrdersText(plan.route));
    Check(plan.members.size() == 4 && WayToPin(plan.members[3].route, pin) && !Names(plan, 0, FIRST_QUEST + 1) &&
              Names(plan, 0, FIRST_QUEST + 2),
          "person (GR13 invariant 2): the bears beyond the reach are no stop, the boars within it bot 0's: " +
              OrdersText(plan.route));
    std::vector<EliteQuest::Fighter> fighters;
    for (Bot const& bot : bots)
        fighters.push_back(GoalRoute::FighterOf(bot.snapshot));
    Check(plan.side.Ours() == EliteQuest::FightStrength(fighters).Ours(),
          "person: the person adds nothing to the side");

    // Invariant 3: the free plan beside the pinned one is the build without the pin, and it goes beyond the reach
    GroupRoute::Plan const free = GroupRoute::Build(world.graph, *world.targets, Unpinned(members));
    Check(plan.freePlan && HashOf(*plan.freePlan) == HashOf(free) && !free.freePlan,
          "person (GR13 invariant 3): the free plan is the build without the pin");
    Check(
        Names(free, 0, FIRST_QUEST + 1) && Names(free, 1, FIRST_QUEST) && free.members.size() == 4 &&
            free.members[1].person && free.members[1].route.orders.empty() && !GroupRoute::NoPlan(free),
        "person (GR13 invariant 3): the free plan works the bears beyond the reach, the person's share has no order: " +
            OrdersText(free.route));

    // Invariant 1: the person's errands, danger entries, sickness and wanted services are not read
    Bot busy = person;
    FullBags(busy);
    Broken(busy);
    busy.snapshot.worthHundredths = 100000;
    Place const town = world.PlaceOf(3);
    busy.situation.wantedServices = {ServiceAt(WorldTravel::ErrandKind::Sell, VENDOR, town),
                                     ServiceAt(WorldTravel::ErrandKind::Repair, VENDOR, town)};
    busy.situation.servicePlaces = busy.situation.wantedServices;
    busy.situation.remembered.danger = {DangerNode{2, 1000000, 80}};
    busy.situation.sickSafePlace = [](std::uint32_t, float, float, std::uint32_t, std::uint32_t) { return true; };
    std::vector<GroupRoute::Member> const busyMembers = company(busy, 1);
    GroupRoute::Plan const busyPlan = GroupRoute::Build(world.graph, *world.targets, busyMembers);
    Check(HashOf(busyPlan) == HashOf(plan) && busyPlan.freePlan && plan.freePlan &&
              HashOf(*busyPlan.freePlan) == HashOf(*plan.freePlan),
          "person (GR13 invariant 1): no errand, danger entry or sickness of the person's is read: " +
              OrdersText(busyPlan.route));

    // Invariant 4: a company with no stop for any bot within the reach (their takes and the person's lie at 3) stands
    // at the pin and is not no plan; the rule: shares with no order are no plan in a bot group, not with the person's
    std::vector<Bot> idle = {MakeBot(world, 21, 10, 1, {}), MakeBot(world, 22, 10, 2, {})};
    Bot const empty = MakeBot(world, 2, 10, 1, {});
    std::vector<GroupRoute::Member> idleMembers = MembersOf(world, idle);
    GroupRoute::Plan botsOnly;
    botsOnly.members.resize(3);
    GroupRoute::Plan withPerson = botsOnly;
    withPerson.members[2].person = true;
    idleMembers.push_back(PersonOf(world, empty, 3, 1, PERSON_REACH));
    for (GroupRoute::Member& member : idleMembers)
        member.search = GroupRoute::MemberSearch(world.graph, member.bot->route, {}, 3);
    GroupRoute::Plan const quiet = GroupRoute::Build(world.graph, *world.targets, idleMembers);
    Check(GroupRoute::NoPlan(botsOnly) && !GroupRoute::NoPlan(withPerson) && !GroupRoute::NoPlan(quiet) &&
              quiet.route.orders.size() == 1 &&
              PinnedFault(world, quiet, idleMembers, idleMembers.back().pin).empty() && quiet.members.size() == 3 &&
              WayToPin(quiet.members[0].route, idleMembers.back().pin),
          "person (GR13 invariant 4): a company with no order for a bot stands at the pin and is not no plan; a bot "
          "group with none is: " +
              PinnedFault(world, quiet, idleMembers, idleMembers.back().pin));

    // Invariant 5: the person beside four bots plans; five bots, two persons or the person alone do not
    std::vector<Bot> four;
    for (std::uint64_t guid = 31; guid <= 35; ++guid)
        four.push_back(MakeBot(world, guid, 10, 1, {Slot(FIRST_QUEST + 2)}));
    std::vector<GroupRoute::Member> five = MembersOf(world, four);
    GroupRoute::Plan const fiveBots = GroupRoute::Build(world.graph, *world.targets, five);
    five.pop_back();
    five.push_back(PersonOf(world, person, 5, 1, PERSON_REACH));
    GroupRoute::Plan const seated = GroupRoute::Build(world.graph, *world.targets, five);
    std::vector<GroupRoute::Member> twoPersons = {five[0], PersonOf(world, person, 3, 1, PERSON_REACH),
                                                  PersonOf(world, empty, 3, 1, PERSON_REACH)};
    std::vector<GroupRoute::Member> const alone = {PersonOf(world, person, 1, 1, PERSON_REACH)};
    Check(seated.members.size() == 5 && PinnedFault(world, seated, five, five.back().pin).empty() &&
              Names(seated, 4, FIRST_QUEST) && fiveBots.members.empty() &&
              GroupRoute::Build(world.graph, *world.targets, twoPersons).members.empty() &&
              GroupRoute::Build(world.graph, *world.targets, alone).members.empty(),
          "person (GR13 invariant 5): the person and four bots plan (" + std::to_string(seated.members.size()) +
              " shares), five bots, two persons and the person alone do not: " +
              PinnedFault(world, seated, five, five.back().pin));
}

// Invariants 1 to 4 on generated worlds (their own generator): a person and one to four bots at random nodes, the pin
// the person's node with a reach of one to three node spacings, the far lane on some
void PersonsAcross()
{
    Gen gen{std::mt19937(PERSON_SEED)};
    std::size_t plans = 0;
    std::size_t named = 0;    // plans with a need of the person's
    std::size_t away = 0;     // bots beyond the reach, gone to the pin
    std::size_t working = 0;  // bots with a share within the reach
    std::size_t faults = 0;
    std::size_t freeOff = 0;
    std::string first;
    for (std::size_t w = 0; w < PERSON_WORLDS; ++w)
    {
        World world;
        Generate(gen, world);
        if (!world.Plant())
        {
            Check(false, "persons: world " + std::to_string(w) + " plants");
            continue;
        }
        int const nodes = static_cast<int>(world.nodes.size());
        auto const anyNode = [&gen, nodes]() { return static_cast<std::uint32_t>(gen.Int(1, nodes)); };
        GoalRoute::Depth depth;
        if (gen.Chance(0.4f))
        {
            depth.farPlaces = 2;
            depth.zones = &*world.zones;
            depth.taste = &FarTaste::FIRST_NUMBERS;
        }
        int const size = gen.Int(1, 4);
        std::uint32_t const at = anyNode();
        Bot const person = GenerateBot(gen, world, 7000 + w * 8, at);
        std::vector<Bot> bots;
        for (int b = 0; b < size; ++b)
        {
            std::uint32_t const start = anyNode();
            Bot bot = GenerateBot(gen, world, 7001 + w * 8 + static_cast<std::uint64_t>(b), start);
            bot.snapshot.zone = world.zones->ZoneOf(world.graph.IndexOfId(start));
            if (gen.Chance(0.2f))
                FullBags(bot);
            bots.push_back(std::move(bot));
        }
        std::size_t const seats = bots.size() + 1;
        std::vector<GroupRoute::Member> members = MembersOf(world, bots);
        for (GroupRoute::Member& member : members)
            member.search = GroupRoute::MemberSearch(world.graph, member.bot->route, {}, seats);
        std::size_t const slot = static_cast<std::size_t>(gen.Int(0, size));
        float const reach = SPACING * static_cast<float>(gen.Int(1, 3)) + 1.0f;
        members.insert(members.begin() + static_cast<std::ptrdiff_t>(slot), PersonOf(world, person, seats, at, reach));
        GroupRoute::Pin const pin = members[slot].pin;
        GroupRoute::Plan const plan = GroupRoute::Build(world.graph, *world.targets, members, depth);
        ++plans;
        std::string const fault = PinnedFault(world, plan, members, pin);
        if (!fault.empty())
        {
            ++faults;
            if (first.empty())
                first = "world " + std::to_string(w) + ": " + fault;
        }
        GroupRoute::Plan const free = GroupRoute::Build(world.graph, *world.targets, Unpinned(members), depth);
        if (!plan.freePlan || HashOf(*plan.freePlan) != HashOf(free) || GroupRoute::NoPlan(free))
            ++freeOff;
        bool names = false;
        for (GroupRoute::Plan const* made : {&plan, &free})
            for (QuestOrder const& order : made->route.orders)
                for (QuestOrderNeed const& need : order.expected)
                    names = names || (need.members & GroupRoute::Detail::Bit(slot));
        named += names;
        for (std::size_t m = 0; m < members.size() && m < plan.members.size(); ++m)
            if (!members[m].person)
                ++(WayToPin(plan.members[m].route, pin) ? away : working);
    }
    std::printf(
        "info: persons: %zu plans, %zu name the person's needs, %zu bots go to the pin, %zu work within the "
        "reach\n",
        plans, named, away, working);
    Check(faults == 0 && named > plans / 4 && away > 0 && working > 0,
          "persons (GR13 invariants 1, 2 and 4): every pinned plan stands at the pin, within its reach, and the "
          "person's share has no order; " +
              std::to_string(faults) + " plans off" + (first.empty() ? "" : "; first: " + first));
    Check(freeOff == 0, "persons (GR13 invariant 3): every free plan is the build without the pin and never no plan; " +
                            std::to_string(freeOff) + " off");
}
// CN.40: danger nobody judged keeps a lone bot's field work away; no party inherits it from a member
void LoneDanger()
{
    NodeMemory member;
    member.dry = {3};
    member.shut = {4};
    member.lone = {1, 5};
    NodeMemory joined;
    GroupRoute::Detail::JoinMemory(joined, member);
    Check(DryAlone(member) == std::vector<std::uint32_t>{1, 3, 5} && joined.dry == member.dry &&
              joined.shut == member.shut && joined.lone.empty(),
          "lone danger: dry for the bot alone, not joined into a party's memory (mutant: JoinMemory takes `lone`)");
}

// Awareness-7 AZ13, awareness-8 BA12 (BA.3): a creature that killed or refused a bot again and again closes every node
// that holds it and the nodes it shut, for every quest. A camp of three nodes with one creature that no quest's need
// names, a fourth node of the same quest without it, and another quest at the camp
void CreatureMemory()
{
    constexpr std::uint8_t LEVEL = 10;
    constexpr std::uint32_t GUARD = FIRST_CREATURE;
    constexpr std::uint32_t PREY = FIRST_CREATURE + 1;
    constexpr std::uint32_t OTHER_PREY = FIRST_CREATURE + 2;
    constexpr std::uint32_t QUEST = FIRST_QUEST;
    constexpr std::uint32_t OTHER = FIRST_QUEST + 1;
    constexpr std::uint32_t NOBODY = FIRST_NPC + 90;  // a giver without a spawn: no take is listed
    constexpr std::uint32_t OPEN_NODE = 4;
    constexpr std::uint32_t AT = 5000;
    constexpr std::uint32_t FIRST_PAUSE = FailureBook::FIRST_PAUSE_MS;
    World world;
    for (std::uint32_t id = 1; id <= 5; ++id)
    {
        world.Node(id, 100.0f * static_cast<float>(id - 1));
        if (id > 1)
            world.Link(id - 1, id);
    }
    for (std::uint32_t const camp : {1u, 2u, 3u})
    {
        world.Spawn(camp, PREY, 4);
        world.Spawn(camp, OTHER_PREY, 4);
        world.Spawn(camp, GUARD);
    }
    world.Spawn(OPEN_NODE, PREY, 4);
    world.Npc(5, FIRST_NPC);
    world.Quest(QUEST, 2, {{PREY, 40}}, NOBODY, FIRST_NPC);
    world.Quest(OTHER, 2, {{OTHER_PREY, 40}}, NOBODY, FIRST_NPC);
    Check(world.Plant(), "creature memory: the graph plants");

    auto const when = [](std::uint32_t ms, std::uint8_t level = LEVEL)
    {
        GoalApply::FailedAt at;
        at.nowMs = ms;
        at.gameMs = ms;
        at.level = level;
        return at;
    };
    auto const refused = [&when](GoalApply::BotGoals& goals, std::uint32_t orders)
    {
        std::vector<std::uint32_t> const quests{QUEST};
        std::vector<std::uint32_t> const creatures{GUARD};
        std::vector<GoalApply::Marked> written;
        for (std::uint32_t i = 0; i < orders; ++i)
            written = GoalApply::NoteShutBy(goals, quests, 1, creatures, when(AT));
        return written;
    };
    // The nodes at which the route works the quest's kills
    auto const worked = [](Goals::RoutePlan const& route, std::uint32_t quest)
    {
        std::vector<std::uint32_t> nodes;
        for (QuestOrder const& order : route.orders)
            for (QuestOrderNeed const& need : order.expected)
                if (need.quest == quest && need.objective == 0)
                    nodes.push_back(order.node);
        std::sort(nodes.begin(), nodes.end());
        return nodes;
    };
    auto const bot = [&world](std::uint64_t guid, GoalApply::BotGoals const& goals, std::vector<QuestSlot> log,
                              std::uint32_t ms = AT + 1, std::uint8_t level = LEVEL)
    {
        Bot made = MakeBot(world, guid, level, 1, std::move(log));
        made.situation.remembered = GoalApply::RememberedNodes(goals, level, ms, ms);
        return made;
    };
    auto const lone = [&world](Bot const& made)
    {
        std::vector<Bot> const bots = {made};
        std::vector<GroupRoute::Member> const members = MembersOf(world, bots);
        return GoalRoute::Build(world.graph, *world.targets, members[0].search, bots[0].snapshot, bots[0].context,
                                bots[0].situation);
    };
    auto const inCamp = [](std::vector<std::uint32_t> const& nodes)
    { return !nodes.empty() && nodes.front() < OPEN_NODE; };
    using Nodes = std::vector<std::uint32_t>;

    GoalApply::BotGoals const clean;
    GoalApply::BotGoals twice;
    bool const notYet = refused(twice, 2).empty();
    Check(notYet && inCamp(worked(lone(bot(11, twice, {Slot(QUEST)})), QUEST)),
          "creature memory: two refusals leave the camp open");

    GoalApply::BotGoals goals;
    bool const written = refused(goals, 3) == std::vector<GoalApply::Marked>{{GUARD, false}};
    Goals::RoutePlan const closed = lone(bot(11, goals, {Slot(QUEST)}));
    Check(written && worked(closed, QUEST) == Nodes{OPEN_NODE},
          "creature memory: the third refusal closes the three nodes beside the creature, not the fourth (" +
              OrdersText(closed) + ")");
    Goals::RoutePlan const other = lone(bot(11, goals, {Slot(QUEST), Slot(OTHER)}));
    Check(worked(other, OTHER).empty() && worked(other, QUEST) == Nodes{OPEN_NODE},
          "creature memory: they are closed for another quest too (" + OrdersText(other) + ")");
    Check(inCamp(worked(lone(bot(11, goals, {Slot(QUEST)}, AT + 1, LEVEL + 1)), QUEST)) &&
              inCamp(worked(lone(bot(11, goals, {Slot(QUEST)}, AT + FIRST_PAUSE)), QUEST)) &&
              !inCamp(worked(lone(bot(11, goals, {Slot(QUEST)}, AT + FIRST_PAUSE - 1)), QUEST)),
          "creature memory: a level gained opens the camp, and so does the end of the pause");
    GoalApply::BotGoals credited = goals;
    auto const holds = [&world](std::uint32_t node)
    {
        return [&world, node](std::uint32_t creature)
        {
            std::uint32_t const one[] = {creature};
            return NodeRoute::HoldsCreature(*world.targets, node, one);
        };
    };
    GoalApply::NoteNodeSuccess(credited, OPEN_NODE, {}, LEVEL, AT + 1, holds(OPEN_NODE));
    bool const foreign = worked(lone(bot(11, credited, {Slot(QUEST)})), QUEST) == Nodes{OPEN_NODE};
    GoalApply::NoteNodeSuccess(credited, 3, {}, LEVEL, AT + 1, holds(3));  // the mark names node 1 alone
    Check(foreign && inCamp(worked(lone(bot(11, credited, {Slot(QUEST)})), QUEST)),
          "creature memory: a credit at a node beside the creature opens the camp, one at the open node does not");

    // BA12: a creature no node holds stands before the places of two quests. The three orders it shut close their nodes
    // for both quests, and a fourth closes its own at once
    {
        constexpr std::uint32_t BLOCKER = FIRST_CREATURE + 9;
        GoalApply::BotGoals before;
        auto const shuts = [&](std::uint32_t quest, std::uint32_t node, std::uint32_t ms)
        {
            std::vector<std::uint32_t> const quests{quest};
            std::vector<std::uint32_t> const creatures{BLOCKER};
            return GoalApply::NoteShutBy(before, quests, node, creatures, when(ms));
        };
        std::vector<QuestSlot> const two = {Slot(QUEST), Slot(OTHER)};
        bool const count = shuts(QUEST, 1, AT).empty() && shuts(OTHER, 2, AT).empty() &&
                           inCamp(worked(lone(bot(11, before, two)), QUEST)) &&
                           shuts(QUEST, 3, AT) == std::vector<GoalApply::Marked>{{BLOCKER, false}};
        Goals::RoutePlan const three = lone(bot(11, before, two));
        Check(
            count && worked(three, QUEST) == Nodes{OPEN_NODE} && worked(three, OTHER).empty(),
            "creature before places: three orders of two quests close all three nodes for both, a node elsewhere stays "
            "open (" +
                OrdersText(three) + ")");
        std::vector<Bot> const party = {bot(11, clean, two), bot(12, before, two)};
        GroupRoute::Plan const shared = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, party));
        Check(worked(shared.route, QUEST) == Nodes{OPEN_NODE} && worked(shared.route, OTHER).empty(),
              "creature before places: one member's mark closes them for the group (" + OrdersText(shared.route) + ")");
        std::uint32_t const later = AT + FIRST_PAUSE / 2;
        std::uint64_t const oldKey = QuestGroupKey::InputsKey(party[1].snapshot, party[1].situation, nullptr);
        bool const joins = shuts(QUEST, OPEN_NODE, later) == std::vector<GoalApply::Marked>{{BLOCKER, true}} &&
                           shuts(QUEST, 5, later) == std::vector<GoalApply::Marked>{{BLOCKER, true}};
        Bot const joinedBot = bot(12, before, two);
        Check(joins && lone(bot(11, before, two, later)).orders.empty() &&
                  QuestGroupKey::InputsKey(joinedBot.snapshot, joinedBot.situation, nullptr) != oldKey,
              "creature before places: a fourth node shut while the mark holds is closed at once, also for the group");
        QuestSlot ready = Slot(QUEST, 40);
        ready.state = QuestPlan::SLOT_COMPLETE;
        Check(!lone(bot(11, before, {ready}, later)).orders.empty(),
              "creature before places: the hand-in at a node the mark names stays open");
        Check(!lone(bot(11, before, two, AT + FIRST_PAUSE)).orders.empty(),
              "creature before places: the mark ends when it did, the later nodes with it (mutant: the end moves with "
              "each node)");
    }

    // A quest without any node left gives no stop: the bot works the other one, and a finished one is handed in
    GoalApply::BotGoals nothingLeft = goals;
    std::vector<std::uint32_t> const quests{QUEST};
    for (std::uint32_t i = 0; i < 2; ++i)
        GoalApply::NoteKilledBy(nothingLeft, quests, OPEN_NODE, PREY, when(AT));
    Check(lone(bot(11, nothingLeft, {Slot(QUEST)})).orders.empty(),
          "creature memory: a quest with no open node gives no stop");
    QuestSlot done = Slot(QUEST, 40);
    done.state = QuestPlan::SLOT_COMPLETE;
    std::vector<std::uint32_t> const atEnder{FIRST_NPC};
    Bot handsIn = bot(11, nothingLeft, {done});
    handsIn.situation.remembered.creatures = atEnder;
    Check(!lone(handsIn).orders.empty(), "creature memory: a hand-in beside the creature stays open");

    // In a group one member's entry counts for all
    std::vector<QuestSlot> const log = {Slot(QUEST)};
    auto const group = [&](GoalApply::BotGoals const& second)
    {
        std::vector<Bot> const bots = {bot(11, clean, log), bot(12, second, log), bot(13, clean, log)};
        return GroupRoute::Build(world.graph, *world.targets, MembersOf(world, bots));
    };
    GroupRoute::Plan const open = group(clean);
    GroupRoute::Plan const kept = group(goals);
    Check(inCamp(worked(open.route, QUEST)) && worked(kept.route, QUEST) == Nodes{OPEN_NODE},
          "creature memory: a group in which one member holds the entry works the open node (" +
              OrdersText(kept.route) + ")");
    NodeMemory joined;
    GroupRoute::Detail::JoinMemory(joined, NodeMemory{{1}, {}, {}, {}, {}, {}, {5, 7}});
    GroupRoute::Detail::JoinMemory(joined, NodeMemory{{2, 1}, {}, {}, {}, {}, {}, {3, 5}});
    GroupRoute::Detail::SortMemory(joined);
    Check(joined.creatures == std::vector<std::uint32_t>{3, 5, 7} && joined.dry == Nodes{1, 2},
          "creature memory: the members' marks are joined, each once");
    Check(QuestGroupKey::DangerKey(bot(11, goals, log).situation) !=
              QuestGroupKey::DangerKey(bot(11, clean, log).situation),
          "creature memory: a new entry marks the group's plan old");
}
}  // namespace

// Groups and guilds WS3a: elite quests against the party's fight strength. Level-10 members at the login prior and full
// health (elite-quest selftest's planted cases): one holds a normal target of its level and lacks one member against an
// elite two levels up; two hold that elite and lack one against an elite six levels up; a boss is beyond a full party
bool Listed(GroupRoute::Plan const& plan, std::uint32_t quest)
{
    return std::binary_search(plan.eliteListed.begin(), plan.eliteListed.end(), quest);
}

std::uint32_t OfferedSlots(GroupRoute::Plan const& plan, std::uint32_t quest)
{
    auto const it = std::find_if(plan.route.eliteOffers.begin(), plan.route.eliteOffers.end(),
                                 [quest](Goals::EliteOffer const& offer) { return offer.quest == quest; });
    return it == plan.route.eliteOffers.end() ? 0 : it->slots;
}

std::string EliteText(GroupRoute::Plan const& plan)
{
    std::string text = "listed";
    for (std::uint32_t const quest : plan.eliteListed)
        text += " " + std::to_string(quest);
    text += ", offered";
    for (Goals::EliteOffer const& offer : plan.route.eliteOffers)
        text += " " + std::to_string(offer.quest) + "x" + std::to_string(offer.slots);
    return text;
}

void EliteReach();

void EliteQuests()
{
    constexpr std::uint8_t LEVEL = 10;
    constexpr std::uint32_t NORMAL = FIRST_QUEST;  // elite flag, a normal target of the party's level
    constexpr std::uint32_t ELITE_UP = FIRST_QUEST + 1;
    constexpr std::uint32_t ELITE_FAR = FIRST_QUEST + 2;
    constexpr std::uint32_t BOSS = FIRST_QUEST + 3;
    constexpr std::uint32_t DUNGEON = FIRST_QUEST + 4;  // a normal target, but a dungeon quest
    World world;
    for (std::uint32_t id = 1; id <= 4; ++id)
    {
        world.Node(id, 300.0f * static_cast<float>(id - 1));
        if (id > 1)
            world.Link(id - 1, id);
    }
    world.Spawn(3, FIRST_CREATURE, 8);
    world.Npc(2, FIRST_NPC);
    auto const quest = [&world](std::uint32_t id, std::uint16_t flags, std::uint8_t level, AwarenessRules::Rank rank)
    {
        world.Quest(id, 2, {{FIRST_CREATURE, 4}}, FIRST_NPC, FIRST_NPC, flags);
        world.gather.quests.back().foeLevel = level;
        world.gather.quests.back().foeRank = static_cast<std::uint8_t>(rank);
    };
    quest(NORMAL, QuestFlag::ELITE, LEVEL, AwarenessRules::Rank::Normal);
    quest(ELITE_UP, QuestFlag::ELITE, LEVEL + 2, AwarenessRules::Rank::Elite);
    quest(ELITE_FAR, QuestFlag::ELITE, LEVEL + 6, AwarenessRules::Rank::Elite);
    quest(BOSS, QuestFlag::ELITE, LEVEL, AwarenessRules::Rank::Boss);
    quest(DUNGEON, QuestFlag::ELITE | QuestFlag::DUNGEON, LEVEL, AwarenessRules::Rank::Normal);
    Check(world.Plant(), "elite: the graph plants");

    std::vector<Bot> const lone = {MakeBot(world, 41, LEVEL, 1, {})};
    GroupRoute::Plan const one = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, lone));
    Check(Listed(one, NORMAL) && !OfferedSlots(one, NORMAL),
          "elite: a lone bot lists the elite quest whose normal target it holds (" + EliteText(one) + ")");
    // WS20b (WS.80): the slots are counted at the band's floor, 4 levels down: 2 where 1 at the party's level did
    Check(!Listed(one, ELITE_UP) && OfferedSlots(one, ELITE_UP) == 2,
          "elite: a lone bot below an elite two levels up lists none of it and gets the offer, 2 slots (" +
              EliteText(one) + ")");

    std::vector<Bot> const pair = {MakeBot(world, 42, LEVEL, 1, {}), MakeBot(world, 43, LEVEL, 1, {})};
    GroupRoute::Plan const two = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, pair));
    Check(Listed(two, NORMAL) && Listed(two, ELITE_UP) && !OfferedSlots(two, ELITE_UP),
          "elite: a pair that holds lists the quest and gets no offer (" + EliteText(two) + ")");
    Check(!Listed(two, ELITE_FAR) && OfferedSlots(two, ELITE_FAR) == 2,
          "elite: a pair below an elite six levels up lists none of it and gets the offer, 2 slots (" + EliteText(two) +
              ")");
    Check(!Listed(one, BOSS) && !OfferedSlots(one, BOSS) && !Listed(two, BOSS) && !OfferedSlots(two, BOSS) &&
              !Listed(one, DUNGEON) && !OfferedSlots(one, DUNGEON) && !Listed(two, DUNGEON) &&
              !OfferedSlots(two, DUNGEON),
          "elite: a boss beyond a full party and a dungeon quest are neither listed nor offered (" + EliteText(one) +
              " | " + EliteText(two) + ")");
    // WS17e (WS.50): the pair's stop with the elite above each of them is a party stop for both; one away, the side is
    // the one present: it lists none of that quest and gets the offer
    auto const partyAt = [](GroupRoute::Plan const& plan, std::uint32_t quest, std::size_t member)
    {
        for (std::size_t s = 0; s < plan.route.orders.size(); ++s)
            for (QuestOrderNeed const& need : plan.route.orders[s].expected)
                if (need.quest == quest && member < plan.members.size() &&
                    s < plan.members[member].route.party.size() && plan.members[member].route.party[s])
                    return true;
        return false;
    };
    Check(partyAt(two, ELITE_UP, 0) && partyAt(two, ELITE_UP, 1),
          "elite (WS17e): the pair's stop of the elite above each alone is a party stop for both");
    std::vector<GroupRoute::Member> halfAway = MembersOf(world, pair);
    halfAway[1].away = true;
    GroupRoute::Plan const halved = GroupRoute::Build(world.graph, *world.targets, halfAway);
    std::array<EliteQuest::Fighter, 1> const oneFighter{GoalRoute::FighterOf(pair[0].snapshot)};
    Check(!Listed(halved, ELITE_UP) && OfferedSlots(halved, ELITE_UP) == 2 &&
              halved.side.Ours() == EliteQuest::FightStrength(oneFighter).Ours() && halved.side.size == 1 &&
              two.side.size == 2,
          "elite (WS17e): one of the pair away, the side is the one present: none of the elite listed, 2 slots "
          "offered (" +
              EliteText(halved) + ")");
    // MarkParty's elite rule by itself, at the creatures' node and no danger: a normal target no, the elite above one
    // yes, a dungeon quest never; a member strong enough alone no
    auto const orderOf = [](std::uint32_t quest)
    {
        QuestOrder order;
        order.node = 3;
        QuestOrderNeed need;
        need.quest = quest;
        need.objective = 0;
        order.expected.push_back(need);
        return order;
    };
    constexpr std::uint32_t PLAIN_FAR = FIRST_QUEST + 9;  // no elite or group flag, its target far above
    QuestGather gather = world.gather;
    QuestRecord plain;
    plain.id = PLAIN_FAR;
    plain.foeLevel = LEVEL + 6;
    plain.foeRank = static_cast<std::uint8_t>(AwarenessRules::Rank::Elite);
    QuestObjective kill;
    kill.kind = ObjectiveKind::Kill;
    kill.target = FIRST_CREATURE;
    kill.count = 4;
    plain.objectives.push_back(kill);
    gather.quests.push_back(plain);
    QuestIndex const index = QuestIndex::Build(gather);
    std::vector<QuestOrder> const stops = {orderOf(NORMAL), orderOf(ELITE_UP), orderOf(DUNGEON), orderOf(PLAIN_FAR)};
    std::array<EliteQuest::Fighter, 1> const fresh{EliteQuest::Fighter{0, 100, LEVEL}};
    std::array<EliteQuest::Fighter, 1> const mighty{EliteQuest::Fighter{2000, 100, LEVEL}};
    std::vector<EliteQuest::Party> const alone = {EliteQuest::FightStrength(fresh), EliteQuest::FightStrength(mighty)};
    std::vector<GroupRoute::MemberRoute> routes(2);
    GroupRoute::Detail::MarkParty(index, stops, {}, alone, 0, routes);
    Check(routes[0].party == std::vector<bool>{false, true, false, false} &&
              routes[1].party == std::vector<bool>{false, false, false, false},
          "elite (WS17e): the elite rule marks the stop of the elite above the member alone, not a normal target, not "
          "a dungeon quest, not a quest with no elite or group flag, not for a member that holds it alone");
    GroupRoute::Plan const closed =
        GroupRoute::Build(world.graph, *world.targets, MembersOf(world, pair), {}, nullptr, false);
    Check(closed.eliteListed.empty() && closed.route.eliteOffers.empty(),
          "elite: without eliteAllowed a group lists and offers none (" + EliteText(closed) + ")");

    // WS20b (WS.80): the offer stands at the target's node, the creatures' node 3, with the first search's way there
    auto const offerOf = [](GroupRoute::Plan const& plan, std::uint32_t quest)
    {
        auto const it = std::find_if(plan.route.eliteOffers.begin(), plan.route.eliteOffers.end(),
                                     [quest](Goals::EliteOffer const& offer) { return offer.quest == quest; });
        return it == plan.route.eliteOffers.end() ? Goals::EliteOffer{} : *it;
    };
    Goals::EliteOffer const atElite = offerOf(one, ELITE_UP);
    Check(atElite.place.map == MAP && Near(atElite.place.x, world.PlaceOf(3).x) && Near(atElite.place.y, 0.0f) &&
              Near(atElite.walkMinutes, 600.0f / RUN_SPEED / 60.0f),
          "elite (WS20b): the offer stands at the target's node with the way there (" +
              std::to_string(atElite.place.x) + ", " + std::to_string(atElite.walkMinutes) + " min)");
    // Held in the log: a lone bot below its target lists none of its needs and gets the offer; a pair works it
    std::vector<Bot> const holder = {MakeBot(world, 44, LEVEL, 1, {Slot(ELITE_UP)})};
    GroupRoute::Plan const held = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, holder));
    Check(!Listed(held, ELITE_UP) && OfferedSlots(held, ELITE_UP) == 2,
          "elite: a lone bot holding an elite quest above it lists none of it and gets the offer (" + EliteText(held) +
              ")");
    std::vector<Bot> const holders = {MakeBot(world, 45, LEVEL, 1, {Slot(ELITE_UP)}), MakeBot(world, 46, LEVEL, 1, {})};
    GroupRoute::Plan const heldTwo = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, holders));
    Check(Listed(heldTwo, ELITE_UP) && !OfferedSlots(heldTwo, ELITE_UP),
          "elite: a pair one of whom holds the elite quest lists it (" + EliteText(heldTwo) + ")");
    // PX13: a lone bot is read unhurt, as its executor reads its log: its health changes neither list nor offer
    std::vector<Bot> hurt = {MakeBot(world, 47, LEVEL, 1, {})};
    hurt.front().snapshot.healthPct = 30;
    GroupRoute::Plan const weak = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, hurt));
    Check(
        Listed(weak, NORMAL) && !OfferedSlots(weak, NORMAL),
        "elite (PX13): a lone bot at 30 % health lists the normal target's quest, as unhurt (" + EliteText(weak) + ")");
}

// Groups and guilds WS20b (WS.80) invariants 1 and 5: an elite offer only for a quest whose target a node of the bot's
// map holds within the near route's reach (the first search's seconds within its bound), at the nearest such node by
// that search. Planted: nodes 1-3 linked 300 yd apart, the bot at node 1; a quest's target at node 3 (near), at node 2
// and 3 (two nodes: the nearer), at an unlinked node (no way), past a 30 km link (beyond the bound) and on another
// map: only the first two are offered. A pair, the second member too weak to change the party, and the bot's own
// route at node 1 list the same offers at the same places (invariant 5)
void EliteReach()
{
    constexpr std::uint8_t LEVEL = 10;
    constexpr std::uint32_t NEAR_Q = FIRST_QUEST + 20;
    constexpr std::uint32_t TWO_Q = FIRST_QUEST + 21;
    constexpr std::uint32_t NOWAY_Q = FIRST_QUEST + 22;
    constexpr std::uint32_t FAR_Q = FIRST_QUEST + 23;
    constexpr std::uint32_t OTHER_Q = FIRST_QUEST + 24;
    World world;
    world.Node(1, 0.0f);
    world.Node(2, 300.0f);
    world.Node(3, 600.0f);
    world.Node(4, 1200.0f);          // no link
    world.Node(5, 30600.0f);         // linked to 3: 30 km, past the search's bound
    world.Node(6, 600.0f, 0.0f, 1);  // another map
    world.Link(1, 2);
    world.Link(2, 3);
    world.Link(3, 5);
    world.Npc(1, FIRST_NPC);
    world.Spawn(3, FIRST_CREATURE, 4);
    world.Spawn(2, FIRST_CREATURE + 1, 4);
    world.Spawn(3, FIRST_CREATURE + 1, 4);
    world.Spawn(4, FIRST_CREATURE + 2, 4);
    world.Spawn(5, FIRST_CREATURE + 3, 4);
    world.Spawn(6, FIRST_CREATURE + 4, 4);
    std::uint32_t creature = FIRST_CREATURE;
    for (std::uint32_t const id : {NEAR_Q, TWO_Q, NOWAY_Q, FAR_Q, OTHER_Q})
    {
        world.Quest(id, 2, {{creature++, 4}}, FIRST_NPC, FIRST_NPC, QuestFlag::ELITE);
        world.gather.quests.back().foeLevel = LEVEL + 2;
        world.gather.quests.back().foeRank = static_cast<std::uint8_t>(AwarenessRules::Rank::Elite);
    }
    // WSL3g (logic cost LG18): a normal quest of the bot's level whose target stands at node 2, no giver in the world
    constexpr std::uint32_t PLAIN_Q = FIRST_QUEST + 25;
    world.Spawn(2, FIRST_CREATURE + 5, 4);
    world.Quest(PLAIN_Q, 2, {{FIRST_CREATURE + 5, 4}}, FIRST_NPC + 7, FIRST_NPC + 7);
    world.gather.quests.back().foeLevel = LEVEL;
    Check(world.Plant(), "elite reach: the graph plants");
    auto const quests = [](std::vector<Goals::EliteOffer> const& offers)
    {
        std::vector<std::uint32_t> ids;
        for (Goals::EliteOffer const& offer : offers)
            ids.push_back(offer.quest);
        std::sort(ids.begin(), ids.end());
        return ids;
    };
    auto const text = [](std::vector<Goals::EliteOffer> const& offers)
    {
        std::string out;
        for (Goals::EliteOffer const& offer : offers)
            out += " " + std::to_string(offer.quest) + "x" + std::to_string(offer.slots) + "@" +
                   std::to_string(static_cast<int>(offer.place.x)) + "/" + std::to_string(offer.walkMinutes);
        return out;
    };
    auto const find = [](std::vector<Goals::EliteOffer> const& offers, std::uint32_t quest)
    {
        auto const it = std::find_if(offers.begin(), offers.end(),
                                     [quest](Goals::EliteOffer const& offer) { return offer.quest == quest; });
        return it == offers.end() ? Goals::EliteOffer{} : *it;
    };

    // In the log or a take: the same rule
    std::vector<Bot> const lone = {MakeBot(world, 61, LEVEL, 1, {Slot(NEAR_Q), Slot(NOWAY_Q), Slot(OTHER_Q)})};
    std::vector<GroupRoute::Member> const loneMembers = MembersOf(world, lone);
    GroupRoute::Plan const grouped = GroupRoute::Build(world.graph, *world.targets, loneMembers);
    Goals::RoutePlan const own = GoalRoute::Build(world.graph, *world.targets, loneMembers[0].search, lone[0].snapshot,
                                                  lone[0].context, lone[0].situation);
    std::vector<std::uint32_t> const reached = {NEAR_Q, TWO_Q};
    Goals::EliteOffer const nearOffer = find(own.eliteOffers, NEAR_Q);
    Goals::EliteOffer const twoOffer = find(own.eliteOffers, TWO_Q);
    Check(quests(own.eliteOffers) == reached && quests(grouped.route.eliteOffers) == reached,
          "elite reach (WS20b invariant 1): only the quests whose target lies within the near route's reach on the "
          "bot's map are offered, none with no way, beyond the bound or on another map (own:" +
              text(own.eliteOffers) + " | group of one:" + text(grouped.route.eliteOffers) + ")");
    Check(Near(nearOffer.place.x, 600.0f) && nearOffer.place.map == MAP && Near(twoOffer.place.x, 300.0f) &&
              twoOffer.walkMinutes < nearOffer.walkMinutes && Near(twoOffer.walkMinutes, 300.0f / RUN_SPEED / 60.0f),
          "elite reach (WS20b invariant 1): an offer carries its nearest target node's place and the way there (" +
              text(own.eliteOffers) + ")");

    // Invariant 5: a pair whose second member adds nothing to hold lists the same offers at the same places
    std::vector<Bot> pair = {lone[0], MakeBot(world, 62, LEVEL, 1, {})};
    pair[1].snapshot.healthPct = 1;
    GroupRoute::Plan const two = GroupRoute::Build(world.graph, *world.targets, MembersOf(world, pair));
    bool same = quests(two.route.eliteOffers) == quests(own.eliteOffers);
    for (Goals::EliteOffer const& offer : own.eliteOffers)
    {
        Goals::EliteOffer const member = find(two.route.eliteOffers, offer.quest);
        same = same && member.place.map == offer.place.map && Near(member.place.x, offer.place.x) &&
               Near(member.place.y, offer.place.y) && Near(member.walkMinutes, offer.walkMinutes);
    }
    for (Goals::EliteOffer const& offer : grouped.route.eliteOffers)
    {
        Goals::EliteOffer const alone = find(own.eliteOffers, offer.quest);
        same = same && alone.slots == offer.slots && Near(alone.place.x, offer.place.x) &&
               Near(alone.walkMinutes, offer.walkMinutes);
    }
    Check(same,
          "elite reach (WS20b invariant 5): a group's member lists the same offers as the bot alone at its "
          "place (own:" +
              text(own.eliteOffers) + " | pair:" + text(two.route.eliteOffers) + ")");

    // WSL3g (logic cost LG18): the reach on the wide search, which ends once the nodes it is asked for are settled.
    // Asked for node 2 alone, the first search is asked for the reach's nodes too: their seconds are those of the
    // whole search, and it still ends early (node 5, 30 km on, unsettled). A later search and a search asked for
    // every node go on as asked (mutant: only node 2 asked, the search ends there and node 3 reads unsearched)
    auto const indexOf = [&world](std::uint32_t id) { return world.graph.IndexOfId(id); };
    NodeRoute::Search const& inner = loneMembers[0].search;
    std::vector<std::vector<std::uint32_t>> passed;  // the nodes each search was asked for
    NodeRoute::Search const probe =
        [&inner, &passed](Place const& from, float boundSeconds, std::span<std::uint32_t const> wanted)
    {
        passed.emplace_back(wanted.begin(), wanted.end());
        return inner(from, boundSeconds, wanted);
    };
    TravelRoute::NodeCosts const whole = inner(world.PlaceOf(1), TravelRoute::UNREACHED, {});
    GoalRoute::EliteReach reach;
    reach.nodes = {{indexOf(3)}, {indexOf(2), indexOf(3)}};
    NodeRoute::Search const reaching = GoalRoute::ReachingSearch(probe, reach);
    std::array<std::uint32_t, 1> const listed{indexOf(2)};
    TravelRoute::NodeCosts const first = reaching(world.PlaceOf(1), TravelRoute::UNREACHED, listed);
    bool reachSame = reach.seconds.size() == reach.nodes.size();
    std::string reachText;
    for (std::size_t i = 0; reachSame && i < reach.nodes.size(); ++i)
        for (std::size_t j = 0; j < reach.nodes[i].size(); ++j)
        {
            reachSame =
                reachSame && j < reach.seconds[i].size() && reach.seconds[i][j] == whole.seconds[reach.nodes[i][j]];
            reachText += " " + std::to_string(j < reach.seconds[i].size() ? reach.seconds[i][j] : -2.0f) + "/" +
                         std::to_string(whole.seconds[reach.nodes[i][j]]);
        }
    Check(reachSame && first.cut && !TravelRoute::Searched(first.seconds[indexOf(5)]) &&
              TravelRoute::Searched(whole.seconds[indexOf(5)]),
          "elite reach (WSL3g, LG18): the wide search asked for other nodes reads the reach's nodes at the whole "
          "search's seconds and still ends before the graph is settled (reach/whole:" +
              reachText + "; cut " + std::to_string(first.cut) + ")");
    std::size_t const asked = passed.size();
    reaching(world.PlaceOf(2), TravelRoute::UNREACHED, listed);
    GoalRoute::EliteReach everyReach;
    everyReach.nodes = reach.nodes;
    GoalRoute::ReachingSearch(probe, everyReach)(world.PlaceOf(1), TravelRoute::UNREACHED, {});
    Check(asked == 1 && passed.size() == 3 && passed[0].size() == 4 &&
              passed[1] == std::vector<std::uint32_t>{indexOf(2)} && passed[2].empty() &&
              everyReach.seconds == reach.seconds,
          "elite reach (WSL3g, LG18): only the first search is asked for the reach's nodes; a later one and one asked "
          "for every node go on as asked");

    // The far lane's build (its first search the wide one, asked for the nodes its first look lists: node 2 of the
    // normal quest) offers what the build on whole searches offers, at the same places (mutant: the reach's search
    // passes on only the listed nodes, so the first search ends at node 2 and node 3 reads unsearched)
    GoalRoute::Depth wide;
    wide.farPlaces = 1;
    std::vector<Bot> const wideBot = {MakeBot(world, 63, LEVEL, 1, {Slot(NEAR_Q), Slot(PLAIN_Q)})};
    std::vector<GroupRoute::Member> wideMembers = MembersOf(world, wideBot);
    std::vector<GroupRoute::Member> wholeMembers = wideMembers;
    wholeMembers[0].search =
        [inner = wideMembers[0].search](Place const& from, float boundSeconds, std::span<std::uint32_t const>)
    { return inner(from, boundSeconds, {}); };
    passed.clear();
    wideMembers[0].search = [inner = wideMembers[0].search, &passed](Place const& from, float boundSeconds,
                                                                     std::span<std::uint32_t const> wanted)
    {
        passed.emplace_back(wanted.begin(), wanted.end());
        return inner(from, boundSeconds, wanted);
    };
    Goals::RoutePlan const wideOwn =
        GoalRoute::Build(world.graph, *world.targets, wideMembers[0].search, wideBot[0].snapshot, wideBot[0].context,
                         wideBot[0].situation, {}, nullptr, wide);
    bool const listedAsked =
        !passed.empty() && !passed.front().empty() &&
        std::find(passed.front().begin(), passed.front().end(), indexOf(2)) != passed.front().end();
    Goals::RoutePlan const wholeOwn =
        GoalRoute::Build(world.graph, *world.targets, wholeMembers[0].search, wideBot[0].snapshot, wideBot[0].context,
                         wideBot[0].situation, {}, nullptr, wide);
    GroupRoute::Plan const wideGroup = GroupRoute::Build(world.graph, *world.targets, wideMembers, wide);
    GroupRoute::Plan const wholeGroup = GroupRoute::Build(world.graph, *world.targets, wholeMembers, wide);
    auto const sameOffers = [&find](std::vector<Goals::EliteOffer> const& a, std::vector<Goals::EliteOffer> const& b)
    {
        bool equal = a.size() == b.size();
        for (Goals::EliteOffer const& offer : a)
        {
            Goals::EliteOffer const other = find(b, offer.quest);
            equal = equal && other.quest == offer.quest && other.slots == offer.slots &&
                    other.place.map == offer.place.map && Near(other.place.x, offer.place.x) &&
                    Near(other.walkMinutes, offer.walkMinutes);
        }
        return equal;
    };
    Check(listedAsked && quests(wideOwn.eliteOffers) == reached &&
              sameOffers(wideOwn.eliteOffers, wholeOwn.eliteOffers) &&
              sameOffers(wideGroup.route.eliteOffers, wholeGroup.route.eliteOffers) &&
              sameOffers(wideGroup.route.eliteOffers, wideOwn.eliteOffers),
          "elite reach (WSL3g, LG18): with the far lane the offers on the wide search ended at its listed nodes are "
          "those on whole searches, alone and as a group of one (asked " +
              std::to_string(listedAsked) + "; wide:" + text(wideOwn.eliteOffers) +
              " | whole:" + text(wholeOwn.eliteOffers) + " | group:" + text(wideGroup.route.eliteOffers) + ")");

    // Groups-2 GR6 (the WSL3g landing's note): the same for two members that start in different places. At the group's
    // start every member's search is asked for the listed nodes and the reach's, not only the slowest's (mutant: the
    // group's search passes the others no nodes: their searches go on as whole ones and the check of what they were
    // asked fails), and the offers are those on whole searches
    // (the second adds nothing to hold, as in invariant 5, so the pair lacks slots and offers)
    std::vector<Bot> twoBots = {MakeBot(world, 64, LEVEL, 1, {Slot(NEAR_Q), Slot(PLAIN_Q)}, RUN_SPEED / 2.0f),
                                MakeBot(world, 65, LEVEL, 2, {})};
    twoBots[1].snapshot.healthPct = 1;
    std::vector<GroupRoute::Member> wideTwo = MembersOf(world, twoBots);
    std::vector<GroupRoute::Member> wholeTwo = wideTwo;
    std::array<std::vector<std::vector<std::uint32_t>>, 2> askedOf;  // per member: the nodes each search was asked for
    for (std::size_t i = 0; i < wideTwo.size(); ++i)
    {
        wholeTwo[i].search =
            [inner = wideTwo[i].search](Place const& from, float boundSeconds, std::span<std::uint32_t const>)
        { return inner(from, boundSeconds, {}); };
        wideTwo[i].search = [inner = wideTwo[i].search, &askedOf, i](Place const& from, float boundSeconds,
                                                                     std::span<std::uint32_t const> wanted)
        {
            askedOf[i].emplace_back(wanted.begin(), wanted.end());
            return inner(from, boundSeconds, wanted);
        };
    }
    GroupRoute::Plan const wideBoth = GroupRoute::Build(world.graph, *world.targets, wideTwo, wide);
    GroupRoute::Plan const wholeBoth = GroupRoute::Build(world.graph, *world.targets, wholeTwo, wide);
    auto const firstAsked = [&](std::size_t member)
    {
        std::vector<std::uint32_t> const& nodes =
            askedOf[member].empty() ? std::vector<std::uint32_t>{} : askedOf[member].front();
        return std::find(nodes.begin(), nodes.end(), indexOf(2)) != nodes.end() &&
               std::find(nodes.begin(), nodes.end(), indexOf(3)) != nodes.end();
    };
    Check(wideBoth.slowest == 0 && firstAsked(0) && firstAsked(1) && quests(wideBoth.route.eliteOffers) == reached &&
              sameOffers(wideBoth.route.eliteOffers, wholeBoth.route.eliteOffers),
          "elite reach (GR6): a pair with the far lane: every member's search is asked for the listed nodes and the "
          "reach's at the group's start, and the offers are those on whole searches (slowest " +
              std::to_string(wideBoth.slowest) + "; calls " + std::to_string(askedOf[0].size()) + "/" +
              std::to_string(askedOf[1].size()) + "; first asked " + std::to_string(firstAsked(0)) + "/" +
              std::to_string(firstAsked(1)) + "; wide:" + text(wideBoth.route.eliteOffers) +
              " | whole:" + text(wholeBoth.route.eliteOffers) + ")");
}

// Groups-2 GR24e: the constraint nozonedraw holds the zone balance's draws too: a far taste under it reads none (every
// zone draws 1), one without it the crowding pass's, and no crowding pass reads none
void ZoneDrawsHeld()
{
    std::vector<Planner::FarTaste::ZoneDraw> const crowding{{12, 0.5f, 0.4f}, {40, 2.0f, 3.0f}};
    Check(Planner::GoalRoute::DrawsFor(true, &crowding).empty(), "nozonedraw: the far taste reads no zone draws");
    std::vector<Planner::FarTaste::ZoneDraw> const free = Planner::GoalRoute::DrawsFor(false, &crowding);
    Check(
        free.size() == 2 && Planner::FarTaste::DrawOf(free, 12) == 0.5f && Planner::FarTaste::DrawOf(free, 40) == 2.0f,
        "a free bot reads the crowding pass's zone draws");
    Check(Planner::GoalRoute::DrawsFor(false, nullptr).empty(), "no crowding pass: no zone draws");
}

int main(int argc, char** argv)
{
    std::uint32_t seed = DEFAULT_SEED;
    if (argc > 1)
        seed = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
    MergeRules();
    CompanyQuest();
    SharedKill();
    SpawnsForAll();
    HelpOrder();
    SickShare();
    HelpNothing();
    HeldStops();
    ServiceStops();
    LessonsWaitForStop();
    LastPlanDues();
    FarStop();
    FarRule();
    FarWeigh();
    SlowestWalk();
    ShareTakes();
    ShareGreen();
    CraftQuestTaken();
    EliteQuests();
    EliteReach();
    LoneDanger();
    DangerMemory();
    CreatureMemory();
    FarFromMates();
    CampAsk();
    GeneratedWorlds(seed);
    UnchangedPlans();
    PersonPlans();
    PersonsAcross();
    ZoneDrawsHeld();
    std::printf("group-route: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
