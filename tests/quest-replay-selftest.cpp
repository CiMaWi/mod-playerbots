/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The replay of questing WQ16 and WQ17d, on travel graph nodes since questing-2 QS24d: where would the quest route
// (NodeRoute.h: NodeRoute::Build) have sent the user of the Westfall fixture
// (tests/fixtures/quest-replay/westfall-3301, WQ15)? For every moment of the fixture it builds the needs from the log
// as it stood and the route from the user's position, and prints its stops beside where the user went next, for stays
// of 2, 5 and 10 minutes and for the route without its rate test (StopRule::HorizonOnly). Prints only: no share is a
// pass mark (WQ.34, WQ.42). It fails on an unreadable fixture, a moment not processed or an internal sanity check.
// Nothing here reads the census.
//
// Notes: fields.tsv is `playerbots fields dump` of map 0's zones 40, 1581, 10 and 12 (lab13, QS24d part 3): one row
// per node, kind and entry (a key for area triggers and floors), with the node's point and its supply. Each row
// becomes its count of made-up spawns held by that node alone: the dump names no spawn, so one that two nodes hold
// counts at both; levels and elites are not read (a node's danger is awareness's, none here). The graph is the dump's
// nodes; the search is made up: straight yards x ROUTE_DETOUR at run speed to every node of map 0 within the bound,
// none within REFUSED_YARDS of REFUSED_X/Y. The fixture holds the log's open needs but not the quest index, so the
// needs are built here by the rules of Needs (kill: the creature; item: the corpses above SOURCE_CHANCE_FLOOR, else
// the objects) from sources.tsv, with one worth per credit (the unit is credits per minute). The givers and enders
// are made-up creatures at the quest events' points, held by every node within NODE_REACH_YARDS, else by a node of
// their own.
//
// Gone with the cells (QS24d): the field ranking and its sweeps (a field of one cell or nine, the crowd), a cell's
// hostiles, the walk budget, the near and far radius and the user's kills by cell; crowd.tsv is no longer read.
//
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Bot /I src/Mgr/Travel tests/quest-replay-selftest.cpp

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "NodeRoute.h"
#include "NodeTargets.h"
#include "TravelGraph.h"

using namespace Planner;
using namespace Planner::QuestFields;

