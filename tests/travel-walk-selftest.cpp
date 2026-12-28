/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of a walk leg along graph links (src/Ai/World/Rpg/TravelWalkRules.h, WT58): the orders of a leg
// over three links in both directions and over a link without stored points, the fallback at a stored point off the
// mesh or without progress, the refusal on "no path" near the far node or far (WT64g: no stepping stone), a refused
// link that takes no other move, an accepted order that moved nothing (StillOrder), and the hop count; and the navmesh
// probe of a walk off the graph (WT56; pathing PA115b: one search, the follower's own call to the walk's end): its
// orders without a cap, its refusals with the search's reason, a way that ends short of the waypoint's reach refused,
// the judge as the follower's order (mutants: the class alone; no arrival test), a fragment end refused without a path
// call (mutant: a fragment walked unprobed) and a served goal at its stand point (PA47).
// Usage: travel-walk-selftest
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>
#include <vector>

#include "GoToRules.h"
#include "MeshMoveRules.h"
#include "TravelLegRules.h"
#include "TravelStillRules.h"
#include "TravelWalkRules.h"

using namespace TravelWalk;

namespace
{
struct P
{
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

struct L
{
    std::uint32_t from{0};
    std::uint32_t to{0};
    bool walkable{true};
    std::uint32_t pathFirst{0};
    std::uint32_t pathCount{0};
};

// A made-up graph: nodes, links sorted by from then to, their stored points
struct Graph
{
    std::vector<P> nodes;
    std::vector<L> links;
    std::vector<P> points;

    void Link(std::uint32_t from, std::uint32_t to, std::vector<P> const& path, bool walkable = true)
    {
        L link{from, to, walkable, static_cast<std::uint32_t>(points.size()), static_cast<std::uint32_t>(path.size())};
        points.insert(points.end(), path.begin(), path.end());
        links.push_back(link);
        std::stable_sort(links.begin(), links.end(),
                         [](L const& a, L const& b) { return a.from != b.from ? a.from < b.from : a.to < b.to; });
    }

    std::span<L const> LinksOf(std::uint32_t node) const
    {
        auto const first = std::find_if(links.begin(), links.end(), [node](L const& l) { return l.from == node; });
        auto const last = std::find_if(first, links.end(), [node](L const& l) { return l.from != node; });
        return {links.data() + (first - links.begin()), static_cast<std::size_t>(last - first)};
    }

    std::span<P const> PathOf(L const& link) const { return {points.data() + link.pathFirst, link.pathCount}; }
};

std::vector<P> Line(float x0, float x1, float y, int count)
{
    std::vector<P> line;
    for (int i = 0; i < count; ++i)
        line.push_back({x0 + (x1 - x0) * static_cast<float>(i) / static_cast<float>(count - 1), y, 0.0f});
    return line;
}

EngineAnswer Answer(std::uint32_t type, float gain = 10.0f, bool result = true)
{
    EngineAnswer answer;
    answer.result = result;
    answer.type = type;
    answer.gain = gain;
    return answer;
}

constexpr std::uint32_t NORMAL = 0x01;
constexpr std::uint32_t INCOMPLETE = 0x04;

// One link walked by a bot that reaches every order (the engine answers NORMAL): the x of every order, the far node's
// as the last. Every order is one of the link's stored points or its far node
struct Walked
{
    std::vector<float> xs;
    bool onlyLinkPoints{true};
    bool inWindow{true};  // every stored point ordered lies within LOOKAHEAD_YARDS of the bot
    LinkWalk walk;
};

Walked WalkLink(Graph const& graph, std::uint32_t from, std::uint32_t to)
{
    Walked walked;
    Rows<L> const rows = PickRows<L>([&graph](std::uint32_t node) { return graph.LinksOf(node); }, from, to,
                                     [](L const& link) { return link.walkable; });
    std::span<P const> const points = rows.link ? graph.PathOf(*rows.link) : std::span<P const>{};
    Begin(walked.walk, from, to, rows.link ? 0u : NO_LINK, points, rows.reversed, graph.nodes[from], graph.nodes[to]);
    P bot = graph.nodes[from];
    for (int moves = 0; moves < 100; ++moves)
    {
        std::uint32_t const point = Target(walked.walk, points, bot, graph.nodes[to]);
        P const order = point == NO_POINT ? graph.nodes[to] : PointAt(points, rows.reversed, point);
        bool const ofLink = point == NO_POINT || std::any_of(points.begin(), points.end(), [&order](P const& p)
                                                             { return p.x == order.x && p.y == order.y; });
        walked.onlyLinkPoints = walked.onlyLinkPoints && ofLink;
        walked.inWindow = walked.inWindow && (point == NO_POINT || Distance(bot, order) <= LOOKAHEAD_YARDS);
        walked.xs.push_back(order.x);
        if (Judge(walked.walk, Answer(NORMAL)) == Verdict::Refuse)
            break;
        bot = order;
        if (point == NO_POINT)
            break;
    }
    return walked;
}
}  // namespace

int main()
{
    int failures = 0;
    int checks = 0;
    auto const check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
        {
            ++failures;
            std::cout << "FAIL: " << what << "\n";
        }
    };
    auto const same = [](std::vector<float> const& a, std::vector<float> const& b) { return a == b; };

    // A -> B -> C -> D: A->B 6 stored points (no rows back), B->C none either way, C->D 9 points and D->C its own 4.
    // A ship's link A->B (not walkable) with its own points comes first among A's links to B
    Graph graph;
    graph.nodes = {{0.0f, 0.0f, 0.0f}, {100.0f, 0.0f, 0.0f}, {100.0f, 60.0f, 0.0f}, {200.0f, 60.0f, 0.0f}};
    graph.Link(0, 1, {{0.0f, 50.0f, 0.0f}, {50.0f, 50.0f, 0.0f}, {100.0f, 50.0f, 0.0f}}, false);
    graph.Link(0, 1, Line(0.0f, 100.0f, 0.0f, 6));
    graph.Link(1, 2, {});
    graph.Link(2, 1, {});
    graph.Link(2, 3, Line(100.0f, 200.0f, 60.0f, 9));
    graph.Link(3, 2, {{190.0f, 60.0f, 0.0f}, {160.0f, 60.0f, 0.0f}, {130.0f, 60.0f, 0.0f}, {105.0f, 60.0f, 0.0f}});
    graph.Link(1, 0, {});

    // Which rows: the traversed link's own, the opposite's reversed, none
    auto const linksOf = [&graph](std::uint32_t node) { return graph.LinksOf(node); };
    auto const walkable = [](L const& link) { return link.walkable; };
    Rows<L> const ab = PickRows<L>(linksOf, 0, 1, walkable);
    check(ab.link && ab.link->walkable && ab.link->pathCount == 6 && !ab.reversed,
          "rows: A->B uses its own walk link's 6 points, not the ship's");
    Rows<L> const ba = PickRows<L>(linksOf, 1, 0, walkable);
    check(ba.link && ba.link->from == 0 && ba.link->pathCount == 6 && ba.reversed,
          "rows: B->A without rows uses A->B's points reversed");
    Rows<L> const bc = PickRows<L>(linksOf, 1, 2, walkable);
    check(!bc.link, "rows: B->C without rows either way walks its nodes");
    Rows<L> const dc = PickRows<L>(linksOf, 3, 2, walkable);
    check(dc.link && dc.link->pathCount == 4 && !dc.reversed, "rows: D->C uses its own rows");

    // The leg A -> D: each link's thinned points in order, each order the furthest within LOOKAHEAD_YARDS of the bot,
    // the far node last; B->C by its nodes
    Walked const w1 = WalkLink(graph, 0, 1);
    Walked const w2 = WalkLink(graph, 1, 2);
    Walked const w3 = WalkLink(graph, 2, 3);
    check(same(w1.xs, {80.0f, 100.0f}) && w1.walk.mode == Mode::Stored, "leg A->D: A->B orders 80 (40 passed), B");
    check(same(w2.xs, {100.0f}) && w2.xs.size() == 1 && w2.walk.mode == Mode::Nodes,
          "leg A->D: B->C without rows orders its far node only");
    check(same(w3.xs, {175.0f, 200.0f}) && w3.walk.mode == Mode::Stored,
          "leg A->D: C->D orders 175 (the furthest of 125, 150, 175 within reach), D");
    check(w1.onlyLinkPoints && w2.onlyLinkPoints && w3.onlyLinkPoints,
          "leg A->D: every order is a stored point of its link or its far node");
    check(w1.walk.moves == 2 && w3.walk.moves == 2, "leg A->D: one move per order");
    check(w1.inWindow && w3.inWindow, "leg A->D: every stored order lies within LOOKAHEAD_YARDS of the bot");
    std::vector<std::uint32_t> const thin = Thinned(graph.PathOf(*ab.link), false, graph.nodes[0], graph.nodes[1]);
    bool spaced = !thin.empty();
    P previous = graph.nodes[0];
    for (std::uint32_t const index : thin)
    {
        P const& at = PointAt(graph.PathOf(*ab.link), false, index);
        spaced = spaced && Distance(previous, at) >= SPACING_YARDS;
        previous = at;
    }
    check(spaced && Distance(previous, graph.nodes[1]) >= SPACING_YARDS / 2.0f,
          "thinned: orders at least SPACING_YARDS apart, the last clear of the far node");

    // The leg D -> A: D->C by its own rows, C->B by its nodes, B->A by A->B's points reversed; no node repeats
    Walked const r1 = WalkLink(graph, 3, 2);
    Walked const r2 = WalkLink(graph, 2, 1);
    Walked const r3 = WalkLink(graph, 1, 0);
    check(same(r1.xs, {130.0f, 100.0f}), "leg D->A: D->C orders its own 130 (160 passed), C");
    check(same(r2.xs, {100.0f}) && r2.walk.mode == Mode::Nodes, "leg D->A: C->B orders B");
    check(same(r3.xs, {20.0f, 0.0f}) && r3.walk.reversed, "leg D->A: B->A orders A->B's 20 (60 passed) reversed, A");
    check(r1.onlyLinkPoints && r3.onlyLinkPoints, "leg D->A: every order is a stored point of its link or its node");