namespace
{
using Row = std::vector<std::string>;

constexpr std::uint32_t MAP_ID = 0;
constexpr std::int64_t HAND_IN_ROUND_MIN = 3;     // quests handed in between a moment and the next work stay
constexpr float ROUTE_DETOUR = 1.3f;              // the made-up search: straight yards times this at run speed
constexpr float NODE_REACH_YARDS = 100.0f;        // QS.23's reach (walked there, straight here)
constexpr float AT_YARDS = NODE_REACH_YARDS;      // a stop at the user's next stay: its node within the reach of it
constexpr float BESIDE_YARDS = 200.0f;            // a stop beside it
constexpr std::uint32_t NPC_ENTRY = 0xE0000000u;  // the made-up givers and enders: this plus the place's index
constexpr float REFUSED_X = -9547.0f;  // the made-up search finds no way within REFUSED_YARDS of here: the farm east
constexpr float REFUSED_Y = -1403.0f;  // of Elwynn where the user handed in two quests (a named no_route)
constexpr float REFUSED_YARDS = 150.0f;
constexpr char const* REFUSED_NAME = "the farm east of Elwynn (-9547,-1403)";
constexpr float CHEAP_STOP_MINUTES = 1.0f;
constexpr float STAYS[] = {2.0f, Route::STAY_MINUTES, 10.0f};  // the stays swept; the default is DEFAULT_STAY's
constexpr std::size_t SWEPT = sizeof(STAYS) / sizeof(STAYS[0]);
constexpr std::size_t DEFAULT_STAY = 1;
// The moments WQ16's report named as missed by the ranking: a hand-in round, a target outside the radius, the user's
// field refused by risk (WQ17b's lone-rare rule has since lifted the last two refusals)
constexpr std::pair<int, char const*> WQ16_MISSES[] = {
    {18, "hand-in round"},      {19, "hand-in round"},      {21, "hand-in round"},
    {1, "outside the radius"},  {23, "outside the radius"}, {24, "outside the radius"},
    {28, "outside the radius"}, {22, "refused by risk"},    {29, "refused by risk"}};

int failed = 0;

void Fail(std::string const& what)
{
    ++failed;
    std::printf("FAIL: %s\n", what.c_str());
}

std::vector<Row> ReadTsv(std::string const& path)
{
    std::vector<Row> rows;
    std::ifstream in(path);
    if (!in)
    {
        Fail("cannot read " + path);
        return rows;
    }
    std::string line;
    bool header = true;
    while (std::getline(in, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (header)
        {
            header = false;
            continue;
        }
        Row row;
        std::size_t from = 0;
        while (true)
        {
            std::size_t const at = line.find('\t', from);
            row.push_back(line.substr(from, at == std::string::npos ? std::string::npos : at - from));
            if (at == std::string::npos)
                break;
            from = at + 1;
        }
        rows.push_back(std::move(row));
    }
    return rows;
}

std::string FirstLine(std::string const& path)
{
    std::ifstream in(path);
    std::string line;
    std::getline(in, line);
    if (!line.empty() && line.back() == '\r')
        line.pop_back();
    return line;
}

double Num(Row const& row, std::size_t at) { return at < row.size() ? std::atof(row[at].c_str()) : 0.0; }
std::int64_t Int(Row const& row, std::size_t at) { return static_cast<std::int64_t>(Num(row, at)); }

struct Moment
{
    int n{0};
    std::string kind;
    std::int64_t t{0};
    double minute{0};
    float x{0}, y{0};
    int level{0};
    int quests{0};
    int stay{0};
    float nextX{0}, nextY{0};  // the next stay's centre
};

struct Stay
{
    std::int64_t arr{0}, dep{0};
};

struct Walk
{
    double yards{0}, straight{0}, taxiMin{0};
};

struct SourceRow
{
    char kind;
    std::uint32_t entry;
    std::uint32_t item;
    float chance;
};

struct QuestEvent
{
    std::int64_t t{0};
    std::string type;  // QuestAccept, QuestDone, QuestAbandon
    std::uint32_t quest{0};
    float x{0}, y{0};
    std::string name;
};

// One row of the node dump: what a node holds of one kind and entry (c creature, o object), or one key of a place
// (a area trigger, f objective floor)
struct DumpRow
{
    std::uint32_t node{0};
    float x{0}, y{0}, z{0};
    char kind{'c'};
    std::uint64_t entry{0};
    std::uint32_t spawns{0};
    float weight{0};
    std::uint32_t medianRespawn{0};
};

struct Fixture
{
    std::vector<QuestEvent> questEvents;
    std::vector<Row> questRows;
    std::vector<Moment> moments;
    std::map<int, std::vector<Row>> needs;
    std::map<int, Stay> stays;
    std::map<int, Walk> walkTo;
    std::vector<SourceRow> sources;
    std::vector<DumpRow> dump;  // map 0's rows
};

bool Load(std::string const& dir, Fixture& f)
{
    for (Row const& r : ReadTsv(dir + "/moments.tsv"))
    {
        Moment m;
        m.n = static_cast<int>(Int(r, 0));
        m.kind = r[1];
        m.t = Int(r, 2);
        m.minute = Num(r, 3);
        m.x = static_cast<float>(Num(r, 5));
        m.y = static_cast<float>(Num(r, 6));
        m.level = static_cast<int>(Int(r, 7));
        m.quests = static_cast<int>(Int(r, 8));
        m.stay = static_cast<int>(Int(r, 9));
        m.nextX = static_cast<float>(Num(r, 12));
        m.nextY = static_cast<float>(Num(r, 13));
        f.moments.push_back(m);
    }
    for (Row const& r : ReadTsv(dir + "/needs.tsv"))
        f.needs[static_cast<int>(Int(r, 0))].push_back(r);
    for (Row const& r : ReadTsv(dir + "/stays.tsv"))
        f.stays[static_cast<int>(Int(r, 0))] = {Int(r, 1), Int(r, 2)};
    for (Row const& r : ReadTsv(dir + "/walks.tsv"))
        f.walkTo[static_cast<int>(Int(r, 1))] = {Num(r, 5), Num(r, 6), Num(r, 8)};
    for (Row const& r : ReadTsv(dir + "/events.tsv"))
        if (r.size() > 10 && (r[1] == "QuestAccept" || r[1] == "QuestDone" || r[1] == "QuestAbandon"))
            f.questEvents.push_back({Int(r, 0), r[1], static_cast<std::uint32_t>(Int(r, 3)),
                                     static_cast<float>(Num(r, 8)), static_cast<float>(Num(r, 9)), r[10]});
    f.questRows = ReadTsv(dir + "/quests.tsv");
    for (Row const& r : ReadTsv(dir + "/sources.tsv"))
        f.sources.push_back({r[0][0], static_cast<std::uint32_t>(Int(r, 1)), static_cast<std::uint32_t>(Int(r, 2)),
                             static_cast<float>(Num(r, 3) / 100.0)});
    std::string const fields = dir + "/fields.tsv";
    if (FirstLine(fields).rfind("map\tnode\tx\ty\tz\tkind\tentry\t", 0) != 0)
    {
        Fail(fields + " is no node dump (playerbots fields dump, questing-2 QS24d)");
        return false;
    }
    for (Row const& r : ReadTsv(fields))
    {
        if (r.size() < 16 || Int(r, 0) != static_cast<std::int64_t>(MAP_ID) || r[5].empty())
            continue;
        DumpRow d;
        d.node = static_cast<std::uint32_t>(Int(r, 1));
        d.x = static_cast<float>(Num(r, 2));
        d.y = static_cast<float>(Num(r, 3));
        d.z = static_cast<float>(Num(r, 4));
        d.kind = r[5][0];
        d.entry = std::strtoull(r[6].c_str(), nullptr, 10);
        d.spawns = static_cast<std::uint32_t>(Int(r, 10));
        d.weight = static_cast<float>(Num(r, 11));
        d.medianRespawn = static_cast<std::uint32_t>(Int(r, 15));
        f.dump.push_back(d);
    }
    return !f.moments.empty() && !f.dump.empty();
}

// The needs of a moment as Needs would make them from the log: a kill objective's creature, an item's corpses above
// the floor (the skins are not in the fixture), else its objects. Worth 1 a credit, so a worth is credits
std::vector<Need> NeedsOf(Fixture const& f, int moment)
{
    std::vector<Need> needs;
    auto const found = f.needs.find(moment);
    if (found == f.needs.end())
        return needs;
    for (Row const& r : found->second)
    {
        Need need;
        need.quest = static_cast<std::uint32_t>(Int(r, 4));
        need.objective = 0;
        need.left = static_cast<std::uint32_t>(Int(r, 3));
        need.worthPerCredit = 1.0f;
        std::uint32_t const entry = static_cast<std::uint32_t>(Int(r, 2));
        if (r[1] == "npc")
        {
            need.kind = NeedKind::Kill;
            need.seconds = Circuit::KILL_SECONDS;
            need.sources.push_back({FieldKind::Creature, entry, 1.0f});
        }
        else
        {
            need.seconds = Circuit::ITEM_SECONDS;
            bool corpses = false;
            for (SourceRow const& s : f.sources)
                corpses |= s.kind == 'c' && s.item == entry && s.chance >= SOURCE_CHANCE_FLOOR;
            need.kind = corpses ? NeedKind::Loot : NeedKind::Chest;
            for (SourceRow const& s : f.sources)
                if (s.item == entry && s.kind == (corpses ? 'c' : 'o') && s.chance >= SOURCE_CHANCE_FLOOR)
                    QuestFields::Detail::AddSource(need.sources, corpses ? FieldKind::Creature : FieldKind::Object,
                                                   s.entry, std::min(s.chance, 1.0f));
        }
        needs.push_back(std::move(need));
    }
    return needs;
}

struct RouteWorld
{
    QuestIndex index;
    TravelGraph graph;
    std::optional<NodeTargets> targets;
    std::map<std::uint32_t, std::string> names;
    Pricing pricing;
    std::size_t dumpNodes{0};
    std::size_t ownNodes{0};  // nodes of a made-up giver or ender with no dump node within the reach
    std::size_t spawns{0};
    std::size_t rows{0};
};

// The made-up index (the quests, the sources, the givers and enders at the events' points), the graph of the dump's
// nodes and the node targets of its rows and the givers and enders
bool MakeRouteWorld(Fixture const& f, RouteWorld& rw)
{
    SourceGather gather;
    std::set<std::pair<SourceKind, std::uint32_t>> owners;
    for (SourceRow const& s : f.sources)
    {
        if (s.kind != 'c' && s.kind != 'o')
            continue;
        SourceKind const kind = s.kind == 'o' ? SourceKind::Object : SourceKind::Corpse;
        LootRow row;
        row.lootId = s.entry;
        row.item = s.item;
        row.chance = s.chance * 100.0f;
        gather.tables[static_cast<std::size_t>(kind)].push_back(row);
        if (owners.insert({kind, s.entry}).second)
        {
            gather.owners.push_back({kind, s.entry, s.entry});
            SourceSpawn spawn;
            spawn.entry = s.entry;
            spawn.isObject = kind == SourceKind::Object;
            gather.spawns.push_back(spawn);
        }
    }
    rw.index.sources = SourceTable::Build(std::move(gather));

    std::map<std::uint32_t, QuestRecord> quests;
    for (Row const& r : f.questRows)
    {
        std::uint32_t const id = static_cast<std::uint32_t>(Int(r, 0));
        QuestRecord& quest = quests[id];
        quest.id = id;
        quest.level = static_cast<std::int32_t>(Int(r, 1));
        rw.names[id] = r.size() > 6 ? r[6] : "";
        QuestObjective objective;
        objective.target = static_cast<std::uint32_t>(Int(r, 4));
        objective.count = static_cast<std::uint32_t>(Int(r, 5));
        if (r[2] == "npc")
        {
            objective.kind = ObjectiveKind::Kill;
            objective.poiIndex = static_cast<std::int32_t>(Int(r, 3)) - 1;
        }
        else
        {
            objective.kind = ObjectiveKind::Item;
            objective.poiIndex = POI_FIRST_ITEM + static_cast<std::int32_t>(quest.objectives.size());
            objective.sourceKinds = SourceKindsOf(rw.index.SourcesOf(objective.target));
        }
        quest.objectives.push_back(objective);
    }

    struct Point
    {
        float x, y, z;
    };
    std::map<std::uint32_t, Point> nodes;
    for (DumpRow const& d : f.dump)
        nodes.emplace(d.node, Point{d.x, d.y, d.z});
    rw.dumpNodes = nodes.size();
    std::vector<FieldSpawn> spawns;
    std::vector<NodeTargetRow> rows;
    auto const hold = [&rows](std::uint32_t node, NodeTargetKind kind, std::uint64_t key)
    {
        NodeTargetRow row;
        row.node = node;
        row.kind = static_cast<std::uint8_t>(kind);
        row.key = key;
        rows.push_back(row);
    };
    auto const spawn =
        [&spawns](FieldKind kind, std::uint32_t entry, float x, float y, float z, std::uint32_t respawn, float share)
    {
        FieldSpawn s;
        s.kind = kind;
        s.entry = entry;
        s.mapId = MAP_ID;
        s.x = x;
        s.y = y;
        s.z = z;
        s.respawnSecs = respawn;
        s.share = share;
        s.guid = static_cast<std::uint32_t>(spawns.size()) + 1;
        spawns.push_back(s);
        return s.guid;
    };
    for (DumpRow const& d : f.dump)
    {
        if (d.kind == 'c' || d.kind == 'o')
        {
            FieldKind const kind = d.kind == 'o' ? FieldKind::Object : FieldKind::Creature;
            float const share = d.spawns ? d.weight / static_cast<float>(d.spawns) : 0.0f;
            for (std::uint32_t i = 0; i < d.spawns; ++i)
                hold(d.node, NodeKindOf(kind),
                     spawn(kind, static_cast<std::uint32_t>(d.entry), d.x, d.y, d.z, d.medianRespawn, share));
        }
        else if (d.kind == 'a' || d.kind == 'f')
            hold(d.node, d.kind == 'a' ? NodeTargetKind::AreaTrigger : NodeTargetKind::Floor, d.entry);
        else
        {
            Fail(std::string("fields.tsv: unknown kind ") + d.kind + " at node " + std::to_string(d.node));
            return false;
        }
    }

    std::uint32_t nextId = nodes.empty() ? 1 : nodes.rbegin()->first + 1;
    for (QuestEvent const& e : f.questEvents)
    {
        if (e.type == "QuestAbandon")
            continue;
        QuestRecord& quest = quests[e.quest];
        quest.id = e.quest;
        rw.names.emplace(e.quest, e.name);
        QuestPlace place;
        place.mapId = MAP_ID;
        place.x = e.x;
        place.y = e.y;
        place.entry = NPC_ENTRY + static_cast<std::uint32_t>(rw.index.places.size());
        (e.type == "QuestDone" ? quest.enders : quest.givers)
            .push_back(static_cast<std::uint32_t>(rw.index.places.size()));
        rw.index.places.push_back(place);
        std::uint32_t const guid = spawn(FieldKind::Creature, place.entry, e.x, e.y, 0.0f, 300, 1.0f);
        bool held = false;
        for (auto const& [id, at] : nodes)
            if (std::hypot(at.x - e.x, at.y - e.y) <= NODE_REACH_YARDS)
            {
                hold(id, NodeTargetKind::Creature, guid);
                held = true;
            }
        if (!held)
        {
            nodes.emplace(nextId, Point{e.x, e.y, 0.0f});
            hold(nextId++, NodeTargetKind::Creature, guid);
            ++rw.ownNodes;
        }
    }
    for (auto& [id, quest] : quests)
    {
        quest.xpBase = std::max<std::uint32_t>(1, QuestFields::Detail::ObjectiveCredits(quest));
        rw.index.quests.push_back(quest);
    }
    rw.pricing.weights.xp = 1.0f / CREDITS_SHARE;
    if (nodes.size() < 2)
    {
        Fail("fewer than two nodes");
        return false;
    }

    TravelGraphBuilder builder;
    for (auto const& [id, at] : nodes)
        builder.AddNode(id, "n" + std::to_string(id), MAP_ID, at.x, at.y, at.z);
    // The loader wants a link with a path point: one between the first two nodes. The made-up search reads no link
    auto const one = nodes.begin();
    auto const two = std::next(one);
    for (auto const& [from, to] : {std::pair{one, two}, std::pair{two, one}})
    {
        TravelGraphBuilder::LinkRow row;
        row.fromId = from->first;
        row.toId = to->first;
        row.type = 1;
        row.distance = std::hypot(from->second.x - to->second.x, from->second.y - to->second.y);
        builder.AddLink(row);
    }
    std::string error;
    if (builder.EndLinks(error))
        builder.AddPoint(one->first, two->first, 0, MAP_ID, one->second.x, one->second.y, one->second.z);
    if (!error.empty() || !builder.Finish(rw.graph, error))
    {
        Fail("the graph: " + error);
        return false;
    }
    rw.graph.Publish(0, 0);

    NodeTargetBuildRow build;
    build.build = "westfall-3301";
    build.graphNodes = static_cast<std::uint32_t>(rw.graph.NodeCount());
    rw.targets.emplace(NodeTargets::Build(build, rows, spawns));
    std::string const refused = rw.targets->Refusal(
        rw.graph.NodeCount(), [&rw](std::uint32_t id) { return rw.graph.IndexOfId(id) != TravelGraph::NO_NODE; });
    if (!refused.empty())
    {
        Fail("the node targets are refused: " + refused);
        return false;
    }
    rw.spawns = spawns.size();
    rw.rows = rows.size();
    return true;
}

struct Held
{
    std::vector<std::uint32_t> log;    // ascending
    std::vector<std::uint32_t> takes;  // in the order taken
    int handIns{0};                    // quests the user handed in before the next stay
};

Held HeldAt(Fixture const& f, Moment const& m)
{
    Held held;
    std::set<std::uint32_t> in;
    for (QuestEvent const& e : f.questEvents)
        if (e.t < m.t)
        {
            if (e.type == "QuestAccept")
                in.insert(e.quest);
            else
                in.erase(e.quest);
        }
    held.log.assign(in.begin(), in.end());
    auto const next = f.stays.find(m.stay);
    std::int64_t const until = next != f.stays.end() ? next->second.dep : m.t;
    std::int64_t const arrive = next != f.stays.end() ? next->second.arr : m.t;
    for (QuestEvent const& e : f.questEvents)
    {
        if (e.t < m.t)
            continue;
        if (e.type == "QuestAccept" && e.t <= until && !in.count(e.quest) &&
            std::find(held.takes.begin(), held.takes.end(), e.quest) == held.takes.end())
            held.takes.push_back(e.quest);
        held.handIns += e.type == "QuestDone" && e.t <= arrive ? 1 : 0;
    }
    return held;
}

// The route's needs at a moment: WQ16's objective needs (each told apart by its objective in the made-up index), the
// ready quests' hand-ins and the takes
std::vector<Need> RouteNeeds(Fixture const& f, RouteWorld const& rw, Moment const& m, Held const& held, int& ready)
{
    std::vector<Need> needs = NeedsOf(f, m.n);
    auto const rows = f.needs.find(m.n);
    std::set<std::uint32_t> open;
    for (std::size_t i = 0; i < needs.size(); ++i)
    {
        Need& need = needs[i];
        open.insert(need.quest);
        need.objective = 100 + static_cast<std::uint32_t>(i);
        QuestRecord const* quest = rw.index.Find(need.quest);
        std::uint32_t const entry = static_cast<std::uint32_t>(Int(rows->second[i], 2));
        for (std::uint32_t at = 0; quest && at < quest->objectives.size(); ++at)
            if (quest->objectives[at].target == entry)
                need.objective = at;
    }
    for (std::uint32_t const id : held.log)
    {
        if (open.count(id) || !rw.index.Find(id))
            continue;
        QuestSlot slot;
        slot.quest = id;
        slot.state = Circuit::SLOT_COMPLETE;
        for (Need& need : Needs(rw.index, std::span<QuestSlot const>(&slot, 1), 0, rw.pricing, 1))
            needs.push_back(std::move(need));
        ++ready;
    }
    for (std::uint32_t const id : held.takes)
        if (QuestRecord const* quest = rw.index.Find(id))
            if (std::optional<Need> take = TakeNeed(rw.index, *quest, 0, rw.pricing, MAP_ID))
                needs.push_back(std::move(*take));
    return needs;
}

// The made-up search: every node of the start's map within the bound at straight yards x ROUTE_DETOUR at run speed,
// none at the refused farm
TravelRoute::NodeCosts SearchFrom(TravelGraph const& graph, Place const& from, float boundSeconds)
{
    TravelRoute::NodeCosts costs;
    costs.boundSeconds = boundSeconds;
    costs.seconds.assign(graph.NodeCount(), TravelRoute::UNREACHED);
    for (std::uint32_t i = 0; i < graph.NodeCount(); ++i)
    {
        TravelGraphNode const& node = graph.GetNode(i);
        if (node.mapId != from.map || std::hypot(node.x - REFUSED_X, node.y - REFUSED_Y) < REFUSED_YARDS)
            continue;
        float const seconds = std::hypot(node.x - from.x, node.y - from.y) * ROUTE_DETOUR / Circuit::DEFAULT_RUN_SPEED;
        if (seconds <= boundSeconds)
            costs.seconds[i] = seconds;
    }
    return costs;
}

NodeRoute::Ask AskAt(Moment const& m, RouteWorld const& rw, float stayMinutes)
{
    NodeRoute::Ask ask;
    ask.mapId = MAP_ID;
    ask.x = m.x;
    ask.y = m.y;
    ask.level = static_cast<std::uint8_t>(m.level);
    ask.team = 0;
    ask.stayMinutes = stayMinutes;
    ask.pricing = rw.pricing;
    return ask;
}

// Sanity: one search a step at most, no node twice, no walk beyond the bound
void CheckPlan(NodeRoute::Plan const& plan, NodeRoute::Ask const& ask, int moment, char const* which)
{
    std::string const at = std::string(which) + ", moment " + std::to_string(moment);
    if (plan.searches > plan.stops.size() + 1)
        Fail("more searches than steps, " + at);
    std::set<std::uint32_t> nodes;
    for (Route::Stop const& stop : plan.stops)
    {
        if (!nodes.insert(stop.order.node).second)
            Fail("a node twice in the route, " + at);
        if (stop.order.walkMinutes > ask.boundMinutes * 1.001f)
            Fail("a walk beyond the bound, " + at);
    }
}

enum class RouteEnd
{
    Empty,
    Rule,
    Horizon,
    Stops,
    NoneLeft,
    Count
};
constexpr char const* ROUTE_END_NAMES[] = {"no route", "the rule", "the horizon", "the stop count", "none left"};

RouteEnd EndOf(NodeRoute::Plan const& plan, NodeRoute::Plan const& longer, NodeRoute::Ask const& ask)
{
    if (plan.stops.empty())
        return RouteEnd::Empty;
    if (longer.stops.size() > plan.stops.size())
        return RouteEnd::Rule;
    if (plan.stops.size() >= ask.maxStops)
        return RouteEnd::Stops;
    return plan.minutes >= ask.horizonMinutes ? RouteEnd::Horizon : RouteEnd::NoneLeft;
}

float YardsTo(Route::Stop const& stop, Moment const& m)
{
    return std::hypot(stop.order.x - m.nextX, stop.order.y - m.nextY);
}

// 1 or 2: the stop among the first two whose node lies within BESIDE_YARDS of the user's next stay; 0: neither. at:
// within AT_YARDS
int HitOf(NodeRoute::Plan const& plan, Moment const& m, bool& at)
{
    at = false;
    for (std::size_t k = 0; k < std::min<std::size_t>(2, plan.stops.size()); ++k)
    {
        float const yards = YardsTo(plan.stops[k], m);
        if (yards <= BESIDE_YARDS)
        {
            at = yards <= AT_YARDS;
            return static_cast<int>(k) + 1;
        }
    }
    return 0;
}

std::string HitText(int hit, bool at)
{
    return hit ? "stop " + std::to_string(hit) + (at ? " at" : " beside") : std::string("neither");
}

std::string Title(RouteWorld const& rw, std::uint32_t quest)
{
    auto const name = rw.names.find(quest);
    return name != rw.names.end() ? name->second : std::to_string(quest);
}

std::string NeedText(RouteWorld const& rw, std::uint32_t quest, std::uint32_t objective)
{
    std::string const what = objective == HAND_IN ? "hand_in"
                             : objective == TAKE  ? "take"
                                                  : "obj " + std::to_string(objective);
    return Title(rw, quest) + "/" + what;
}

std::string StopText(RouteWorld const& rw, Route::Stop const& stop, float yards)
{
    QuestOrder const& order = stop.order;
    char line[256];
    std::snprintf(line, sizeof(line),
                  "%s node %u (%.0f,%.0f) %.0f yd, walk %.1f min, stay %.2f min, worth %.1f, %.2f/min:",
                  QuestOrderWordName(order.word), order.node, static_cast<double>(order.x),
                  static_cast<double>(order.y), static_cast<double>(yards), static_cast<double>(order.walkMinutes),
                  static_cast<double>(order.minutes), static_cast<double>(stop.worth),
                  static_cast<double>(Route::StopValue(stop.worth, order.walkMinutes, order.minutes)));
    std::string text = line;
    for (QuestOrderNeed const& need : order.expected)
    {
        std::string const title = Title(rw, need.quest);
        if (need.objective == HAND_IN)
            text += " hand in " + title + ";";
        else if (need.objective == TAKE)
            text += " take " + title + ";";
        else
            text += " " + title + " x" + std::to_string(need.credits) + ";";
    }
    return text;
}

struct RouteTally
{
    int stops[4]{0, 0, 0, 0};  // 0, 1, 2, 3+
    int ends[static_cast<int>(RouteEnd::Count)]{};
    int hits[3]{0, 0, 0};  // neither, stop 1, stop 2
    int at[3]{0, 0, 0};
    int handInStops{0};
    double minutes{0};
    int firstOther{0};  // routes whose first node is not the default route's
    std::uint32_t fieldStops{0};
    std::uint32_t shortStays{0};  // field stops whose work ends before the stay
};

void Tally(RouteTally& t, NodeRoute::Plan const& plan, RouteEnd end, int hit, bool at)
{
    ++t.stops[std::min<std::size_t>(3, plan.stops.size())];
    ++t.ends[static_cast<int>(end)];
    ++t.hits[hit];
    t.at[hit] += at ? 1 : 0;
    t.minutes += static_cast<double>(plan.minutes);
    for (Route::Stop const& stop : plan.stops)
        t.handInStops += stop.order.word == QuestOrderWord::HandIn ? 1 : 0;
}

void PrintTally(char const* name, RouteTally const& t, int moments)
{
    std::printf("  %-13s stops 0/1/2/3+ %d/%d/%d/%d, minutes %.1f on average; ends by", name, t.stops[0], t.stops[1],
                t.stops[2], t.stops[3], moments ? t.minutes / moments : 0.0);
    for (int e = 0; e < static_cast<int>(RouteEnd::Count); ++e)
        std::printf(" %s %d%s", ROUTE_END_NAMES[e], t.ends[e], e + 1 < static_cast<int>(RouteEnd::Count) ? "," : "");
    std::printf("; the user's next stay at stop 1 %d (at %d), stop 2 %d (at %d), neither %d; hand_in stops %d\n",
                t.hits[1], t.at[1], t.hits[2], t.at[2], t.hits[0], t.handInStops);
}

std::uint32_t FirstNode(NodeRoute::Plan const& plan) { return plan.stops.empty() ? 0 : plan.stops.front().order.node; }

int RouteReplay(Fixture const& f, RouteWorld const& rw)
{
    NodeRoute::Search const search = [&rw](Place const& from, float boundSeconds)
    { return SearchFrom(rw.graph, from, boundSeconds); };
    std::printf(
        "\n== the replay by route on nodes (WQ17d, questing-2 QS24d): made-up index %zu quests, %zu giver and ender "
        "places; search = straight yards x %.1f at run speed to the nodes within %.0f min, no way to %s\n",
        rw.index.quests.size(), rw.index.places.size(), static_cast<double>(ROUTE_DETOUR),
        static_cast<double>(NodeRoute::BOUND_MINUTES), REFUSED_NAME);
    RouteTally tally[SWEPT + 1];  // the stays swept, then the default stay without the rate test
    RouteTally rounds[2];         // the default, horizon only
    int roundMoments = 0;
    int processed = 0;
    int cheap = 0;
    int cheapEnds = 0;
    int cheapField = 0;
    std::string cheapList;
    std::uint32_t searches = 0;
    std::size_t unreached = 0;
    std::size_t leftOut = 0;
    std::size_t leftWide = 0;
    std::string missList;
    for (Moment const& m : f.moments)
    {
        Held const held = HeldAt(f, m);
        int ready = 0;
        std::vector<Need> const needs = RouteNeeds(f, rw, m, held, ready);
        // Each stay's route and its route without the rate test, which tells the rule's end apart
        NodeRoute::Plan plans[SWEPT];
        NodeRoute::Plan longers[SWEPT];
        RouteEnd ends[SWEPT]{};
        for (std::size_t s = 0; s < SWEPT; ++s)
        {
            NodeRoute::Meter meter;
            NodeRoute::Ask ask = AskAt(m, rw, STAYS[s]);
            ask.meter = &meter;
            plans[s] = NodeRoute::Build(rw.graph, *rw.targets, rw.index, needs, ask, search);
            ask.meter = nullptr;
            ask.stopRule = Route::StopRule::HorizonOnly;
            longers[s] = NodeRoute::Build(rw.graph, *rw.targets, rw.index, needs, ask, search);
            CheckPlan(plans[s], ask, m.n, "a stay's route");
            CheckPlan(longers[s], ask, m.n, "a stay's route without the rate test");
            bool prefix = longers[s].stops.size() >= plans[s].stops.size();
            for (std::size_t k = 0; prefix && k < plans[s].stops.size(); ++k)
                prefix = longers[s].stops[k].order.node == plans[s].stops[k].order.node;
            if (!prefix)
                Fail("the horizon-only route does not begin with the route, moment " + std::to_string(m.n));
            ends[s] = EndOf(plans[s], longers[s], ask);
            tally[s].fieldStops += meter.fieldStops;
            tally[s].shortStays += meter.shortStays;
        }
        NodeRoute::Ask alt = AskAt(m, rw, STAYS[DEFAULT_STAY]);
        alt.stopRule = Route::StopRule::HorizonOnly;
        NodeRoute::Plan const& plan = plans[DEFAULT_STAY];
        NodeRoute::Plan const& longer = longers[DEFAULT_STAY];
        RouteEnd const end = ends[DEFAULT_STAY];
        RouteEnd const altEnd = longer.stops.empty() ? RouteEnd::Empty : EndOf(longer, longer, alt);
        bool at = false;
        bool altAt = false;
        int const hit = HitOf(plan, m, at);
        int const altHit = HitOf(longer, m, altAt);
        std::string sweep;
        for (std::size_t s = 0; s < SWEPT; ++s)
        {
            bool sAt = false;
            int const sHit = HitOf(plans[s], m, sAt);
            Tally(tally[s], plans[s], ends[s], sHit, sAt);
            bool const other = FirstNode(plans[s]) != FirstNode(plan);
            tally[s].firstOther += other ? 1 : 0;
            if (s != DEFAULT_STAY)
                sweep += (sweep.empty() ? "" : ", ") + std::to_string(static_cast<int>(STAYS[s])) + " min " +
                         (other ? "another" : "the same");
        }
        Tally(tally[SWEPT], longer, altEnd, altHit, altAt);
        bool const round = held.handIns >= HAND_IN_ROUND_MIN;
        if (round)
        {
            ++roundMoments;
            Tally(rounds[0], plan, end, hit, at);
            Tally(rounds[1], longer, altEnd, altHit, altAt);
        }
        searches += plan.searches;
        unreached += plan.unreached.size();
        std::vector<QuestOrder> orders;
        for (Route::Stop const& stop : plan.stops)
            orders.push_back(stop.order);
        std::vector<NodeRoute::LeftOut> const left =
            NodeRoute::LeftOutNeeds(*rw.targets, rw.graph, needs, orders, MAP_ID);
        leftOut += left.size();

        std::printf(
            "moment %d route: log %zu quests (fixture %d), %d ready, %zu takes on offer, needs %zu; %zu stops, "
            "%.1f min, worth %.1f, %.2f/min; ends by %s; searches %u, unreached %zu, left out %zu\n",
            m.n, held.log.size(), m.quests, ready, held.takes.size(), needs.size(), plan.stops.size(),
            static_cast<double>(plan.minutes), static_cast<double>(plan.worth),
            static_cast<double>(NodeRoute::WorthPerMinute(plan)), ROUTE_END_NAMES[static_cast<int>(end)], plan.searches,
            plan.unreached.size(), left.size());
        float x = m.x;
        float y = m.y;
        for (std::size_t k = 0; k < longer.stops.size(); ++k)
        {
            Route::Stop const& stop = longer.stops[k];
            float const yards = std::hypot(stop.order.x - x, stop.order.y - y);
            std::printf("    %s%zu %s\n", k < plan.stops.size() ? "" : "(alt) ", k + 1,
                        StopText(rw, stop, yards).c_str());
            x = stop.order.x;
            y = stop.order.y;
        }
        if (!plan.unreached.empty())
        {
            std::string text;
            for (QuestOrderNeed const& need : plan.unreached)
                text += " " + NeedText(rw, need.quest, need.objective) + " " + std::to_string(need.credits) + " left;";
            std::printf("    unreached:%s\n", text.c_str());
        }
        if (!left.empty())
        {
            std::string text;
            for (NodeRoute::LeftOut const& one : left)
            {
                Need const& need = needs[one.need];
                leftWide += one.wide ? 1 : 0;
                text += " " + NeedText(rw, need.quest, need.objective) + " " + std::to_string(need.left) + " left (" +
                        (one.wide ? std::string("wide") : std::to_string(one.mapNodes) + " nodes") + ");";
            }
            std::printf("    left out:%s\n", text.c_str());
        }
        auto const walk = f.walkTo.find(m.stay);
        std::printf(
            "    user: next stay %d at (%.0f,%.0f), %d hand-ins before it%s; first stop %s; default: %s, "
            "horizon only: %s; the first stop with a stay of %s",
            m.stay, static_cast<double>(m.nextX), static_cast<double>(m.nextY), held.handIns,
            round ? " (a hand-in round)" : "",
            plan.stops.empty()
                ? "none"
                : (std::to_string(static_cast<int>(YardsTo(plan.stops.front(), m))) + " yd from it").c_str(),
            HitText(hit, at).c_str(), HitText(altHit, altAt).c_str(), sweep.c_str());
        if (walk != f.walkTo.end())
            std::printf("; the user's walk into it %.0f yd%s = %.1f min", walk->second.yards,
                        walk->second.taxiMin > 0 ? " with a flight" : "",
                        walk->second.taxiMin > 0
                            ? walk->second.taxiMin +
                                  walk->second.straight / (static_cast<double>(Circuit::DEFAULT_RUN_SPEED) * 60.0)
                            : walk->second.yards / (static_cast<double>(Circuit::DEFAULT_RUN_SPEED) * 60.0));
        std::printf("\n");

        Route::Stop const* first = plan.stops.empty() ? nullptr : &plan.stops.front();
        if (first && first->order.word == QuestOrderWord::HandIn && first->order.minutes < CHEAP_STOP_MINUTES)
        {
            ++cheap;
            cheapEnds += plan.stops.size() == 1 ? 1 : 0;
            Route::Stop const* after = longer.stops.size() > 1 ? &longer.stops[1] : nullptr;
            cheapField += plan.stops.size() > 1 && plan.stops[1].order.word == QuestOrderWord::Field ? 1 : 0;
            char item[160];
            std::snprintf(
                item, sizeof(item), " m%d %.2f/min vs %s %.2f/min%s;", m.n,
                static_cast<double>(Route::StopValue(first->worth, first->order.walkMinutes, first->order.minutes)),
                after ? QuestOrderWordName(after->order.word) : "nothing",
                after ? static_cast<double>(
                            Route::StopValue(after->worth, after->order.walkMinutes, after->order.minutes))
                      : 0.0,
                plan.stops.size() == 1 ? " (ends)" : "");
            cheapList += item;
        }
        for (auto const& [moment, why] : WQ16_MISSES)
        {
            if (moment != m.n)
                continue;
            char item[240];
            std::snprintf(item, sizeof(item),
                          "  moment %d (%s): route %s, then %s, %zu stops (horizon only %zu); the user's next stay: "
                          "default %s, horizon only %s\n",
                          m.n, why, first ? QuestOrderWordName(first->order.word) : "none",
                          plan.stops.size() > 1 ? QuestOrderWordName(plan.stops[1].order.word) : "the end",
                          plan.stops.size(), longer.stops.size(), HitText(hit, at).c_str(),
                          HitText(altHit, altAt).c_str());
            missList += item;
        }
        ++processed;
    }
    std::printf(
        "\n== route shares over %d moments (default = a stay of %.0f min with the rate test; horizon only = no rate "
        "test; at = the node within %.0f yd of the user's next stay, beside = within %.0f yd)\n",
        processed, static_cast<double>(STAYS[DEFAULT_STAY]), static_cast<double>(AT_YARDS),
        static_cast<double>(BESIDE_YARDS));
    PrintTally("default", tally[DEFAULT_STAY], processed);
    PrintTally("horizon only", tally[SWEPT], processed);
    for (std::size_t s = 0; s < SWEPT; ++s)
    {
        if (s == DEFAULT_STAY)
            continue;
        std::string const name = "stay " + std::to_string(static_cast<int>(STAYS[s])) + " min";
        PrintTally(name.c_str(), tally[s], processed);
    }
    std::printf("== the stays: first stop another node than the default's in");
    for (std::size_t s = 0; s < SWEPT; ++s)
        if (s != DEFAULT_STAY)
            std::printf(" %d routes at %.0f min;", tally[s].firstOther, static_cast<double>(STAYS[s]));
    std::printf(" field stops whose work ends before the stay:");
    for (std::size_t s = 0; s < SWEPT; ++s)
        std::printf(" %u of %u at %.0f min%s", tally[s].shortStays, tally[s].fieldStops, static_cast<double>(STAYS[s]),
                    s + 1 < SWEPT ? "," : "\n");
    std::printf("== the hand-in rounds (%d moments with %lld or more hand-ins before the next stay)\n", roundMoments,
                static_cast<long long>(HAND_IN_ROUND_MIN));
    PrintTally("default", rounds[0], roundMoments);
    PrintTally("horizon only", rounds[1], roundMoments);
    std::printf(
        "== cheap first stop (hand_in under %.0f min): %d routes, of them end there %d, go on to a field %d;"
        " stop 1 against the next candidate:%s\n",
        static_cast<double>(CHEAP_STOP_MINUTES), cheap, cheapEnds, cheapField, cheapList.c_str());
    std::printf("== WQ16's misses, what the route does now\n%s", missList.c_str());
    std::printf(
        "== needs (default, summed over the moments): searches %u (%.2f a route), unreached %zu (no node holds them), "
        "left out %zu (of them wide %zu; the others held by nodes the route did not take)\n",
        searches, processed ? static_cast<double>(searches) / processed : 0.0, unreached, leftOut, leftWide);
    return processed;
}
}  // namespace

int main(int argc, char** argv)
{
    std::string dir = argc > 2 && std::string(argv[1]) == "--replay" ? argv[2] : (argc > 1 ? argv[1] : "");
    if (dir.empty())
    {
        std::printf("usage: quest-replay-selftest [--replay] <fixture dir>\n");
        return 2;
    }
    Fixture f;
    if (!Load(dir, f))
        Fail("fixture unreadable or empty: " + dir);
    if (failed)
        return 1;
    RouteWorld rw;
    if (!MakeRouteWorld(f, rw))
        return 1;
    std::printf(
        "fixture %s: %zu moments, %zu node rows on map %u at %zu nodes (and %zu nodes of a made-up giver or "
        "ender alone); %zu target rows, %zu spawns\n",
        dir.c_str(), f.moments.size(), f.dump.size(), MAP_ID, rw.dumpNodes, rw.ownNodes, rw.rows, rw.spawns);
    int const processed = RouteReplay(f, rw);
    if (processed != static_cast<int>(f.moments.size()))
        Fail("a moment was not processed");
    std::printf("replayed %d moments\n", processed);
    return failed ? 1 : 0;
}