    // A stored point off the mesh: the earlier points stay, the rest of the link goes to its far node, and the next
    // link is back on stored points
    {
        std::span<P const> const points = graph.PathOf(graph.links[5]);  // C->D, sorted after A's and B's links
        check(points.size() == 9 && graph.links[5].from == 2 && graph.links[5].to == 3, "off mesh: the fixture's C->D");
        LinkWalk walk;
        Begin(walk, 2, 3, 5, points, false, graph.nodes[2], graph.nodes[3]);
        P const first = graph.nodes[2];
        std::uint32_t const point = Target(walk, points, first, graph.nodes[3]);
        check(point != NO_POINT && PointAt(points, false, point).x == 175.0f,
              "off mesh: the order is the furthest point within reach, 175");
        check(Judge(walk, Answer(NORMAL | 0x10)) == Verdict::Fallback && walk.mode == Mode::Fallback,
              "off mesh: a shortcut answer (no polygon at the point) falls back");
        check(Target(walk, points, first, graph.nodes[3]) == NO_POINT, "off mesh: the fallback heads for the far node");
        check(Judge(walk, Answer(NORMAL)) == Verdict::Walk && walk.moves == 1,
              "off mesh: the fallback walks node to node, counted");
        check(std::string(RowWord(walk)) == "fallback", "off mesh: the row says fallback");
        LinkWalk noPath;
        Begin(noPath, 2, 3, 5, points, false, graph.nodes[2], graph.nodes[3]);
        check(Judge(noPath, Answer(0x08, 0.0f)) == Verdict::Fallback, "off mesh: no path to a stored point falls back");
        Begin(walk, 3, 2, 6, graph.PathOf(graph.links[6]), false, graph.nodes[3], graph.nodes[2]);
        check(walk.mode == Mode::Stored && walk.moves == 0,
              "off mesh: the next link starts on stored points, counts anew");

        // No path at the fallback: refused, never walked as a straight line
        check(Judge(noPath, Answer(0x08, 0.0f)) == Verdict::Refuse && noPath.mode == Mode::Refused,
              "no path: no path at the fallback refuses the link");
        check(std::string(RowWord(noPath)) == "refused", "no path: the row says refused");
        LinkWalk nodes;
        Begin(nodes, 1, 2, NO_LINK, std::span<P const>{}, false, graph.nodes[1], graph.nodes[2]);
        check(Judge(nodes, Answer(0x08, 0.0f, true)) == Verdict::Refuse && nodes.mode == Mode::Refused &&
                  nodes.moves == 0,
              "no path: far from the node the link is refused too (WT64g: no stepping stone), no move counted");
        LinkWalk failed;
        Begin(failed, 1, 2, NO_LINK, std::span<P const>{}, false, graph.nodes[1], graph.nodes[2]);
        check(Judge(failed, Answer(0, 0.0f, false)) == Verdict::Refuse,
              "no path: a failed path calculation refuses a link without rows");
        // A refused leg's order takes no other move: every later answer, a carried one too, is refused and uncounted
        check(Judge(failed, Answer(NORMAL)) == Verdict::Refuse &&
                  Judge(failed, Answer(INCOMPLETE)) == Verdict::Refuse && failed.moves == 0,
              "no path: a refused link takes no other move");
        // Every answer of "no path" gets Fallback or Refuse, near the order or far in stored points
        bool never = true;
        for (Mode const mode : {Mode::Stored, Mode::Nodes, Mode::Fallback})
        {
            LinkWalk one;
            one.mode = mode;
            one.from = 1;
            one.to = 2;
            Verdict const v = Judge(one, Answer(0x08, 0.0f));
            never = never && (v == Verdict::Fallback || v == Verdict::Refuse);
        }
        check(never, "no path: no mode walks a near no-path answer");
    }

    // An accepted order that moved nothing (WT64g): the same place ordered again from where the last order left the
    // bot counts as refused at the NO_MOTION_STRIKES-th time in a row; any advance, or another place, starts again
    {
        std::uint8_t strikes = 0;
        float const farOff = 40.0f;
        check(!StillOrder(strikes, false, 0.0f, farOff) && strikes == 0, "still: a new place is no strike");
        check(!StillOrder(strikes, true, 0.5f, farOff) && strikes == 1,
              "still: the same place from the same spot, strike 1");
        check(StillOrder(strikes, true, 1.9f, farOff),
              "still: the second order in a row that moved nothing is refused");
        std::uint8_t moved = 1;
        check(!StillOrder(moved, true, PROGRESS_YARDS, farOff) && moved == 0,
              "still: an advance of PROGRESS_YARDS resets");
        std::uint8_t first = 0;
        check(!StillOrder(first, true, 1.0e9f, farOff) && first == 0,
              "still: the first order of a place (none before) is free");
        // WT64g-2: a bot at the place (waiting at a dock point for its car) has nothing to move, however often it
        // orders
        std::uint8_t waiting = 0;
        check(!StillOrder(waiting, true, 0.0f, 1.9f) && !StillOrder(waiting, true, 0.0f, AT_PLACE_YARDS) &&
                  !StillOrder(waiting, true, 0.0f, 1.2f) && waiting == 0,
              "still: orders from within AT_PLACE_YARDS of the place are no strikes");
        std::uint8_t beside = NO_MOTION_STRIKES - 1;
        check(StillOrder(beside, true, 0.0f, AT_PLACE_YARDS + 6.0f),
              "still: 9 yd from the place and standing is refused");
        {
            // Mutant: the bot at its place counted as standing
            std::uint8_t atPlace = NO_MOTION_STRIKES - 1;
            bool const mutantRefuses = static_cast<std::uint8_t>(atPlace + 1) >= NO_MOTION_STRIKES;
            check(mutantRefuses != StillOrder(atPlace, true, 0.0f, 1.0f),
                  "mutant killed: a bot waiting at its place refused");
        }
        // Mutants: refused at the first still order; an advance not resetting the strikes
        std::uint8_t eager = 0;
        bool const eagerRefuses = ++eager >= 1;
        check(eagerRefuses != StillOrder(strikes = 0, true, 0.0f, farOff),
              "mutant killed: refused at the first still order");
        std::uint8_t sticky = NO_MOTION_STRIKES - 1;
        bool const stickyRefuses = static_cast<std::uint8_t>(sticky + 1) >= NO_MOTION_STRIKES;
        check(stickyRefuses != StillOrder(sticky, true, 10.0f, farOff),
              "mutant killed: an advance that keeps the strikes");
    }

    // PB13i: a strike needs the chance to walk since the order before
    {
        float const farOff = 40.0f;
        auto const second = [&](SinceOrder const& since)
        {
            std::uint8_t strikes = NO_MOTION_STRIKES - 1;
            return StillSince(strikes, true, 0.0f, farOff, since);
        };
        std::uint32_t const later = 5000;
        check(!second({later, false, true, false}), "still: a fight from where the bot stands is no strike");
        check(!second({100, false, false, false}), "still: a second order within a tick is the same order");
        check(!second({later, false, false, true}), "still: a step aside for a quest target is no strike");
        check(!second({later, false, true, true}), "still: looting alone is no strike");
        std::uint8_t refused = 0;
        check(!StillSince(refused, true, 1.0e9f, farOff, {}) && refused == 0,
              "still: the first order after a refusal (memory cleared) is free");
        std::uint8_t tick = 1;
        check(!StillSince(tick, true, 0.0f, farOff, {SAME_ORDER_MS - 1}) && tick == 1,
              "still: the same order keeps the count");
        std::uint8_t never = 0;
        bool const first = StillSince(never, true, 0.0f, farOff, {later});
        check(!first && StillSince(never, true, 0.0f, farOff, {SAME_ORDER_MS}),
              "still: a walk that truly never starts is refused at the second strike");
    }

    // planner-3 PV2 (PV.1): a steering step since the last accepted order (a hold, a way round) voids the comparison
    // and its strikes; without a step the rule is the one above, bit for bit
    {
        float const farOff = 40.0f;
        check(!SteppedSince(0, 5000) && !SteppedSince(4999, 5000) && !SteppedSince(6000, 0),
              "stepped: no step, a step before the order or no order is no step since the order");
        check(SteppedSince(5000, 5000) && SteppedSince(6000, 5000) && SteppedSince(5u, 0xFFFFFFF0u),
              "stepped: a step at or after the order counts, also across the clock's wrap");
        bool same = true;
        for (std::uint8_t before = 0; before <= NO_MOTION_STRIKES; ++before)
            for (float const moved : {0.0f, PROGRESS_YARDS, 1.0e9f})
                for (float const place : {1.0f, farOff})
                    for (bool const samePlace : {false, true})
                    {
                        std::uint8_t a = before;
                        std::uint8_t b = before;
                        bool const unstepped = StillOrder(a, samePlace, moved, place, false);
                        bool const plain = StillOrder(b, samePlace, moved, place);
                        same = same && unstepped == plain && a == b;
                    }
        check(same, "stepped: without a step the rule is unchanged");
        std::uint8_t held = NO_MOTION_STRIKES - 1;
        check(!StillOrder(held, true, 0.0f, farOff, true) && held == 0,
              "stepped: a still order after a steering step is no strike and clears the count");
        // Step, still, step, still: the hold's order is void and the one after it the first strike, never a refusal
        bool refused = false;
        bool ignoredRefused = false;  // mutant: the order after a hold struck like any other
        bool keptRefused = false;     // mutant: a hold that skips its strike but keeps the count (PV1's finding)
        std::uint8_t cycle = 0;
        std::uint8_t ignored = 0;
        std::uint8_t kept = 0;
        for (int order = 0; order < 6; ++order)
        {
            bool const stepped = order % 2 == 0;
            refused = StillOrder(cycle, true, 0.0f, farOff, stepped) || refused;
            ignoredRefused = StillOrder(ignored, true, 0.0f, farOff) || ignoredRefused;
            if (!stepped && ++kept >= NO_MOTION_STRIKES)
                keptRefused = true;
        }
        check(!refused, "stepped: step, still, step, still is never refused");
        check(ignoredRefused != refused, "mutant killed: a still order after a hold struck");
        check(keptRefused != refused, "mutant killed: the strikes kept across a hold");
    }

    // No progress: an order that gains less than PROGRESS_YARDS, or the same point ordered again, is a strike; the
    // third falls back
    {
        std::span<P const> const points = graph.PathOf(graph.links[5]);
        LinkWalk walk;
        Begin(walk, 2, 3, 5, points, false, graph.nodes[2], graph.nodes[3]);
        Target(walk, points, graph.nodes[2], graph.nodes[3]);
        Verdict const a = Judge(walk, Answer(NORMAL, 0.5f));
        Verdict const b = Judge(walk, Answer(NORMAL, 0.5f));
        Verdict const c = Judge(walk, Answer(NORMAL, 0.5f));
        check(a == Verdict::Walk && b == Verdict::Walk && c == Verdict::Fallback && walk.mode == Mode::Fallback,
              "no progress: three orders without gain fall back");
        LinkWalk again;
        Begin(again, 2, 3, 5, points, false, graph.nodes[2], graph.nodes[3]);
        Verdict const first = Judge(again, Answer(NORMAL));
        Verdict const second = Judge(again, Answer(NORMAL));
        Verdict const third = Judge(again, Answer(NORMAL));
        Verdict const fourth = Judge(again, Answer(NORMAL));
        check(
            first == Verdict::Walk && second == Verdict::Walk && third == Verdict::Walk && fourth == Verdict::Fallback,
            "no progress: the same point ordered three times again falls back");
        // A reached point resets the strikes
        LinkWalk reset;
        Begin(reset, 2, 3, 5, points, false, graph.nodes[2], graph.nodes[3]);
        std::uint32_t const at = Target(reset, points, graph.nodes[2], graph.nodes[3]);
        Judge(reset, Answer(NORMAL, 0.5f));
        Judge(reset, Answer(NORMAL, 0.5f));
        Target(reset, points, PointAt(points, false, at), graph.nodes[3]);
        check(reset.strikes == 0 && Judge(reset, Answer(NORMAL, 0.5f)) == Verdict::Walk,
              "no progress: reaching a point clears the strikes");
        // PD23: a walk broken by a steering step, a fight or another move since the last order starts its strikes anew
        LinkWalk broken;
        Begin(broken, 2, 3, 5, points, false, graph.nodes[2], graph.nodes[3]);
        Target(broken, points, graph.nodes[2], graph.nodes[3]);
        Judge(broken, Answer(NORMAL, 0.5f));
        Judge(broken, Answer(NORMAL, 0.5f));
        Verdict const held = Judge(broken, Answer(NORMAL, 0.5f), true);
        check(held == Verdict::Walk && broken.strikes == 1 && broken.mode == Mode::Stored,
              "no progress: a broken walk counts its strikes anew");
        LinkWalk same;
        Begin(same, 2, 3, 5, points, false, graph.nodes[2], graph.nodes[3]);
        Judge(same, Answer(NORMAL));
        Judge(same, Answer(NORMAL), true);
        check(same.strikes == 0, "no progress: the same point after a break is no strike");
        // A bot within LOOKAHEAD_YARDS of the far node heads for it
        LinkWalk skip;
        Begin(skip, 2, 3, 5, points, false, graph.nodes[2], graph.nodes[3]);
        check(Target(skip, points, P{150.0f, 60.0f, 0.0f}, graph.nodes[3]) == NO_POINT,
              "window: a bot 50 yd from the far node heads for it");
        // Short of the window the order stays: a bot 95 yd before the first point keeps it
        LinkWalk stay;
        Begin(stay, 2, 3, 5, points, false, graph.nodes[2], graph.nodes[3]);
        std::uint32_t const kept = Target(stay, points, P{30.0f, 60.0f, 0.0f}, graph.nodes[3]);
        check(kept != NO_POINT && PointAt(points, false, kept).x == 125.0f,
              "window: a bot 95 yd before the first point orders it");
    }

    // The row words and the inactive walk
    {
        LinkWalk none;
        check(!none.Active() && std::string(RowWord(none)) == "none", "words: an inactive walk");
        LinkWalk stored;
        Begin(stored, 2, 3, 5, graph.PathOf(graph.links[5]), false, graph.nodes[2], graph.nodes[3]);
        check(stored.Active() && stored.On(2, 3) && !stored.On(3, 2) && std::string(RowWord(stored)) == "stored",
              "words: stored, and the link's ends");
        LinkWalk nodes;
        Begin(nodes, 1, 2, NO_LINK, std::span<P const>{}, false, graph.nodes[1], graph.nodes[2]);
        check(std::string(RowWord(nodes)) == "nodes", "words: nodes");
        // A link whose points all lie near its ends orders its far node at once, still by stored points
        LinkWalk shortLink;
        std::vector<P> const nearEnds{{1.0f, 0.0f, 0.0f}, {99.0f, 0.0f, 0.0f}};
        std::span<P const> const nearSpan(nearEnds);
        Begin(shortLink, 0, 1, 9, nearSpan, false, P{0.0f, 0.0f, 0.0f}, P{100.0f, 0.0f, 0.0f});
        check(shortLink.mode == Mode::Stored &&
                  Target(shortLink, nearSpan, P{0.0f, 0.0f, 0.0f}, P{100.0f, 0.0f, 0.0f}) == NO_POINT,
              "short: a link whose points lie near its ends orders its far node, by stored points");
    }

    // WT56, pathing PA115b: a walk off the graph probed on the navmesh before the bot starts it (ProbePiece): one
    // search, the follower's own call to the walk's end, on made-up engine answers. A line of points every `every` yd
    // from `from` towards `to`, ending `upTo` yd along it (or at `to`)
    auto const line = [](ProbePoint const& from, ProbePoint const& to, float every, float upTo)
    {
        std::vector<ProbePoint> points{from};
        float const length = Distance(from, to);
        float const end = std::min(upTo, length);
        for (float along = every; along < end; along += every)
            points.push_back({from.x + (to.x - from.x) * along / length, from.y + (to.y - from.y) * along / length,
                              from.z + (to.z - from.z) * along / length});
        points.push_back({from.x + (to.x - from.x) * end / length, from.y + (to.y - from.y) * end / length,
                          from.z + (to.z - from.z) * end / length});
        return points;
    };
    auto const answer = [](std::uint32_t type, std::vector<ProbePoint> points, ProbeWhy why = ProbeWhy::None)
    {
        StepAnswer out;
        out.result = true;
        out.type = type;
        out.points = std::move(points);
        out.why = why;
        return out;
    };
    P const origin{0.0f, 0.0f, 0.0f};
    P const goal{300.0f, 0.0f, 0.0f};
    // The probe with the route's judge (GoTo::ProbeCarried), done within the reach of the route's last waypoint
    auto const probe = [](auto const& from, auto const& to, auto const& step)
    { return ProbePiece(from, to, TravelLegs::GOAL_YARDS, step, GoTo::ProbeCarried); };
    {
        // A way to the goal: one search, its points thinned 25 yd apart, none beside the goal
        int calls = 0;
        PieceWalk const piece = probe(origin, goal,
                                      [&](ProbePoint const& from, ProbePoint const& to)
                                      {
                                          ++calls;
                                          return answer(PATH_NORMAL, line(from, to, 20.0f, 1000.0f));
                                      });
        std::vector<float> xs;
        for (ProbePoint const& point : piece.orders)
            xs.push_back(point.x);
        check(piece.probe == Probe::Walk && !piece.Refused() && piece.steps == 1 && calls == 1 &&
                  same(xs, {40.0f, 80.0f, 120.0f, 160.0f, 200.0f, 240.0f, 280.0f}),
              "probe: one search; a way to the goal orders its points 25 yd apart (none beside the goal)");
        check(std::string(ProbeWord(piece.probe)) == "walk", "probe: the word walk");
        // The order: the furthest point within the lookahead past the one reached, then the goal
        PieceWalk ordered = piece;
        std::uint32_t const first = PieceTarget(ordered, P{0.0f, 0.0f, 0.0f}, goal);
        std::uint32_t const later = PieceTarget(ordered, P{75.0f, 0.0f, 0.0f}, goal);
        std::uint32_t const last = PieceTarget(ordered, P{250.0f, 0.0f, 0.0f}, goal);
        check(first != NO_POINT && ordered.orders[first].x == 80.0f && later != NO_POINT &&
                  ordered.orders[later].x == 160.0f && last == NO_POINT,
              "probe: orders 80, then 160 from 75, then the goal itself from 250");
        // A long way keeps every order: the search has no point limit, and neither has the probe
        PieceWalk const longWay = probe(origin, P{6000.0f, 0.0f, 0.0f}, [&](ProbePoint const& f, ProbePoint const& t)
                                        { return answer(PATH_NORMAL, line(f, t, 30.0f, 9000.0f)); });
        check(longWay.probe == Probe::Walk && longWay.steps == 1 && longWay.orders.size() == 199 &&
                  longWay.orders.back().x == 5970.0f,
              "probe: a 6000 yd way keeps its 199 orders, one search");
    }
    {
        // No way: refused at once by the one search, its reason the search's (the corner search's NOPATH)
        struct NoWay
        {
            std::uint32_t type;
            ProbeWhy why;
            char const* reason;
        };
        NoWay const noWays[] = {
            {PATH_NOPATH, ProbeWhy::NoJoin, "path_type:no_join"},
            {PATH_NOPATH, ProbeWhy::Nodes, "path_type:nodes"},
            {PATH_NOPATH | PATH_FARFROMPOLY_START, ProbeWhy::NoStart, "path_type:no_start"},
            {PATH_NOPATH | PATH_FARFROMPOLY_END, ProbeWhy::NoEnd, "path_type:no_end"},
        };
        for (NoWay const& c : noWays)
        {
            int calls = 0;
            PieceWalk const piece = probe(origin, goal,
                                          [&](ProbePoint const& from, ProbePoint const&)
                                          {
                                              ++calls;
                                              return answer(c.type, {from, from}, c.why);
                                          });
            check(piece.probe == Probe::PathType && piece.Refused() && piece.orders.empty() && calls == 1 &&
                      RefusalReason(piece.probe, piece.why) == c.reason,
                  std::string("probe: no way refuses the piece after one search, ") + c.reason);
        }
        // The search's reasons from the engine's answer (SearchWhy)
        check(SearchWhy(PATH_NOPATH | PATH_FARFROMPOLY_START, 0) == ProbeWhy::NoStart &&
                  SearchWhy(PATH_NOPATH | PATH_FARFROMPOLY_END, 0) == ProbeWhy::NoEnd &&
                  SearchWhy(PATH_NORMAL | PATH_NOT_USING_PATH, 0) == ProbeWhy::NoEnd &&
                  SearchWhy(PATH_NOPATH, SEARCH_PARTIAL) == ProbeWhy::NoJoin &&
                  SearchWhy(PATH_NOPATH, SEARCH_OUT_OF_NODES | SEARCH_PARTIAL) == ProbeWhy::Nodes &&
                  SearchWhy(PATH_NORMAL, 0) == ProbeWhy::None,
              "PA115b: the search's reasons: far from the floor at either end, no way joins, the node limit, none");

        // Water-movement WM8b: the water's word stands over the search's; without boxes only where no way was found
        check(WaterWhy("dive_blocked", ProbeWhy::NoJoin) == ProbeWhy::DiveBlocked &&
                  WaterWhy("dive_deep", ProbeWhy::NoJoin) == ProbeWhy::DiveDeep &&
                  WaterWhy("no_water", ProbeWhy::NoEnd) == ProbeWhy::NoWater &&
                  WaterWhy("no_water", ProbeWhy::None) == ProbeWhy::None &&
                  WaterWhy("", ProbeWhy::NoJoin) == ProbeWhy::NoJoin && !DiveWord(ProbeWhy::NoJoin) &&
                  RefusalReason(Probe::PathType, ProbeWhy::DiveDeep) == "path_type:dive_deep",
              "WM8b: a walk refused in the water names the water's word");

        // A way that ends short of the walk's end by more than the waypoint's reach (an end beside the floor): refused,
        // reason none; the follower would stop short of the waypoint it walks to. Mutant: no arrival test
        P const waypoint{40.0f, 0.0f, 0.0f};
        auto const shortWay = [&](ProbePoint const& from, ProbePoint const& to)
        { return answer(PATH_NORMAL, line(from, to, 4.0f, 32.0f)); };
        PieceWalk const stopped =
            ProbePiece(origin, waypoint, TravelLegs::WAYPOINT_YARDS, shortWay, GoTo::ProbeCarried);
        check(stopped.probe == Probe::PathType && stopped.why == ProbeWhy::None && stopped.orders.empty(),
              "probe: a way that ends 8 yd short of a waypoint walked to within 5 yd is refused");
        auto const noArrival = [&](auto const& step)
        {
            auto const a = step(ProbePoint{origin.x, origin.y, origin.z}, ProbePoint{waypoint.x, waypoint.y, 0.0f});
            return GoTo::ProbeCarried(a, ProbePoint{}, ProbePoint{waypoint.x, waypoint.y, 0.0f});
        };
        check(noArrival(shortWay), "mutant killed: the probe without its arrival test walks the short way");

        // The judge is the follower's order to the walk's end: within the local range a way that ends 12 yd short of a
        // goal reached within 15 yd is refused (beyond REACH_YARDS), which the class alone would carry
        auto const twelveShort = [&](ProbePoint const& from, ProbePoint const& to)
        { return answer(PATH_NORMAL, line(from, to, 4.0f, 28.0f)); };
        auto const classOnly = [](ProbeAnswer const& a, ProbePoint const&, ProbePoint const&)
        { return a.result && !a.points.empty() && MeshMove::Classify(a.type) == MeshMove::Class::Carried; };
        PieceWalk const judged = ProbePiece(origin, waypoint, 15.0f, twelveShort, GoTo::ProbeCarried);
        PieceWalk const classMutant = ProbePiece(origin, waypoint, 15.0f, twelveShort, classOnly);
        check(judged.probe == Probe::PathType && classMutant.probe == Probe::Walk,
              "probe: within the local range a way 12 yd short of its end is refused; mutant killed: the class alone");
    }
    {
        // A fragment end refuses the piece without a path call, whether or not the other end's tile is loaded; an
        // unloaded tile alone leaves the piece unprobed; else the probe runs
        int calls = 0;
        auto const counted = [&](ProbePoint const& from, ProbePoint const& to)
        {
            ++calls;
            return answer(PATH_NORMAL, line(from, to, 20.0f, 1000.0f));
        };
        PieceWalk const fragment =
            StartPiece(true, true, origin, goal, TravelLegs::GOAL_YARDS, counted, GoTo::ProbeCarried);
        PieceWalk const fragmentUnloaded =
            StartPiece(true, false, origin, goal, TravelLegs::GOAL_YARDS, counted, GoTo::ProbeCarried);
        check(fragment.probe == Probe::Fragment && fragment.Refused() && fragment.steps == 0 &&
                  fragment.orders.empty() && fragmentUnloaded.probe == Probe::Fragment && calls == 0 &&
                  std::string(ProbeWord(fragment.probe)) == "fragment",
              "probe: a fragment end refuses the piece, cause fragment, without a path call");
        PieceWalk const unloaded =
            StartPiece(false, false, origin, goal, TravelLegs::GOAL_YARDS, counted, GoTo::ProbeCarried);
        PieceWalk const probed =
            StartPiece(false, true, origin, goal, TravelLegs::GOAL_YARDS, counted, GoTo::ProbeCarried);
        check(unloaded.probe == Probe::None && !unloaded.Refused() && calls == 1 && probed.probe == Probe::Walk,
              "probe: an unloaded tile leaves the piece unprobed; loaded ends are probed");
        // Mutant: the start as before WT64i, a fragment end walked unprobed (StartPiece without its fragment arm)
        auto const refusesFragment = [&](auto const& start)
        {
            PieceWalk const piece = start(true, true);
            return piece.probe == Probe::Fragment && piece.Refused() && piece.orders.empty();
        };
        auto const startNow = [&](bool fragmentEnd, bool tilesLoaded)
        {
            return StartPiece(fragmentEnd, tilesLoaded, origin, goal, TravelLegs::GOAL_YARDS, counted,
                              GoTo::ProbeCarried);
        };
        auto const startAsBefore = [&](bool fragmentEnd, bool tilesLoaded)
        {
            return fragmentEnd || !tilesLoaded
                       ? PieceWalk{}
                       : ProbePiece(origin, goal, TravelLegs::GOAL_YARDS, counted, GoTo::ProbeCarried);
        };
        check(refusesFragment(startNow) && !refusesFragment(startAsBefore),
              "mutant killed: a fragment end walked unprobed");

        // PA47, PA.16 item 2: a trip's goal with joined floor (the piece the walk arrives on) in the goal's reach is
        // probed at the stand point; refused as fragment only when the rule found none; other ends are the search's
        GoalEnd const served = LastWalkEnd(true, true, false);
        int const before = calls;
        PieceWalk const atStand =
            StartPiece(served.fragment, true, origin, goal, TravelLegs::GOAL_YARDS, counted, GoTo::ProbeCarried);
        GoalEnd const noFloor = LastWalkEnd(true, false, true);
        GoalEnd const other = LastWalkEnd(false, true, false);
        GoalEnd const nothing = LastWalkEnd(true, false, false);
        check(served.atStand && !served.fragment && atStand.probe == Probe::Walk && calls == before + 1 &&
                  !noFloor.atStand && noFloor.fragment && !other.atStand && !other.fragment && !nothing.atStand &&
                  !nothing.fragment,
              "probe: a goal with joined floor in reach is probed at the stand point; the rule's fragment alone "
              "refuses it; other walks and unserved goals keep their end for the search");
        // Mutant: the rule's fragment ignored (a goal with no floor the walk arrives on walked to its own spot)
        auto const ignoresFragment = [](bool isGoal, bool standFound, bool)
        { return GoalEnd{isGoal && standFound, false}; };
        GoalEnd const old = ignoresFragment(true, false, true);
        check(!old.fragment && noFloor.fragment, "mutant killed: a goal with no joined floor in reach walked anyway");
    }

    // PA29: the refusal row's words, one per refused probe x reason, per caller, and both approach paths
    {
        char const* const probes[] = {"path_type", "fragment"};
        Probe const probeIds[] = {Probe::PathType, Probe::Fragment};
        char const* const whys[] = {"none", "no_start", "no_end", "no_join", "nodes"};
        ProbeWhy const whyIds[] = {ProbeWhy::None, ProbeWhy::NoStart, ProbeWhy::NoEnd, ProbeWhy::NoJoin,
                                   ProbeWhy::Nodes};
        for (int p = 0; p < 2; ++p)
            for (int w = 0; w < 5; ++w)
                check(RefusalReason(probeIds[p], whyIds[w]) == std::string(probes[p]) + ":" + whys[w],
                      std::string("PA29: refusal reason ") + probes[p] + ":" + whys[w]);
        check(std::string(RefusalChoice(RefusalCaller::TripWalk)) == "refused_trip_walk",
              "PA29: caller word of a trip's walk");
        check(std::string(RefusalChoice(RefusalCaller::Approach)) == "refused_approach",
              "PA29: caller word of an approach");
        check(std::string(RefusalChoice(RefusalCaller::LocalPiece)) == "refused_local_piece",
              "PA29: caller word of a local piece");
        check(RefusalReason(Probe::PathType, ProbeWhy::NoJoin) == "path_type:no_join",
              "PA29: an approach refused by the judged path says the search's reason");
    }

    // Pathing PA54: a link walk's fallback words (PA54's wide orders went with the pools, pathing PA115b)
    {
        // Vetteri (D, stored): the fallback from a stored point and its reason word
        LinkWalk vetteri;
        vetteri.mode = Mode::Stored;
        vetteri.point = 4;
        check(Judge(vetteri, Answer(NORMAL | 0x10)) == Verdict::Fallback &&
                  std::string(FallbackWhy(vetteri)) == "off mesh",
              "PA54: a stored point off the mesh falls back, word off mesh");
        LinkWalk stalled;
        stalled.mode = Mode::Stored;
        stalled.point = 2;
        Verdict last = Verdict::Walk;
        for (int i = 0; i < NO_PROGRESS_STRIKES; ++i)
            last = Judge(stalled, Answer(NORMAL, 0.5f));
        check(last == Verdict::Fallback && std::string(FallbackWhy(stalled)) == "no progress",
              "PA54: orders without progress fall back, word no progress");
    }

    // Pathing-2 PB11a: an order through a node. A bot before the node (0, 0) on a link along x; the next link leaves it
    // at every bend, with stored points every 5 yd. On open ground the mesh's way is the straight line, behind a ridge
    // it runs round the node
    {
        auto const straightLink = [](float bend, float length)
        {
            std::vector<P> points;
            for (float at = 0.0f; at <= length; at += 5.0f)
                points.push_back({at * std::cos(bend), at * std::sin(bend), 0.0f});
            return points;
        };
        P const node{};
        bool onlyByNode = true;
        bool ahead = true;
        bool roundTaken = true;
        bool refusedOnce = true;
        int cut = 0;
        int through = 0;
        for (int degrees = 0; degrees <= 180; degrees += 5)
            for (float before = 6.0f; before <= 90.0f; before += 7.0f)
                for (float length : {20.0f, 60.0f, 200.0f})
                {
                    std::vector<P> const next =
                        straightLink(static_cast<float>(degrees) * 3.14159265f / 180.0f, length);
                    P const bot{-before, 0.0f, 0.0f};
                    LinkWalk walk;
                    walk.mode = Mode::Nodes;
                    std::optional<std::uint32_t> const point = ThroughTarget(walk, bot, node, next, false, next.back());
                    ahead = ahead && point && (*point == NO_POINT || *point > 0);
                    if (!point)
                        continue;
                    P const to = *point == NO_POINT ? next.back() : next[*point];
                    LinkWalk round = walk;
                    roundTaken = roundTaken &&
                                 JudgeThrough(round, *point, Answer(NORMAL), std::vector<P>{bot, node, to}, node) &&
                                 round.through && round.moves == 1;
                    // The straight way's nearest yards to the node, by its own geometry
                    float const cross = std::abs((to.x - bot.x) * bot.y - (to.y - bot.y) * bot.x);
                    float const line = cross / std::max(Distance(bot, to), 0.001f);
                    bool const between = bot.x * (bot.x - to.x) + bot.y * (bot.y - to.y) > 0.0f &&
                                         to.x * (to.x - bot.x) + to.y * (to.y - bot.y) > 0.0f;
                    float const nearest = between ? line : std::min(Distance(bot, node), Distance(to, node));
                    bool const taken = JudgeThrough(walk, *point, Answer(NORMAL), std::vector<P>{bot, to}, node);
                    if (std::abs(nearest - NODE_PASS_YARDS) > 0.01f)
                        onlyByNode = onlyByNode && taken == (nearest < NODE_PASS_YARDS);
                    ++(taken ? through : cut);
                    if (!taken)
                        refusedOnce = refusedOnce && !ThroughTarget(walk, bot, node, next, false, next.back());
                }
        check(ahead, "PB11a: with no stored point left and the node in reach the order is a point of the next link");
        check(roundTaken, "PB11a: a way round the node is walked at every bend");
        check(onlyByNode && cut > 0 && through > 0, "PB11a: a way that cuts the node's corner is refused, no other");
        check(refusedOnce, "PB11a: a refused node is not asked again");

        // (a): not while a stored point is left, not from beyond the look-ahead, not on a refused link
        std::vector<P> const next = straightLink(0.0f, 200.0f);
        LinkWalk stored;
        stored.mode = Mode::Stored;
        stored.point = 3;
        check(!ThroughTarget(stored, P{-20.0f}, node, next, false, next.back()),
              "PB11a: a stored point left goes first");
        stored.point = NO_POINT;
        check(ThroughTarget(stored, P{-20.0f}, node, next, false, next.back()).has_value(),
              "PB11a: the last stored point behind it, the order runs on");
        check(!ThroughTarget(stored, P{-91.0f}, node, next, false, next.back()), "PB11a: a node beyond the look-ahead");
        LinkWalk refused;
        refused.mode = Mode::Refused;
        check(!ThroughTarget(refused, P{-20.0f}, node, next, false, next.back()) &&
                  !ThroughTarget(LinkWalk{}, P{-20.0f}, node, next, false, next.back()),
              "PB11a: no order through the end of a refused link or of no link");

        // A refusal beyond never refuses the link, and the last point given stays the order while the mesh has a way
        LinkWalk given = stored;
        std::vector<P> const by{{-20.0f}, {30.0f}};
        std::vector<P> const past{{40.0f}, {80.0f}};
        check(JudgeThrough(given, 6, Answer(NORMAL), by, node) &&
                  !JudgeThrough(given, 12, Answer(NORMAL), past, node) && given.mode == Mode::Stored &&
                  ThroughTarget(given, P{40.0f}, node, next, false, next.back()) == 6u &&
                  JudgeThrough(given, 6, Answer(NORMAL), past, node),
              "PB11a: past the node the order given stays, whatever its way");
        check(!JudgeThrough(given, 6, Answer(PATH_NOPATH), past, node) && given.mode == Mode::Stored &&
                  !ThroughTarget(given, P{40.0f}, node, next, false, next.back()),
              "PB11a: no way to the point given: the order is the node");
        LinkWalk partial = stored;
        check(!JudgeThrough(partial, 6, Answer(NORMAL | INCOMPLETE), by, node), "PB11a: a partial way is refused");
    }

    // Water-movement WM8a: a way with a dive. Floor, down, a tunnel with a turn behind a wall, the place at its end
    {
        std::vector<P> const path{{0.0f}, {4.0f}, {8.0f}, {12.0f}, {12.0f, 4.0f}, {12.0f, 8.0f}};
        auto const dived = [](std::uint32_t i) { return i >= 1; };
        std::vector<ProbePoint> const points = WayPoints(path, 0);
        std::vector<std::uint8_t> const dives = WayDives(path, 0, dived);
        bool kept = points.size() == path.size() && dives.size() == points.size() && !dives[0] && dives[4];
        check(kept, "dive: every point of the way is kept, the turn too, and marked");
        std::vector<ProbePoint> thinned = points;
        thinned.erase(thinned.begin() + 3);
        check(Distance(thinned[2], thinned[3]) != Distance(points[2], points[3]),
              "mutant killed: a turn in a tunnel thinned out");
        // the place lies within reach of the second point in a straight line, through the rock
        ProbePoint const place{12.0f, 8.0f, 0.0f};
        ProbePoint const cut = ReachCut(points, place, 10.0f, dives);
        check(cut.x == 12.0f && cut.y == 8.0f, "dive: no reach cut under water, the way is walked to its end");
        ProbePoint const floor = ReachCut(points, place, 10.0f);
        check(floor.y < 8.0f, "mutant killed: the straight-line cut under water");
    }

    std::cout << "travel-walk-selftest: " << (checks - failures) << "/" << checks << " passed\n";
    return failures ? 1 : 0;
}
